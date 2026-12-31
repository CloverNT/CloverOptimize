#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <CloverNT/API/Plugin/Plugin.hpp>

#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Logger {

struct LoggerOptimizerStats {
    bool          attached{false};
    bool          sendLogHooked{false};
    bool          notifyMemberInfoHooked{false};
    std::int32_t  minLevel{3};
    std::uint64_t queriesIntercepted{0};
    std::uint64_t sendLogShortCircuits{0};
    std::uint64_t notifyMemberInfoSkips{0};
    std::string   detail;
};

class LoggerOptimizer final : public Core::IOptimizationModule {
public:
    struct IHeldResource {
        virtual ~IHeldResource() = default;
    };

    template <typename T>
    struct HeldResource final : IHeldResource {
        explicit HeldResource(T value) noexcept : resource(std::move(value)) {}
        T resource;
    };

    using ResourceHandle = std::unique_ptr<IHeldResource>;

    template <typename T>
    [[nodiscard]] static auto hold(T value) -> ResourceHandle {
        return std::make_unique<HeldResource<T>>(std::move(value));
    }

    LoggerOptimizer()           = default;
    ~LoggerOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "XLoggerThrottle";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "QQXlog 日志阈值拦截与渲染层前置过滤";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    void setMinLevel(std::int32_t level) noexcept;

    [[nodiscard]] auto loggerStats() const -> LoggerOptimizerStats;

private:
    auto attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                         std::uintptr_t                         moduleBase,
                         std::size_t                            moduleSize,
                         std::string_view                       moduleName) -> bool;

    mutable std::mutex                      mMutex;
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    Core::OptimizeConfig                    mConfig{};
    std::atomic<bool>                       mAttached{false};
    std::string                             mDetail;
    std::vector<ResourceHandle>             mResources;
};

}
