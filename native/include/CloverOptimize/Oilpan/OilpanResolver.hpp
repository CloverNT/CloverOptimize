#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace CloverOptimize::Oilpan {

enum class OilpanResolveStatus : std::uint8_t {
    Vulnerable  = 0,
    NotAffected = 1,
};

struct OilpanPatchSite {
    std::uint32_t             rva{0};
    std::uint32_t             functionRva{0};
    std::vector<std::uint8_t> expectedOriginal;
    std::vector<std::uint8_t> replacement;
};

struct OilpanPatchPlan {
    OilpanResolveStatus status{OilpanResolveStatus::NotAffected};
    std::uint16_t       machine{0};
    std::uint32_t       timeDateStamp{0};
    std::uint32_t       sizeOfImage{0};
    std::uint32_t       freeMemoryHandlingOffset{0};
    std::uint32_t       finishIfRunningRva{0};
    std::uint32_t       freeFreeListRva{0};
    std::uint32_t       discardingFreeRva{0};
    std::uint32_t       engineBVtableCount{0};
    bool                decommitFlagVerified{false};
    std::uint8_t        decommitFlagDefault{0};
    std::string         note;

    OilpanPatchSite site0;

    std::vector<OilpanPatchSite> engineBGuards;

    [[nodiscard]] auto isPatchable() const noexcept -> bool {
        return status == OilpanResolveStatus::Vulnerable && site0.rva != 0 && !site0.expectedOriginal.empty() &&
               site0.expectedOriginal.size() == site0.replacement.size() && !engineBGuards.empty();
    }
};

class OilpanResolver {
public:

    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t runtimeBase)
            -> std::expected<OilpanPatchPlan, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<OilpanPatchPlan, std::string>;
};

}
