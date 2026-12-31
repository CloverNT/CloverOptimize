#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <CloverNT/API/Plugin/Plugin.hpp>

#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Host {

struct QqntEnvCacheStats {
    bool          attached{false};
    std::string   moduleName;
    std::uint32_t v8ThreadCheckCallsites{0};
    bool          v8ThreadCheckCached{false};
    bool          v8ThreadCheckSet{false};
    std::uint64_t cacheHits{0};
    std::string   detail;
};

class QqntEnvCacheOptimizer final : public Core::IOptimizationModule {
public:
    QqntEnvCacheOptimizer()           = default;
    ~QqntEnvCacheOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "QqntEnvCache";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "QQNT.dll 环境变量热路径查询缓存";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    [[nodiscard]] auto envCacheStats() const -> QqntEnvCacheStats;

private:
    using ResourceHandle = std::shared_ptr<void>;

    template <class T>
    static auto hold(T&& resource) -> ResourceHandle {
        return std::make_shared<std::decay_t<T>>(std::forward<T>(resource));
    }

    auto attachToHost(const CloverNT::Plugin::PluginContext& ctx,
                      std::uintptr_t                         moduleBase,
                      std::size_t                            moduleSize,
                      std::string_view                       moduleName) -> bool;

    mutable std::mutex                      mMutex;
    Core::OptimizeConfig                    mConfig{};
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    std::atomic<bool>                       mAttached{false};
    std::string                             mModuleName;
    std::uint32_t                           mCallsites{0};
    std::string                             mDetail;
    std::vector<ResourceHandle>             mResources;
};

}
