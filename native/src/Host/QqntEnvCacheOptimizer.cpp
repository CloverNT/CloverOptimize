#include "CloverOptimize/Host/QqntEnvCacheOptimizer.hpp"

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Host/QqntEnvResolver.hpp"

namespace CloverOptimize::Host {
namespace {

    constexpr int kHookPriority = -450;

    using GetenvSig = const char*(const char*);

    struct GlobalEnvCacheState {
        std::atomic<GetenvSig*>    origGetenv{nullptr};
        std::once_flag             initOnce;
        std::atomic<bool>          initialized{false};
        std::atomic<bool>          hasValue{false};
        std::string                cachedCopy;
        std::atomic<const char*>   cachedPtr{nullptr};
        std::atomic<std::uint64_t> cacheHits{0};
    };

    GlobalEnvCacheState& state() noexcept {
        static GlobalEnvCacheState gState;
        return gState;
    }

#if defined(_MSC_VER)
    #define CLOVER_OPT_NOINLINE __declspec(noinline)
#else
    #define CLOVER_OPT_NOINLINE __attribute__((noinline))
#endif

    CLOVER_OPT_NOINLINE void initV8ThreadCheckOnce(GlobalEnvCacheState& st) noexcept {
        std::call_once(st.initOnce, [&st]() noexcept {
            auto* const       orig = st.origGetenv.load(std::memory_order_acquire);
            const char* const raw  = orig != nullptr ? orig("V8_THREAD_CHECK") : nullptr;
            if (raw != nullptr) {
                try {
                    st.cachedCopy.assign(raw);
                    st.cachedPtr.store(st.cachedCopy.c_str(), std::memory_order_release);
                    st.hasValue.store(true, std::memory_order_release);
                } catch (...) {
                    st.cachedPtr.store(raw, std::memory_order_release);
                    st.hasValue.store(true, std::memory_order_release);
                }
            } else {
                st.cachedPtr.store(nullptr, std::memory_order_release);
                st.hasValue.store(false, std::memory_order_release);
            }
            st.initialized.store(true, std::memory_order_release);
        });
    }

    auto directGetenv(const char* const name) noexcept -> const char* {

        if (name != nullptr && name[0] == 'V' && std::strcmp(name, "V8_THREAD_CHECK") == 0) {
            auto& st = state();
            if (!st.initialized.load(std::memory_order_acquire)) [[unlikely]] {
                initV8ThreadCheckOnce(st);
            }
            st.cacheHits.fetch_add(1u, std::memory_order_relaxed);
            return st.cachedPtr.load(std::memory_order_acquire);
        }
        if (auto* const orig = state().origGetenv.load(std::memory_order_acquire); orig != nullptr) {
            return orig(name);
        }
        return nullptr;
    }

#undef CLOVER_OPT_NOINLINE

}

auto QqntEnvCacheOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                       const Core::OptimizeConfig&                    cfg,
                                       const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }

    if (!cfg.enableQqntEnvCache) {
        std::lock_guard lock(mMutex);
        mDetail = "disabled by config";
        return {};
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (const auto mod = CloverNT::Memory::FindModule("QQNT.dll")) {
        (void) attachToHost(ctx, mod->base(), mod->size(), "QQNT.dll");
        return {};
    }
#endif

    {
        std::lock_guard lock(mMutex);
        mDetail = "waiting for QQNT.dll load";
    }
    return {};
}

void QqntEnvCacheOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                           const CloverNT::Event::DllLoadInfo&    info) {
    if (mAttached.load(std::memory_order_acquire)) {
        return;
    }
    const std::string_view probeName = info.baseName.empty() ? info.fullPath : info.baseName;
    if (!Core::Platform::isQqntHostModuleName(probeName)) {
        return;
    }
    (void) attachToHost(ctx,
                        static_cast<std::uintptr_t>(info.baseAddress),
                        static_cast<std::size_t>(info.imageSize),
                        info.baseName.empty() ? probeName : std::string_view{info.baseName});
}

auto QqntEnvCacheOptimizer::attachToHost(const CloverNT::Plugin::PluginContext& ctx,
                                         const std::uintptr_t                   moduleBase,
                                         const std::size_t                      moduleSize,
                                         const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableQqntEnvCache) {
        return false;
    }

    const auto resolved = QqntEnvResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mDetail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().warn("[QqntEnvCache] {}", mDetail);
        return false;
    }

    if (!resolved->hasTarget()) {
        mDetail = std::format("no V8_THREAD_CHECK getenv target in '{}' (safe no-op)", moduleName);
        return false;
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    auto hook = CloverNT::Memory::Hook::Inline::CreateDirect<GetenvSig>(
            resolved->getenvBody, &directGetenv, state().origGetenv, hookOpts);

    if (!hook) {
        mDetail = std::format("failed to hook getenv @ {:#x}: {}", resolved->getenvBody, hook.error().message);
        ctx.logger().error("[QqntEnvCache] {}", mDetail);
        return false;
    }

    mResources.push_back(hold(std::move(*hook)));
    mModuleName = std::string{moduleName};
    mCallsites  = resolved->v8ThreadCheckCallsites;
    mDetail     = std::format("active on '{}' (direct, getenv={:#x}, V8_THREAD_CHECK callsites={})",
                              moduleName,
                              resolved->getenvBody,
                              resolved->v8ThreadCheckCallsites);
    mAttached.store(true, std::memory_order_release);
    return true;
}

auto QqntEnvCacheOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    std::string     summary = mDetail;
    if (mAttached.load(std::memory_order_acquire)) {
        const auto& st = state();
        summary        = std::format("{} | cacheHits={}, set={}",
                              mDetail,
                              st.cacheHits.load(std::memory_order_relaxed),
                              st.hasValue.load(std::memory_order_acquire));
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableQqntEnvCache,
            .active      = mAttached.load(std::memory_order_acquire),
            .summary     = std::move(summary),
    };
}

auto QqntEnvCacheOptimizer::envCacheStats() const -> QqntEnvCacheStats {
    std::lock_guard   lock(mMutex);
    const auto&       st = state();
    QqntEnvCacheStats out{};
    out.attached               = mAttached.load(std::memory_order_acquire);
    out.moduleName             = mModuleName;
    out.v8ThreadCheckCallsites = mCallsites;
    out.v8ThreadCheckCached    = st.initialized.load(std::memory_order_acquire);
    out.v8ThreadCheckSet       = st.hasValue.load(std::memory_order_acquire);
    out.cacheHits              = st.cacheHits.load(std::memory_order_relaxed);
    out.detail                 = mDetail;
    return out;
}

}
