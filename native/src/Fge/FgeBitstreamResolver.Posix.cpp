#include "CloverOptimize/Fge/FgeBitstreamResolver.hpp"

namespace CloverOptimize::Fge {

auto FgeBitstreamResolver::resolve(std::span<const std::uint8_t>  , std::uintptr_t  )
        -> std::expected<FgeBitstreamTargets, std::string> {
    return FgeBitstreamTargets{};
}

auto FgeBitstreamResolver::resolveLive(std::uintptr_t  , std::size_t  )
        -> std::expected<FgeBitstreamTargets, std::string> {
    return FgeBitstreamTargets{};
}

}
