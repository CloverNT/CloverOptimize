#include "CloverOptimize/Oilpan/OilpanPoolOptimizer.hpp"

namespace CloverOptimize::Oilpan {

struct OilpanPoolOptimizer::Impl {
    bool enabled{false};
};

OilpanPoolOptimizer::OilpanPoolOptimizer() : mImpl(std::make_unique<Impl>()) {}

OilpanPoolOptimizer::~OilpanPoolOptimizer() = default;

auto OilpanPoolOptimizer::initialize(const CloverNT::Plugin::PluginContext& ctx,
                                     const Core::OptimizeConfig&            cfg,
                                     const std::weak_ptr<CloverNT::Plugin::Plugin>&)
        -> CloverNT::Expected<void> {
    mImpl->enabled = cfg.enableOilpanPoolDecommit;
    return {};
}

void OilpanPoolOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext&,
                                         const CloverNT::Event::DllLoadInfo&) {}

auto OilpanPoolOptimizer::status() const -> Core::OptimizationStatus {
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mImpl->enabled,
            .active      = false,
            .summary     = "not needed on POSIX (Windows-only V8 regression)",
    };
}

auto OilpanPoolOptimizer::oilpanStats() const -> OilpanPoolStats {
    OilpanPoolStats out{};
    out.enabled       = mImpl->enabled;
    out.active        = false;
    out.resolveStatus = "not_applicable";
    out.detail        = "not needed on POSIX (Windows-only V8 regression)";
    return out;
}

}
