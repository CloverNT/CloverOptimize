#include "CloverOptimize/Oilpan/OilpanPoolOptimizer.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>

#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Oilpan/OilpanResolver.hpp"
#include "CloverOptimize/Oilpan/OilpanSharedState.hpp"

namespace CloverOptimize::Oilpan {
namespace {

    struct ResourceHandle {
        std::shared_ptr<void> owned;
    };

    template <class T>
    [[nodiscard]] auto hold(T&& value) -> ResourceHandle {
        return ResourceHandle{std::make_shared<std::decay_t<T>>(std::forward<T>(value))};
    }

    [[nodiscard]] auto currentUserSidString() -> std::wstring {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            return {};
        }
        DWORD needed = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        std::wstring out;
        if (needed > 0) {
            std::vector<std::uint8_t> buf(needed);
            if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
                const auto* tu     = reinterpret_cast<const TOKEN_USER*>(buf.data());
                LPWSTR      sidStr = nullptr;
                if (tu != nullptr && tu->User.Sid != nullptr && ConvertSidToStringSidW(tu->User.Sid, &sidStr)) {
                    out = sidStr;
                    LocalFree(sidStr);
                }
            }
        }
        CloseHandle(tok);
        return out;
    }

    struct SandboxSecurityAttr {
        SECURITY_ATTRIBUTES  sa{};
        PSECURITY_DESCRIPTOR sd{nullptr};

        SandboxSecurityAttr() {
            sa.nLength                 = sizeof(SECURITY_ATTRIBUTES);
            sa.bInheritHandle          = FALSE;
            const std::wstring userSid = currentUserSidString();
            std::wstring       dacl    = L"D:";
            if (!userSid.empty()) {
                dacl += L"(A;;GA;;;" + userSid + L")";
            }
            dacl += L"(A;;GA;;;OW)(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;RC)(A;;GA;;;AC)(A;;GA;;;S-1-15-2-1)";

            const std::wstring candidates[] = {
                    dacl + L"S:(ML;;NW;;;S-1-16-0)",
                    dacl + L"S:(ML;;NW;;;LW)",
                    dacl,
            };
            for (const auto& sddl: candidates) {
                if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
                    sa.lpSecurityDescriptor = sd;
                    break;
                }
            }
        }

        ~SandboxSecurityAttr() {
            if (sd != nullptr) {
                LocalFree(sd);
            }
        }

        [[nodiscard]] auto ptr() noexcept -> SECURITY_ATTRIBUTES* {
            return sd != nullptr ? &sa : nullptr;
        }
    };

}

struct OilpanPoolOptimizer::Impl {
    mutable std::mutex                      mutex;
    Core::OptimizeConfig                    config{};
    std::weak_ptr<CloverNT::Plugin::Plugin> owner;
    std::atomic<bool>                       processed{false};
    bool                                    active{false};
    bool                                    mainPatched{false};
    std::string                             resolveStatus{"pending"};
    std::uint32_t                           machine{0};
    std::uint64_t                           site0Rva{0};
    std::uint32_t                           freeMemoryHandlingOffset{0};
    std::uint32_t                           engineBGuardCount{0};
    std::uint32_t                           decommitFlagDefault{0};
    std::string                             detail{"waiting for QQNT.dll load"};

    HANDLE                      shmHandle{nullptr};
    OilpanSharedState*          shared{nullptr};
    std::vector<ResourceHandle> resources;

    ~Impl() {
        if (shared != nullptr) {
            UnmapViewOfFile(shared);
            shared = nullptr;
        }
        if (shmHandle != nullptr) {
            CloseHandle(shmHandle);
            shmHandle = nullptr;
        }
    }

    void ensureSharedStateLocked() {
        if (shared != nullptr) {
            return;
        }
        SandboxSecurityAttr sa;
        const auto          name = oilpanSharedMemoryNameW(static_cast<std::uint32_t>(GetCurrentProcessId()));
        HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                      sa.ptr(),
                                      PAGE_READWRITE,
                                      0,
                                      static_cast<DWORD>(kOilpanSharedBufferSize),
                                      name.c_str());
        if (h == nullptr) {
            return;
        }
        void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kOilpanSharedBufferSize);
        if (view == nullptr) {
            CloseHandle(h);
            return;
        }
        std::memset(view, 0, kOilpanSharedBufferSize);
        shmHandle       = h;
        shared          = static_cast<OilpanSharedState*>(view);
        shared->magic   = kOilpanSharedMagic;
        shared->version = kOilpanSharedVersion;
    }

    void publishDisabledLocked() {
        ensureSharedStateLocked();
        if (shared != nullptr) {
            shared->enabled       = 0u;
            shared->resolveStatus = 0u;
            shared->ready.store(1u, std::memory_order_release);
        }
    }

    void publishPlanLocked(const OilpanPatchPlan& plan) {
        ensureSharedStateLocked();
        if (shared == nullptr) {
            return;
        }
        shared->enabled                  = 1u;
        shared->machine                  = plan.machine;
        shared->qqntTimeDateStamp        = plan.timeDateStamp;
        shared->qqntSizeOfImage          = plan.sizeOfImage;
        shared->freeMemoryHandlingOffset = plan.freeMemoryHandlingOffset;
        shared->decommitFlagDefault      = plan.decommitFlagDefault;

        if (plan.status == OilpanResolveStatus::NotAffected) {
            shared->resolveStatus     = 2u;
            shared->engineBGuardCount = 0u;
            shared->ready.store(1u, std::memory_order_release);
            return;
        }

        if (!plan.isPatchable() || plan.engineBGuards.size() > kOilpanMaxGuards) {
            shared->resolveStatus = 0u;
            shared->ready.store(1u, std::memory_order_release);
            return;
        }

        bool ok = serializePatchSite(plan.site0, shared->site0);
        for (std::size_t i = 0; ok && i < plan.engineBGuards.size(); ++i) {
            ok = serializePatchSite(plan.engineBGuards[i], shared->engineBGuards[i]);
        }
        shared->engineBGuardCount = ok ? static_cast<std::uint16_t>(plan.engineBGuards.size()) : 0u;
        shared->resolveStatus     = ok ? 1u : 0u;
        shared->ready.store(1u, std::memory_order_release);
    }

    void publishErrorLocked() {
        ensureSharedStateLocked();
        if (shared != nullptr) {
            shared->enabled       = 1u;
            shared->resolveStatus = 0u;
            shared->ready.store(1u, std::memory_order_release);
        }
    }

    void attachToHost(const CloverNT::Plugin::PluginContext& ctx,
                      const std::uintptr_t                   moduleBase,
                      const std::size_t                      moduleSize,
                      const std::string_view                 moduleName) {
        std::lock_guard lock(mutex);
        if (processed.load(std::memory_order_relaxed)) {
            return;
        }
        if (!config.enableOilpanPoolDecommit) {
            return;
        }

        const auto resolved = OilpanResolver::resolveLive(moduleBase, moduleSize);
        if (!resolved) {
            processed.store(true, std::memory_order_release);
            resolveStatus = "resolve_failed";
            detail        = std::format("resolve failed on '{}': {}", moduleName, resolved.error());
            publishErrorLocked();
            ctx.logger().warn("[OilpanPool] {}", detail);
            return;
        }

        const auto& plan         = *resolved;
        machine                  = plan.machine;
        freeMemoryHandlingOffset = plan.freeMemoryHandlingOffset;
        engineBGuardCount        = static_cast<std::uint32_t>(plan.engineBGuards.size());
        decommitFlagDefault      = plan.decommitFlagDefault;
        site0Rva                 = plan.site0.rva;

        publishPlanLocked(plan);
        processed.store(true, std::memory_order_release);

        if (plan.status == OilpanResolveStatus::NotAffected) {
            resolveStatus = "not_affected";
            active        = false;
            detail        = std::format("not affected on '{}' ({})", moduleName, plan.note);
            return;
        }

        resolveStatus = "vulnerable";
        active        = true;

        if (config.patchMainProcessOilpan && plan.isPatchable()) {
            const CloverNT::Memory::ResourceOptions patchOpts{.owner = owner};
            std::vector<CloverNT::Memory::PatchHandle> pendingGuards;
            pendingGuards.reserve(plan.engineBGuards.size());

            bool allGuardsOk = true;
            for (const auto& g: plan.engineBGuards) {
                const auto cur = CloverNT::Memory::ReadBytes(moduleBase + g.rva, g.expectedOriginal.size());
                if (!cur || (*cur != g.expectedOriginal && *cur != g.replacement)) {
                    allGuardsOk = false;
                    break;
                }
                if (*cur == g.replacement) {
                    continue;
                }
                auto h = CloverNT::Memory::CreatePatch(moduleBase + g.rva, g.replacement, patchOpts);
                if (!h) {
                    allGuardsOk = false;
                    break;
                }
                pendingGuards.push_back(std::move(*h));
            }

            if (allGuardsOk) {
                const auto cur0 = CloverNT::Memory::ReadBytes(moduleBase + plan.site0.rva,
                                                              plan.site0.expectedOriginal.size());
                if (cur0 && *cur0 == plan.site0.replacement) {
                    for (auto& h: pendingGuards) {
                        resources.push_back(hold(std::move(h)));
                    }
                    mainPatched = true;
                } else if (cur0 && *cur0 == plan.site0.expectedOriginal) {
                    auto h0 = CloverNT::Memory::CreatePatch(moduleBase + plan.site0.rva, plan.site0.replacement, patchOpts);
                    if (h0) {
                        for (auto& h: pendingGuards) {
                            resources.push_back(hold(std::move(h)));
                        }
                        resources.push_back(hold(std::move(*h0)));
                        mainPatched = true;
                    } else {
                        ctx.logger().warn("[OilpanPool] main Site 0 patch failed ({}); rolled back guards",
                                          h0.error().message);
                    }
                }
            } else {
                ctx.logger().warn("[OilpanPool] main Engine B guard patch aborted (fail-closed); renderer DLLs still active");
            }
        }

        detail = std::format("active on '{}' (Site0={:#x}, disp=+{:#x}, EngineB guards={}, main={})",
                             moduleName,
                             site0Rva,
                             freeMemoryHandlingOffset,
                             engineBGuardCount,
                             mainPatched ? "patched" : "unpatched");
    }
};

OilpanPoolOptimizer::OilpanPoolOptimizer() : mImpl(std::make_unique<Impl>()) {}

OilpanPoolOptimizer::~OilpanPoolOptimizer() = default;

auto OilpanPoolOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                     const Core::OptimizeConfig&                    cfg,
                                     const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->config = cfg;
        mImpl->owner  = owner;
        mImpl->ensureSharedStateLocked();
        if (!cfg.enableOilpanPoolDecommit) {
            mImpl->resolveStatus = "disabled";
            mImpl->detail        = "disabled by config";
            mImpl->publishDisabledLocked();
            return {};
        }
    }

    if (const auto mod = CloverNT::Memory::FindModule("QQNT.dll")) {
        mImpl->attachToHost(ctx, mod->base(), mod->size(), "QQNT.dll");
        return {};
    }

    return {};
}

void OilpanPoolOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                         const CloverNT::Event::DllLoadInfo&    info) {
    if (mImpl->processed.load(std::memory_order_acquire)) {
        return;
    }
    const std::string_view probeName = info.baseName.empty() ? info.fullPath : info.baseName;
    if (!Core::Platform::isQqntHostModuleName(probeName)) {
        return;
    }
    mImpl->attachToHost(ctx,
                        static_cast<std::uintptr_t>(info.baseAddress),
                        static_cast<std::size_t>(info.imageSize),
                        info.baseName.empty() ? probeName : std::string_view{info.baseName});
}

auto OilpanPoolOptimizer::status() const -> Core::OptimizationStatus {
    const auto st = oilpanStats();
    std::string summary = st.detail;
    if (st.active) {
        summary = std::format("{} | renderers(loaded={}, patched={}, already={}, failed={})",
                              st.detail,
                              st.renderersLoaded,
                              st.renderersPatched,
                              st.renderersAlreadyPatched,
                              st.renderersFailed);
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = st.enabled,
            .active      = st.active,
            .summary     = std::move(summary),
    };
}

auto OilpanPoolOptimizer::oilpanStats() const -> OilpanPoolStats {
    std::lock_guard lock(mImpl->mutex);
    OilpanPoolStats out{};
    out.enabled                  = mImpl->config.enableOilpanPoolDecommit;
    out.active                   = mImpl->active;
    out.mainPatched              = mImpl->mainPatched;
    out.resolveStatus            = mImpl->resolveStatus;
    out.machine                  = mImpl->machine;
    out.site0Rva                 = mImpl->site0Rva;
    out.freeMemoryHandlingOffset = mImpl->freeMemoryHandlingOffset;
    out.engineBGuardCount        = mImpl->engineBGuardCount;
    out.decommitFlagDefault      = mImpl->decommitFlagDefault;
    out.detail                   = mImpl->detail;
    if (mImpl->shared != nullptr) {
        out.renderersLoaded          = mImpl->shared->renderersLoaded.load(std::memory_order_relaxed);
        out.renderersPatched         = mImpl->shared->renderersPatched.load(std::memory_order_relaxed);
        out.renderersAlreadyPatched  = mImpl->shared->renderersAlreadyPatched.load(std::memory_order_relaxed);
        out.renderersNotAffected     = mImpl->shared->renderersNotAffected.load(std::memory_order_relaxed);
        out.renderersSkippedDisabled = mImpl->shared->renderersSkippedDisabled.load(std::memory_order_relaxed);
        out.renderersFailed          = mImpl->shared->renderersFailed.load(std::memory_order_relaxed);
    }
    return out;
}

}
