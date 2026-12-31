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

namespace CloverOptimize::Vips {

struct VipsCacheStats {
    bool          attached{false};
    bool          vipsInitialized{false};
    std::string   moduleName;
    std::size_t   configuredMaxMemBytes{0};
    int           configuredMaxOps{0};
    int           configuredMaxFiles{0};
    int           configuredMaxConcurrency{0};
    int           effectiveConcurrency{0};
    bool          glibThreadPoolTuned{false};
    int           glibMaxUnusedThreads{0};
    std::uint32_t glibMaxIdleTimeMs{0};
    std::size_t   trackedMemBytes{0};
    std::size_t   trackedMemHighwaterBytes{0};
    int           cachedOpsCount{0};
    std::uint64_t trimDropCount{0};
};

class VipsCacheOptimizer final : public Core::IOptimizationModule {
public:
    VipsCacheOptimizer()           = default;
    ~VipsCacheOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "VipsCache";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "libvips 图像操作缓存与线程池配额治理";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    void trimMemory(bool force) override;

    [[nodiscard]] auto vipsStats() const -> VipsCacheStats;

private:
    using SetMaxFn           = void (*)(int);
    using SetMaxMemFn        = void (*)(std::size_t);
    using GetMaxMemFn        = std::size_t (*)();
    using SetMaxFilesFn      = void (*)(int);
    using GetSizeFn          = int (*)();
    using SetConcurrencyFn   = void (*)(int);
    using GetConcurrencyFn   = int (*)();
    using TrackedGetMemFn    = std::size_t (*)();
    using TrackedGetHighFn   = std::size_t (*)();
    using GetArgv0Fn         = const char* (*)();
    using GlibSetMaxUnusedFn = void (*)(int);
    using GlibSetMaxIdleFn   = void (*)(unsigned int);
    using GlibGetMaxUnusedFn = int (*)();
    using GlibGetMaxIdleFn   = unsigned int (*)();

    struct VipsApi {
        SetMaxFn         setMax{nullptr};
        SetMaxMemFn      setMaxMem{nullptr};
        GetMaxMemFn      getMaxMem{nullptr};
        SetMaxFilesFn    setMaxFiles{nullptr};
        GetSizeFn        getSize{nullptr};
        SetConcurrencyFn setConcurrency{nullptr};
        GetConcurrencyFn getConcurrency{nullptr};
        TrackedGetMemFn  trackedGetMem{nullptr};
        TrackedGetHighFn trackedGetHighwater{nullptr};
        GetArgv0Fn       getArgv0{nullptr};
        std::uintptr_t   initAddr{0};
        std::uintptr_t   shutdownAddr{0};
    };

    struct GlibApi {
        GlibSetMaxUnusedFn setMaxUnused{nullptr};
        GlibSetMaxIdleFn   setMaxIdle{nullptr};
        GlibGetMaxUnusedFn getMaxUnused{nullptr};
        GlibGetMaxIdleFn   getMaxIdle{nullptr};
    };

    using ResourceHandle = std::shared_ptr<void>;

    template <class T>
    static auto hold(T&& resource) -> ResourceHandle {
        return std::make_shared<std::decay_t<T>>(std::forward<T>(resource));
    }

    auto attachToVips(const CloverNT::Plugin::PluginContext& ctx,
                      std::uintptr_t                         moduleBase,
                      std::string_view                       moduleName,
                      std::string_view                       modulePath) -> bool;

    auto tuneGlibThreadPool(const CloverNT::Plugin::PluginContext& ctx,
                            std::uintptr_t                         moduleBase,
                            std::string_view                       moduleName,
                            std::string_view                       modulePath) -> bool;

    void tryTuneLoadedGlib(const CloverNT::Plugin::PluginContext& ctx);

    void applyCapsLocked() noexcept;

    mutable std::mutex                      mMutex;
    Core::OptimizeConfig                    mConfig{};
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    std::atomic<bool>                       mAttached{false};
    std::atomic<bool>                       mVipsInitialized{false};
    std::atomic<bool>                       mVipsShuttingDown{false};
    std::atomic<bool>                       mCapsApplied{false};
    std::atomic<bool>                       mGlibTuned{false};
    VipsApi                                 mApi{};
    GlibApi                                 mGlibApi{};
    std::string                             mModuleName;
    std::string                             mDetail;
    std::atomic<std::uint64_t>              mTrimDrops{0};
    std::vector<ResourceHandle>             mResources;
};

}
