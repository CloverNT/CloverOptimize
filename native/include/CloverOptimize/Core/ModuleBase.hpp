#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <CloverNT/API/Events/PlatformEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginContext.hpp>

#include "CloverOptimize/Core/Config.hpp"

namespace CloverOptimize::Core {

struct OptimizationStatus {
    std::string name;
    std::string description;
    bool        enabled{false};
    bool        active{false};
    std::string summary;
};

class IOptimizationModule {
public:
    virtual ~IOptimizationModule() = default;

    [[nodiscard]] virtual auto name() const noexcept -> std::string_view        = 0;
    [[nodiscard]] virtual auto description() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto initialize(const CloverNT::Plugin::PluginContext&               ctx,
                                          const OptimizeConfig&                                cfg,
                                          const std::weak_ptr<CloverNT::Plugin::Plugin>&       owner)
            -> CloverNT::Expected<void> = 0;

    virtual void onModuleLoaded(const CloverNT::Plugin::PluginContext&  ,
                                const CloverNT::Event::DllLoadInfo&  ) {}

    [[nodiscard]] virtual auto status() const -> OptimizationStatus = 0;

    virtual void trimMemory(bool  ) {}
};

class ModuleRegistry {
public:
    void registerModule(std::unique_ptr<IOptimizationModule> module);

    [[nodiscard]] auto initializeAll(const CloverNT::Plugin::PluginContext&         ctx,
                                     const OptimizeConfig&                          cfg,
                                     const std::weak_ptr<CloverNT::Plugin::Plugin>& owner) -> std::size_t;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx, const CloverNT::Event::DllLoadInfo& info);

    [[nodiscard]] auto statuses() const -> std::vector<OptimizationStatus>;

    void trimAll(bool force);

    [[nodiscard]] auto empty() const noexcept -> bool {
        return mModules.empty();
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return mModules.size();
    }

private:
    std::vector<std::unique_ptr<IOptimizationModule>> mModules;
};

}
