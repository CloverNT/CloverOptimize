#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace CloverOptimize::Host {

struct QqntEnvTargets {
    std::uint16_t  machine{0};
    std::uintptr_t getenvStub{0};
    std::uintptr_t getenvBody{0};
    std::uint32_t  v8ThreadCheckCallsites{0};

    [[nodiscard]] bool hasTarget() const noexcept {
        return getenvBody != 0 && v8ThreadCheckCallsites > 0;
    }
};

class QqntEnvResolver {
public:
    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t baseAddress)
            -> std::expected<QqntEnvTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<QqntEnvTargets, std::string>;
};

}
