#pragma once

#include <atomic>
#include <cstddef>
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

struct ShiplyPollStats {
    bool          attached{false};
    std::int32_t  effectiveSliceMs{10};
    std::int32_t  effectiveIterations{10};
    bool          threadCapAttached{false};
    std::int32_t  maxQueueThreads{0};
    std::uint64_t threadsSaved{0};
    std::string   detail;
};

class ShiplyPollOptimizer final : public Core::IOptimizationModule {
public:
    ShiplyPollOptimizer()           = default;
    ~ShiplyPollOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "ShiplyPoll";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "Shiply 轮询定时器唤醒收敛与工作线程上限";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    [[nodiscard]] auto shiplyPollStats() const -> ShiplyPollStats;

private:
    using ResourceHandle = std::shared_ptr<void>;

    template <class T>
    static auto hold(T&& resource) -> ResourceHandle {
        return std::make_shared<std::decay_t<T>>(std::forward<T>(resource));
    }

    auto attachToShiply(const CloverNT::Plugin::PluginContext& ctx,
                        std::uintptr_t                         moduleBase,
                        std::size_t                            moduleSize,
                        std::string_view                       moduleName) -> bool;

    auto attachToShiplyDll(const CloverNT::Plugin::PluginContext& ctx,
                           std::uintptr_t                         moduleBase,
                           std::size_t                            moduleSize,
                           std::string_view                       moduleName) -> bool;

    mutable std::mutex                      mMutex;
    Core::OptimizeConfig                    mConfig{};
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    std::atomic<bool>                       mAttached{false};
    std::atomic<bool>                       mThreadCapAttached{false};
    std::int32_t                            mEffectiveSliceMs{10};
    std::int32_t                            mEffectiveIterations{10};
    std::string                             mDetail;
    std::string                             mThreadCapDetail;
    std::vector<ResourceHandle>             mResources;
};

}
