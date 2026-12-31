#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <Windows.h>
#include <tlhelp32.h>

#include "CloverOptimize/Oilpan/OilpanPatcher.hpp"
#include "CloverOptimize/Oilpan/OilpanResolver.hpp"
#include "CloverOptimize/Oilpan/OilpanSharedState.hpp"

namespace {

using namespace CloverOptimize::Oilpan;

std::atomic<bool> gInitialized{false};

struct PeBasicInfo {
    std::uintptr_t base{0};
    std::uint32_t  sizeOfImage{0};
    std::uint32_t  timeDateStamp{0};
};

[[nodiscard]] auto queryQqntPeInfo() noexcept -> std::optional<PeBasicInfo> {
    HMODULE mod = GetModuleHandleW(L"QQNT.dll");
    if (mod == nullptr) {
        return std::nullopt;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return std::nullopt;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<std::size_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.SizeOfImage < 0x1000u) {
        return std::nullopt;
    }
    return PeBasicInfo{
            .base          = base,
            .sizeOfImage   = nt->OptionalHeader.SizeOfImage,
            .timeDateStamp = nt->FileHeader.TimeDateStamp,
    };
}

[[nodiscard]] auto resolveMainPid() noexcept -> std::uint32_t {
    char envBuf[32]{};
    if (GetEnvironmentVariableA("CLOVERNT_MAIN_PID", envBuf, sizeof(envBuf)) > 0 && envBuf[0] != '\0') {
        const auto parsed = static_cast<std::uint32_t>(std::strtoul(envBuf, nullptr, 10));
        if (parsed != 0) {
            return parsed;
        }
    }
    const DWORD  self = GetCurrentProcessId();
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{.dwSize = sizeof(entry)};
    std::uint32_t   ppid = 0;
    if (Process32FirstW(snap, &entry)) {
        do {
            if (entry.th32ProcessID == self) {
                ppid = static_cast<std::uint32_t>(entry.th32ParentProcessID);
                break;
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return ppid;
}

struct SharedStateView {
    HANDLE             handle{nullptr};
    OilpanSharedState* state{nullptr};

    SharedStateView() {
        const auto mainPid = resolveMainPid();
        if (mainPid == 0) {
            return;
        }
        const auto name = oilpanSharedMemoryNameW(mainPid);
        HANDLE     h    = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
        if (h == nullptr) {
            return;
        }
        void* view = MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kOilpanSharedBufferSize);
        if (view == nullptr) {
            CloseHandle(h);
            return;
        }
        auto* st = static_cast<OilpanSharedState*>(view);
        if (st->magic != kOilpanSharedMagic || st->version != kOilpanSharedVersion) {
            UnmapViewOfFile(view);
            CloseHandle(h);
            return;
        }
        handle = h;
        state  = st;
    }

    ~SharedStateView() {
        if (state != nullptr) {
            UnmapViewOfFile(state);
            state = nullptr;
        }
        if (handle != nullptr) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    SharedStateView(const SharedStateView&)            = delete;
    SharedStateView& operator=(const SharedStateView&) = delete;
};

[[nodiscard]] auto tryLoadPreResolvedPlan(const OilpanSharedState& shared, const PeBasicInfo& qqnt)
        -> std::optional<OilpanPatchPlan> {
    if (shared.resolveStatus != 1u || shared.qqntTimeDateStamp != qqnt.timeDateStamp ||
        shared.qqntSizeOfImage != qqnt.sizeOfImage || shared.engineBGuardCount == 0u ||
        shared.engineBGuardCount > kOilpanMaxGuards) {
        return std::nullopt;
    }

    OilpanPatchPlan plan{};
    plan.status                   = OilpanResolveStatus::Vulnerable;
    plan.machine                  = shared.machine;
    plan.timeDateStamp            = shared.qqntTimeDateStamp;
    plan.sizeOfImage              = shared.qqntSizeOfImage;
    plan.freeMemoryHandlingOffset = shared.freeMemoryHandlingOffset;
    plan.decommitFlagDefault      = static_cast<std::uint8_t>(shared.decommitFlagDefault);
    plan.decommitFlagVerified     = true;

    if (!deserializePatchSite(shared.site0, plan.site0)) {
        return std::nullopt;
    }
    plan.engineBGuards.reserve(shared.engineBGuardCount);
    for (std::uint16_t i = 0; i < shared.engineBGuardCount; ++i) {
        OilpanPatchSite site{};
        if (!deserializePatchSite(shared.engineBGuards[i], site)) {
            return std::nullopt;
        }
        plan.engineBGuards.push_back(std::move(site));
    }
    return plan.isPatchable() ? std::optional<OilpanPatchPlan>{std::move(plan)} : std::nullopt;
}

void runOilpanRendererPatch() noexcept {
    if (gInitialized.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    try {
        SharedStateView shm;
        if (shm.state != nullptr) {
            shm.state->renderersLoaded.fetch_add(1u, std::memory_order_relaxed);
            for (int wait = 0; wait < 25 && shm.state->ready.load(std::memory_order_acquire) == 0u; ++wait) {
                Sleep(2);
            }
            if (shm.state->ready.load(std::memory_order_acquire) != 0u) {
                if (shm.state->enabled == 0u) {
                    shm.state->renderersSkippedDisabled.fetch_add(1u, std::memory_order_relaxed);
                    return;
                }
                if (shm.state->resolveStatus == 2u) {
                    shm.state->renderersNotAffected.fetch_add(1u, std::memory_order_relaxed);
                    return;
                }
            }
        }

        const auto qqnt = queryQqntPeInfo();
        if (!qqnt) {
            if (shm.state != nullptr) {
                shm.state->renderersFailed.fetch_add(1u, std::memory_order_relaxed);
            }
            return;
        }

        std::optional<OilpanPatchPlan> plan;
        if (shm.state != nullptr && shm.state->ready.load(std::memory_order_acquire) != 0u) {
            plan = tryLoadPreResolvedPlan(*shm.state, *qqnt);
        }

        if (!plan) {
            auto resolved = OilpanResolver::resolveLive(qqnt->base, qqnt->sizeOfImage);
            if (!resolved) {
                if (shm.state != nullptr) {
                    shm.state->renderersFailed.fetch_add(1u, std::memory_order_relaxed);
                }
                return;
            }
            if (resolved->status == OilpanResolveStatus::NotAffected) {
                if (shm.state != nullptr) {
                    shm.state->renderersNotAffected.fetch_add(1u, std::memory_order_relaxed);
                }
                return;
            }
            plan = std::move(*resolved);
        }

        const auto applied = applyOilpanPatchPlanInProcess(qqnt->base, *plan);
        if (shm.state != nullptr) {
            switch (applied.outcome) {
            case ApplyPatchOutcome::Applied:
                shm.state->renderersPatched.fetch_add(1u, std::memory_order_relaxed);
                break;
            case ApplyPatchOutcome::AlreadyPatched:
                shm.state->renderersAlreadyPatched.fetch_add(1u, std::memory_order_relaxed);
                break;
            case ApplyPatchOutcome::Mismatch:
            case ApplyPatchOutcome::Failed:
                shm.state->renderersFailed.fetch_add(1u, std::memory_order_relaxed);
                break;
            }
        }
    } catch (...) {}
}

}

extern "C" __declspec(dllexport) void clovernt_renderer_load() {
    runOilpanRendererPatch();
}

BOOL WINAPI DllMain(HINSTANCE hModule, const DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
