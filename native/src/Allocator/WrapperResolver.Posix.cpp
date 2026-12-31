#include "CloverOptimize/Allocator/WrapperResolver.hpp"

namespace CloverOptimize::Allocator {

auto WrapperResolver::resolve(std::span<const std::uint8_t>  , std::uintptr_t  )
        -> std::expected<WrapperTargets, std::string> {
    return std::unexpected("wrapper.node PE structural resolution is currently implemented for Windows targets");
}

auto WrapperResolver::resolveLive(std::uintptr_t  , std::size_t  )
        -> std::expected<WrapperTargets, std::string> {
    return std::unexpected("wrapper.node PE structural resolution is currently implemented for Windows targets");
}

}
