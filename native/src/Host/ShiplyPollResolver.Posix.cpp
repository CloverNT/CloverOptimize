#include "CloverOptimize/Host/ShiplyPollResolver.hpp"

namespace CloverOptimize::Host {

auto ShiplyPollResolver::resolve(std::span<const std::uint8_t>  )
        -> std::expected<ShiplyPollTargets, std::string> {
    return ShiplyPollTargets{};
}

auto ShiplyPollResolver::resolveLive(std::uintptr_t  , std::size_t  )
        -> std::expected<ShiplyPollTargets, std::string> {
    return ShiplyPollTargets{};
}

auto ShiplyPollResolver::resolveShiplyThreadPool(std::span<const std::uint8_t>  ,
                                                 std::uintptr_t  )
        -> std::expected<ShiplyThreadPoolTargets, std::string> {
    return ShiplyThreadPoolTargets{};
}

auto ShiplyPollResolver::resolveShiplyThreadPoolLive(std::uintptr_t  , std::size_t  )
        -> std::expected<ShiplyThreadPoolTargets, std::string> {
    return ShiplyThreadPoolTargets{};
}

}
