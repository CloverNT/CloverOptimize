#pragma once

#if defined(_WIN32)

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <Windows.h>

#include "CloverOptimize/Oilpan/OilpanResolver.hpp"

namespace CloverOptimize::Oilpan {

enum class ApplyPatchOutcome : std::uint8_t {
    Applied        = 0,
    AlreadyPatched = 1,
    Mismatch       = 2,
    Failed         = 3,
};

struct ApplyPatchResult {
    ApplyPatchOutcome outcome{ApplyPatchOutcome::Failed};
    std::string       detail;
};

namespace Detail {

    [[nodiscard]] inline auto writeCodeBytes(const std::uintptr_t address, const std::span<const std::uint8_t> bytes)
            noexcept -> bool {
        if (address == 0 || bytes.empty()) {
            return false;
        }
        auto* const ptr = reinterpret_cast<void*>(address);
        DWORD       oldProtect = 0;
        if (!VirtualProtect(ptr, bytes.size(), PAGE_EXECUTE_READWRITE, &oldProtect)) {
            return false;
        }
        std::memcpy(ptr, bytes.data(), bytes.size());
        DWORD dummy = 0;
        (void) VirtualProtect(ptr, bytes.size(), oldProtect, &dummy);
        (void) FlushInstructionCache(GetCurrentProcess(), ptr, bytes.size());
        return true;
    }

    [[nodiscard]] inline auto bytesEqualAt(const std::uintptr_t address, const std::span<const std::uint8_t> expected)
            noexcept -> bool {
        if (address == 0 || expected.empty()) {
            return false;
        }
        return std::memcmp(reinterpret_cast<const void*>(address), expected.data(), expected.size()) == 0;
    }

}

[[nodiscard]] inline auto applyOilpanPatchPlanInProcess(const std::uintptr_t   qqntBase,
                                                        const OilpanPatchPlan& plan) noexcept -> ApplyPatchResult {
    if (qqntBase == 0 || !plan.isPatchable()) {
        return {ApplyPatchOutcome::Failed, "invalid base address or unpatchable OilpanPatchPlan"};
    }

    bool allAlreadyPatched =
            Detail::bytesEqualAt(qqntBase + plan.site0.rva, plan.site0.replacement);
    bool allOriginal =
            Detail::bytesEqualAt(qqntBase + plan.site0.rva, plan.site0.expectedOriginal);

    for (const auto& g: plan.engineBGuards) {
        allAlreadyPatched = allAlreadyPatched && Detail::bytesEqualAt(qqntBase + g.rva, g.replacement);
        allOriginal       = allOriginal && Detail::bytesEqualAt(qqntBase + g.rva, g.expectedOriginal);
    }

    if (allAlreadyPatched) {
        return {ApplyPatchOutcome::AlreadyPatched, "all Oilpan Engine A/B patch sites already applied"};
    }
    if (!allOriginal) {
        return {ApplyPatchOutcome::Mismatch,
                "live QQNT.dll bytes do not match expected original bytes (fail-closed, zero writes)"};
    }

    std::vector<const OilpanPatchSite*> writtenGuards;
    writtenGuards.reserve(plan.engineBGuards.size());
    for (const auto& g: plan.engineBGuards) {
        if (!Detail::writeCodeBytes(qqntBase + g.rva, g.replacement) ||
            !Detail::bytesEqualAt(qqntBase + g.rva, g.replacement)) {
            for (const auto* prev: writtenGuards) {
                (void) Detail::writeCodeBytes(qqntBase + prev->rva, prev->expectedOriginal);
            }
            return {ApplyPatchOutcome::Failed,
                    std::format("failed to patch Engine B guard @ RVA {:#x}; rolled back", g.rva)};
        }
        writtenGuards.push_back(&g);
    }

    std::atomic_thread_fence(std::memory_order_seq_cst);

    if (!Detail::writeCodeBytes(qqntBase + plan.site0.rva, plan.site0.replacement) ||
        !Detail::bytesEqualAt(qqntBase + plan.site0.rva, plan.site0.replacement)) {
        (void) Detail::writeCodeBytes(qqntBase + plan.site0.rva, plan.site0.expectedOriginal);
        for (const auto* prev: writtenGuards) {
            (void) Detail::writeCodeBytes(qqntBase + prev->rva, prev->expectedOriginal);
        }
        return {ApplyPatchOutcome::Failed,
                std::format("failed to patch Site 0 @ RVA {:#x}; rolled back all guards", plan.site0.rva)};
    }

    return {ApplyPatchOutcome::Applied,
            std::format("patched Site0={:#x} + {} Engine B guard(s)", plan.site0.rva, plan.engineBGuards.size())};
}

}

#endif
