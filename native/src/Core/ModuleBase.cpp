#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Core {

void ModuleRegistry::registerModule(std::unique_ptr<IOptimizationModule> module) {
    if (module) {
        mModules.push_back(std::move(module));
    }
}

auto ModuleRegistry::initializeAll(const CloverNT::Plugin::PluginContext&         ctx,
                                   const OptimizeConfig&                          cfg,
                                   const std::weak_ptr<CloverNT::Plugin::Plugin>& owner) -> std::size_t {
    std::size_t succeeded = 0;
    for (const auto& mod: mModules) {
        if (auto res = mod->initialize(ctx, cfg, owner); !res) {
            ctx.logger().error("[{}] initialization failed: {}", mod->name(), res.error().message);
        } else {
            ++succeeded;
        }
    }
    return succeeded;
}

void ModuleRegistry::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                    const CloverNT::Event::DllLoadInfo&    info) {
    for (const auto& mod: mModules) {
        mod->onModuleLoaded(ctx, info);
    }
}

auto ModuleRegistry::statuses() const -> std::vector<OptimizationStatus> {
    std::vector<OptimizationStatus> result;
    result.reserve(mModules.size());
    for (const auto& mod: mModules) {
        result.push_back(mod->status());
    }
    return result;
}

void ModuleRegistry::trimAll(const bool force) {

    for (auto it = mModules.rbegin(); it != mModules.rend(); ++it) {
        (*it)->trimMemory(force);
    }
}

}
