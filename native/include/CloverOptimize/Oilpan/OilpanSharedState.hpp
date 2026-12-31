#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "CloverOptimize/Oilpan/OilpanResolver.hpp"

namespace CloverOptimize::Oilpan {

inline constexpr std::uint32_t kOilpanSharedMagic      = 0x434F4F50u;
inline constexpr std::uint32_t kOilpanSharedVersion    = 1u;
inline constexpr std::size_t   kOilpanMaxGuards        = 16u;
inline constexpr std::size_t   kOilpanMaxSiteBytes     = 16u;
inline constexpr std::size_t   kOilpanSharedBufferSize = 4096u;

struct SerializedPatchSite {
    std::uint32_t rva{0};
    std::uint32_t functionRva{0};
    std::uint8_t  length{0};
    std::uint8_t  reserved[3]{};
    std::uint8_t  expectedOriginal[kOilpanMaxSiteBytes]{};
    std::uint8_t  replacement[kOilpanMaxSiteBytes]{};
};

struct alignas(8) OilpanSharedState {
    std::uint32_t              magic{0};
    std::uint32_t              version{0};
    std::atomic<std::uint32_t> ready{0};
    std::uint32_t              enabled{1};
    std::uint32_t              resolveStatus{0};
    std::uint16_t              machine{0};
    std::uint16_t              engineBGuardCount{0};
    std::uint32_t              qqntTimeDateStamp{0};
    std::uint32_t              qqntSizeOfImage{0};
    std::uint32_t              freeMemoryHandlingOffset{0};
    std::uint32_t              decommitFlagDefault{0};

    SerializedPatchSite site0{};
    SerializedPatchSite engineBGuards[kOilpanMaxGuards]{};

    std::atomic<std::uint32_t> renderersLoaded{0};
    std::atomic<std::uint32_t> renderersPatched{0};
    std::atomic<std::uint32_t> renderersAlreadyPatched{0};
    std::atomic<std::uint32_t> renderersNotAffected{0};
    std::atomic<std::uint32_t> renderersSkippedDisabled{0};
    std::atomic<std::uint32_t> renderersFailed{0};
};

static_assert(sizeof(OilpanSharedState) <= kOilpanSharedBufferSize);

[[nodiscard]] inline auto serializePatchSite(const OilpanPatchSite& src, SerializedPatchSite& dst) noexcept -> bool {
    if (src.rva == 0 || src.expectedOriginal.empty() || src.expectedOriginal.size() != src.replacement.size() ||
        src.expectedOriginal.size() > kOilpanMaxSiteBytes) {
        return false;
    }
    dst             = {};
    dst.rva         = src.rva;
    dst.functionRva = src.functionRva;
    dst.length      = static_cast<std::uint8_t>(src.expectedOriginal.size());
    std::memcpy(dst.expectedOriginal, src.expectedOriginal.data(), dst.length);
    std::memcpy(dst.replacement, src.replacement.data(), dst.length);
    return true;
}

[[nodiscard]] inline auto deserializePatchSite(const SerializedPatchSite& src, OilpanPatchSite& dst) -> bool {
    if (src.rva == 0 || src.length == 0 || src.length > kOilpanMaxSiteBytes) {
        return false;
    }
    dst.rva         = src.rva;
    dst.functionRva = src.functionRva;
    dst.expectedOriginal.assign(src.expectedOriginal, src.expectedOriginal + src.length);
    dst.replacement.assign(src.replacement, src.replacement + src.length);
    return true;
}

[[nodiscard]] inline auto oilpanSharedMemoryNameW(const std::uint32_t mainPid) -> std::wstring {
    return L"Local\\CloverOptimize_Oilpan_" + std::to_wstring(mainPid);
}

}
