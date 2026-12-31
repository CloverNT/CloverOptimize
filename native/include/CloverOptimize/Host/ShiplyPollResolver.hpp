#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace CloverOptimize::Host {

struct ShiplyPollTargets {
    std::uint16_t machine{0};
    std::uint32_t guardImmRva{0};
    std::uint32_t sliceImmRva{0};
    std::uint32_t iterImmRva{0};

    [[nodiscard]] auto hasTargets() const noexcept -> bool {
        return guardImmRva != 0 && sliceImmRva != 0 && iterImmRva != 0;
    }
};

struct ShiplyThreadPoolTargets {
    std::uint16_t  machine{0};
    std::uintptr_t resHubQueueCtor{0};

    [[nodiscard]] auto hasTargets() const noexcept -> bool {
        return resHubQueueCtor != 0;
    }
};

class ShiplyPollResolver {
public:
    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage)
            -> std::expected<ShiplyPollTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<ShiplyPollTargets, std::string>;

    [[nodiscard]] static auto resolveShiplyThreadPool(std::span<const std::uint8_t> mappedImage,
                                                      std::uintptr_t                baseAddress)
            -> std::expected<ShiplyThreadPoolTargets, std::string>;

    [[nodiscard]] static auto resolveShiplyThreadPoolLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<ShiplyThreadPoolTargets, std::string>;
};

}
