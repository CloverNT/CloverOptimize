#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace CloverOptimize::Allocator {

struct WrapperTargets {
    std::uint16_t  machine{0};
    std::uintptr_t imageBase{0};
    std::uintptr_t isNoTcmalloc{0};

    std::vector<std::uintptr_t> opNew;
    std::vector<std::uintptr_t> opDelete;
    std::vector<std::uintptr_t> opNewNothrow;

    std::uintptr_t tcNew{0};
    std::uintptr_t tcDelete{0};
    std::uintptr_t tcNewNothrow{0};

    std::uintptr_t crtHeapHandle{0};
    std::uintptr_t mallocBase{0};
    std::uintptr_t callocBase{0};
    std::uintptr_t freeBase{0};
    std::uintptr_t reallocBase{0};
    std::uintptr_t expandBase{0};
    std::uintptr_t msizeBase{0};

    std::size_t tlsCallbackCount{0};

    [[nodiscard]] auto hasCompleteCppTargets() const noexcept -> bool {
        return !opNew.empty() && !opDelete.empty() && opNew.size() <= 2 && opDelete.size() <= 2;
    }

    [[nodiscard]] auto hasCompleteCrtTargets() const noexcept -> bool {

        return mallocBase != 0 && callocBase != 0 && freeBase != 0 && reallocBase != 0;
    }
};

class WrapperResolver {
public:

    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t runtimeBase)
            -> std::expected<WrapperTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<WrapperTargets, std::string>;
};

}
