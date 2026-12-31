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

namespace CloverOptimize::Sqlite {

struct SqliteOptimizerStats {
    bool          attached{false};
    std::size_t   hooksInstalled{0};
    std::uint64_t connectionsOpened{0};
    std::uint64_t activeConnections{0};
    std::uint64_t multiInstanceRetries{0};
    std::uint64_t fullFsyncRewrites{0};
    std::uint64_t walNormalApplied{0};
    std::uint64_t cacheSizeTuned{0};
    std::uint64_t shrinkMemoryCalls{0};
    std::string   detail;
};

class SqliteOptimizer final : public Core::IOptimizationModule {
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

    SqliteOptimizer()           = default;
    ~SqliteOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "SqliteOptimizer";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "SQLite 多实例锁竞争修复与 WAL 缓存调优";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    void trimMemory(bool force) override;

    [[nodiscard]] auto sqliteStats() const -> SqliteOptimizerStats;

private:
    auto attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                         std::uintptr_t                         moduleBase,
                         std::size_t                            moduleSize,
                         std::string_view                       moduleName) -> bool;

    mutable std::mutex                      mMutex;
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    Core::OptimizeConfig                    mConfig{};
    std::atomic<bool>                       mAttached{false};
    std::size_t                             mHooksInstalled{0};
    std::string                             mDetail;
    std::vector<ResourceHandle>             mResources;
};

}
