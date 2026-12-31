#include "CloverOptimize/Host/QqntEnvResolver.hpp"

namespace CloverOptimize::Host {

auto QqntEnvResolver::resolve(std::span<const std::uint8_t>  , std::uintptr_t  )
        -> std::expected<QqntEnvTargets, std::string> {
    return QqntEnvTargets{};
}

auto QqntEnvResolver::resolveLive(std::uintptr_t  , std::size_t  )
        -> std::expected<QqntEnvTargets, std::string> {
    return QqntEnvTargets{};
}

}
