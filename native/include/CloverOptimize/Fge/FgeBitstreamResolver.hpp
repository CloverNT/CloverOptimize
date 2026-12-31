#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace CloverOptimize::Fge {

struct FgeBitstreamTargets {
    std::uint16_t  machine{0};
    std::uintptr_t readBits{0};
    std::uintptr_t readVbr{0};
    std::uintptr_t refill{0};
    std::uintptr_t abortFn{0};
    bool           refillLayoutVerified{false};

    [[nodiscard]] bool hasTargets() const noexcept {
        return readBits != 0 && readVbr != 0 && refill != 0 && abortFn != 0;
    }
};

class FgeBitstreamResolver {
public:
    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t baseAddress)
            -> std::expected<FgeBitstreamTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<FgeBitstreamTargets, std::string>;
};

}
