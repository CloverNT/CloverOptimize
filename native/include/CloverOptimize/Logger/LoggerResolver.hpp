#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace CloverOptimize::Logger {

struct LoggerTargets {
    std::uint16_t  machine{0};
    std::uintptr_t isEnabledFor{0};
    std::uintptr_t xloggerLevel{0};
    std::uintptr_t sendLog{0};
    std::uintptr_t napiGetCbInfoSlot{0};
    std::uintptr_t napiGetValueInt32Slot{0};
    std::uintptr_t notifyMemberInfoToString{0};

    [[nodiscard]] auto hasTarget() const noexcept -> bool {
        return xloggerLevel != 0 || hasSendLogTarget() || notifyMemberInfoToString != 0;
    }

    [[nodiscard]] auto hasSendLogTarget() const noexcept -> bool {
        return sendLog != 0 && napiGetCbInfoSlot != 0 && napiGetValueInt32Slot != 0;
    }
};

class LoggerResolver {
public:
    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t baseAddress)
            -> std::expected<LoggerTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<LoggerTargets, std::string>;
};

}
