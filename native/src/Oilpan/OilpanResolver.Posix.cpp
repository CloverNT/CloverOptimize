#include "CloverOptimize/Oilpan/OilpanResolver.hpp"

namespace CloverOptimize::Oilpan {

auto OilpanResolver::resolve(std::span<const std::uint8_t>, std::uintptr_t)
        -> std::expected<OilpanPatchPlan, std::string> {
    OilpanPatchPlan out{};
    out.status = OilpanResolveStatus::NotAffected;
    out.note   = "not applicable on POSIX (Windows-only V8 regression)";
    return out;
}

auto OilpanResolver::resolveLive(std::uintptr_t, std::size_t) -> std::expected<OilpanPatchPlan, std::string> {
    OilpanPatchPlan out{};
    out.status = OilpanResolveStatus::NotAffected;
    out.note   = "not applicable on POSIX (Windows-only V8 regression)";
    return out;
}

}
