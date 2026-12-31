#include "CloverOptimize/Vips/VipsCacheOptimizer.hpp"

#include <format>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"

namespace CloverOptimize::Vips {
namespace {

    constexpr std::size_t kBytesPerMiB  = 1024u * 1024u;
    constexpr int         kHookPriority = -500;

    using VipsInitSig           = int(const char*);
    using VipsShutdownSig       = void();
    using VipsSetConcurrencySig = void(int);

    std::atomic<VipsSetConcurrencySig*> gOrigVipsSetConcurrency{nullptr};
    std::atomic<int>                    gVipsMaxConcurrency{0};

    void directVipsConcurrencySet(int threads) noexcept {
        const int cap = gVipsMaxConcurrency.load(std::memory_order_relaxed);
        if (cap > 0 && (threads <= 0 || threads > cap)) {
            threads = cap;
        }
        if (auto* const orig = gOrigVipsSetConcurrency.load(std::memory_order_acquire); orig != nullptr) {
            orig(threads);
        }
    }

    constexpr std::string_view kKnownVipsModuleNames[] = {
#if defined(CloverNT_SYSTEM_WINDOWS)
            "libvips-42.dll",
            "libvips.dll",
#elif defined(CloverNT_SYSTEM_MACOS)
            "libvips.42.dylib",
            "libvips.dylib",
#else
            "libvips.so.42",
            "libvips.so",
#endif
    };

    constexpr std::string_view kKnownGlibModuleNames[] = {
#if defined(CloverNT_SYSTEM_WINDOWS)
            "libglib-2.0-0.dll",
            "libglib-2.0.dll",
#elif defined(CloverNT_SYSTEM_MACOS)
            "libglib-2.0.0.dylib",
            "libglib-2.0.dylib",
#else
            "libglib-2.0.so.0",
            "libglib-2.0.so",
#endif
    };

}

auto VipsCacheOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                    const Core::OptimizeConfig&                    cfg,
                                    const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }

    gVipsMaxConcurrency.store(cfg.vipsMaxConcurrency, std::memory_order_release);

    if (!cfg.enableVipsCacheLimit) {
        std::lock_guard lock(mMutex);
        mDetail = "disabled by config";
        return {};
    }

    tryTuneLoadedGlib(ctx);

    for (const auto modName: kKnownVipsModuleNames) {
        if (const auto mod = CloverNT::Memory::FindModule(modName)) {
            if (attachToVips(ctx, mod->base(), modName, mod->name())) {
                return {};
            }
        }
    }

    {
        std::lock_guard lock(mMutex);
        mDetail = "waiting for libvips load";
    }
    return {};
}

void VipsCacheOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                        const CloverNT::Event::DllLoadInfo&    info) {
    const std::string_view probeName = info.baseName.empty() ? info.fullPath : info.baseName;
    if (!mGlibTuned.load(std::memory_order_acquire) && Core::Platform::isGlibModuleName(probeName)) {
        (void) tuneGlibThreadPool(ctx,
                                  static_cast<std::uintptr_t>(info.baseAddress),
                                  info.baseName.empty() ? probeName : std::string_view{info.baseName},
                                  info.fullPath);
    }
    if (mAttached.load(std::memory_order_acquire)) {
        return;
    }
    if (!Core::Platform::isVipsModuleName(probeName)) {
        return;
    }
    (void) attachToVips(ctx,
                        static_cast<std::uintptr_t>(info.baseAddress),
                        info.baseName.empty() ? probeName : std::string_view{info.baseName},
                        info.fullPath);
    tryTuneLoadedGlib(ctx);
}

void VipsCacheOptimizer::tryTuneLoadedGlib(const CloverNT::Plugin::PluginContext& ctx) {
    if (mGlibTuned.load(std::memory_order_acquire)) {
        return;
    }
    for (const auto modName: kKnownGlibModuleNames) {
        if (const auto mod = CloverNT::Memory::FindModule(modName)) {
            if (tuneGlibThreadPool(ctx, mod->base(), modName, mod->name())) {
                return;
            }
        }
    }
}

auto VipsCacheOptimizer::tuneGlibThreadPool(const CloverNT::Plugin::PluginContext& ctx,
                                            const std::uintptr_t                   moduleBase,
                                            const std::string_view                 moduleName,
                                            const std::string_view                 modulePath) -> bool {
    std::lock_guard lock(mMutex);
    if (mGlibTuned.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableVipsCacheLimit) {
        return false;
    }

    const std::string_view lookupPath = modulePath.empty() ? moduleName : modulePath;
    auto                   loadSym    = [&](const char* const sym) noexcept -> void* {
        return Core::Platform::findExportSymbol(moduleBase, lookupPath, sym);
    };

    GlibApi gapi{};
    gapi.setMaxUnused = reinterpret_cast<GlibSetMaxUnusedFn>(loadSym("g_thread_pool_set_max_unused_threads"));
    gapi.setMaxIdle   = reinterpret_cast<GlibSetMaxIdleFn>(loadSym("g_thread_pool_set_max_idle_time"));
    gapi.getMaxUnused = reinterpret_cast<GlibGetMaxUnusedFn>(loadSym("g_thread_pool_get_max_unused_threads"));
    gapi.getMaxIdle   = reinterpret_cast<GlibGetMaxIdleFn>(loadSym("g_thread_pool_get_max_idle_time"));
    if (gapi.setMaxUnused == nullptr && gapi.setMaxIdle == nullptr) {
        return false;
    }

    if (gapi.setMaxUnused != nullptr) {
        gapi.setMaxUnused(mConfig.glibMaxUnusedThreads);
    }
    if (gapi.setMaxIdle != nullptr && mConfig.glibMaxIdleTimeMs > 0) {
        gapi.setMaxIdle(static_cast<unsigned int>(mConfig.glibMaxIdleTimeMs));
    }

    mGlibApi = gapi;
    mGlibTuned.store(true, std::memory_order_release);
    return true;
}

void VipsCacheOptimizer::applyCapsLocked() noexcept {
    if (mVipsShuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    const std::size_t maxMemBytes = static_cast<std::size_t>(mConfig.vipsMaxMemMb) * kBytesPerMiB;
    if (mApi.setMaxMem != nullptr) {
        mApi.setMaxMem(maxMemBytes);
    }
    if (mApi.setMax != nullptr) {
        mApi.setMax(mConfig.vipsMaxOps);
    }
    if (mApi.setMaxFiles != nullptr) {
        mApi.setMaxFiles(mConfig.vipsMaxFiles);
    }
    if (mConfig.vipsMaxConcurrency > 0) {
        if (auto* const origSetConc = gOrigVipsSetConcurrency.load(std::memory_order_acquire); origSetConc != nullptr) {
            origSetConc(mConfig.vipsMaxConcurrency);
        } else if (mApi.setConcurrency != nullptr) {
            mApi.setConcurrency(mConfig.vipsMaxConcurrency);
        }
    }
    mCapsApplied.store(true, std::memory_order_release);
}

auto VipsCacheOptimizer::attachToVips(const CloverNT::Plugin::PluginContext& ctx,
                                      const std::uintptr_t                   moduleBase,
                                      const std::string_view                 moduleName,
                                      const std::string_view                 modulePath) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableVipsCacheLimit) {
        return false;
    }

    const std::string_view lookupPath = modulePath.empty() ? moduleName : modulePath;
    auto                   loadSym    = [&](const char* const sym) noexcept -> void* {
        return Core::Platform::findExportSymbol(moduleBase, lookupPath, sym);
    };

    VipsApi api{};
    api.setMax              = reinterpret_cast<SetMaxFn>(loadSym("vips_cache_set_max"));
    api.setMaxMem           = reinterpret_cast<SetMaxMemFn>(loadSym("vips_cache_set_max_mem"));
    api.getMaxMem           = reinterpret_cast<GetMaxMemFn>(loadSym("vips_cache_get_max_mem"));
    api.setMaxFiles         = reinterpret_cast<SetMaxFilesFn>(loadSym("vips_cache_set_max_files"));

    api.getSize             = reinterpret_cast<GetSizeFn>(loadSym("vips_cache_get_size"));
    api.setConcurrency      = reinterpret_cast<SetConcurrencyFn>(loadSym("vips_concurrency_set"));
    api.getConcurrency      = reinterpret_cast<GetConcurrencyFn>(loadSym("vips_concurrency_get"));
    api.trackedGetMem       = reinterpret_cast<TrackedGetMemFn>(loadSym("vips_tracked_get_mem"));
    api.trackedGetHighwater = reinterpret_cast<TrackedGetHighFn>(loadSym("vips_tracked_get_mem_highwater"));
    api.getArgv0            = reinterpret_cast<GetArgv0Fn>(loadSym("vips_get_argv0"));
    api.initAddr            = reinterpret_cast<std::uintptr_t>(loadSym("vips_init"));
    api.shutdownAddr        = reinterpret_cast<std::uintptr_t>(loadSym("vips_shutdown"));

    if (api.setMax == nullptr && api.setMaxMem == nullptr && api.setMaxFiles == nullptr) {
        mDetail = std::format("no libvips cache exports found in '{}'", moduleName);
        ctx.logger().warn("[VipsCache] {}", mDetail);
        return false;
    }

    mApi        = api;
    mModuleName = std::string{moduleName};

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    if (mConfig.vipsMaxConcurrency > 0 && mApi.setConcurrency != nullptr) {
        if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<VipsSetConcurrencySig>(
                    reinterpret_cast<std::uintptr_t>(mApi.setConcurrency),
                    &directVipsConcurrencySet,
                    gOrigVipsSetConcurrency,
                    hookOpts)) {
            mResources.push_back(hold(std::move(*h)));
        }
    }

    if (mApi.shutdownAddr != 0) {
        if (auto h = CloverNT::Memory::Hook::Inline::Create<VipsShutdownSig>(
                    mApi.shutdownAddr,
                    [this](CloverNT::Memory::Hook::OriginalFunction<VipsShutdownSig>& orig) {
                        {
                            std::lock_guard guard(mMutex);
                            mVipsShuttingDown.store(true, std::memory_order_release);
                            mVipsInitialized.store(false, std::memory_order_release);
                        }
                        orig();
                    },
                    hookOpts)) {
            mResources.push_back(hold(std::move(*h)));
        }
    }

    bool initHooked = false;
    if (mApi.initAddr != 0) {
        if (auto h = CloverNT::Memory::Hook::Inline::Create<VipsInitSig>(
                    mApi.initAddr,
                    [this](CloverNT::Memory::Hook::OriginalFunction<VipsInitSig>& orig,
                           const char* const                                      argv0) -> int {
                        const int rc = orig(argv0);
                        if (rc == 0 && !mVipsShuttingDown.load(std::memory_order_acquire)) {
                            std::lock_guard guard(mMutex);
                            mVipsInitialized.store(true, std::memory_order_release);
                            applyCapsLocked();
                            mDetail = std::format("capped '{}' (maxMem={} MiB, maxOps={}, maxFiles={}, conc={})",
                                                  mModuleName,
                                                  mConfig.vipsMaxMemMb,
                                                  mConfig.vipsMaxOps,
                                                  mConfig.vipsMaxFiles,
                                                  mApi.getConcurrency != nullptr ? mApi.getConcurrency()
                                                                                 : mConfig.vipsMaxConcurrency);
                        }
                        return rc;
                    },
                    hookOpts)) {
            mResources.push_back(hold(std::move(*h)));
            initHooked = true;
        }
    }

    const bool alreadyInitialized = (mApi.getArgv0 != nullptr && mApi.getArgv0() != nullptr);
    if (alreadyInitialized) {
        mVipsInitialized.store(true, std::memory_order_release);
        applyCapsLocked();
        mDetail = std::format("capped '{}' (maxMem={} MiB, maxOps={}, maxFiles={}, conc={})",
                              moduleName,
                              mConfig.vipsMaxMemMb,
                              mConfig.vipsMaxOps,
                              mConfig.vipsMaxFiles,
                              mApi.getConcurrency != nullptr ? mApi.getConcurrency() : mConfig.vipsMaxConcurrency);
    } else if (initHooked || mApi.getArgv0 != nullptr) {
        mDetail = std::format("armed on '{}' (waiting for vips_init; cap={} MiB / {} ops / {} files)",
                              moduleName,
                              mConfig.vipsMaxMemMb,
                              mConfig.vipsMaxOps,
                              mConfig.vipsMaxFiles);
    } else {
        mDetail = std::format("skipped '{}' (cannot verify vips_init readiness safely)", moduleName);
        ctx.logger().warn("[VipsCache] {}", mDetail);
        return false;
    }

    mAttached.store(true, std::memory_order_release);

    return true;
}

auto VipsCacheOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    std::string     summary = mDetail;
    const bool      ready   = mAttached.load(std::memory_order_acquire) &&
                              mVipsInitialized.load(std::memory_order_acquire) &&
                              !mVipsShuttingDown.load(std::memory_order_acquire);
    if (ready && mApi.trackedGetMem != nullptr && mApi.getSize != nullptr) {
        const double trackedMiB = static_cast<double>(mApi.trackedGetMem()) / static_cast<double>(kBytesPerMiB);
        const int    effConc    = mApi.getConcurrency != nullptr ? mApi.getConcurrency() : mConfig.vipsMaxConcurrency;
        summary                 = std::format("{} | live={:.2f} MiB, cachedOps={}, conc={}, glibPool={}, drops={}",
                              mDetail,
                              trackedMiB,
                              mApi.getSize(),
                              effConc,
                              mGlibTuned.load(std::memory_order_acquire) ? "tuned" : "default",
                              mTrimDrops.load(std::memory_order_relaxed));
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableVipsCacheLimit,
            .active      = mAttached.load(std::memory_order_acquire),
            .summary     = std::move(summary),
    };
}

void VipsCacheOptimizer::trimMemory(const bool force) {
    if (!mAttached.load(std::memory_order_acquire) || mVipsShuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard lock(mMutex);
    if (mVipsShuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    if (!mVipsInitialized.load(std::memory_order_acquire)) {
        if (mApi.getArgv0 != nullptr && mApi.getArgv0() != nullptr) {
            mVipsInitialized.store(true, std::memory_order_release);
            applyCapsLocked();
            mDetail = std::format("capped '{}' (maxMem={} MiB, maxOps={}, maxFiles={})",
                                  mModuleName,
                                  mConfig.vipsMaxMemMb,
                                  mConfig.vipsMaxOps,
                                  mConfig.vipsMaxFiles);
        } else {
            return;
        }
    }

    const std::size_t maxMem = static_cast<std::size_t>(mConfig.vipsMaxMemMb) * kBytesPerMiB;
    const bool        concDrifted =
            mConfig.vipsMaxConcurrency > 0 && mApi.getConcurrency != nullptr &&
            mApi.getConcurrency() > mConfig.vipsMaxConcurrency;
    if ((mApi.getMaxMem != nullptr && mApi.getMaxMem() > maxMem) || concDrifted) {
        applyCapsLocked();
    }
    if (mApi.setMax == nullptr) {
        return;
    }

    bool shouldEvict = force;
    if (!shouldEvict && mApi.trackedGetMem != nullptr && mApi.trackedGetMem() > (maxMem / 2u)) {
        shouldEvict = true;
    }
    if (!shouldEvict) {
        return;
    }

    mApi.setMax(0);
    if (mConfig.vipsMaxOps > 0) {
        mApi.setMax(mConfig.vipsMaxOps);
    }
    mTrimDrops.fetch_add(1, std::memory_order_relaxed);
}

auto VipsCacheOptimizer::vipsStats() const -> VipsCacheStats {
    std::lock_guard lock(mMutex);
    VipsCacheStats  out{};
    out.attached              = mAttached.load(std::memory_order_acquire);
    out.vipsInitialized       = mVipsInitialized.load(std::memory_order_acquire);
    out.moduleName            = mModuleName;
    out.configuredMaxMemBytes    = static_cast<std::size_t>(mConfig.vipsMaxMemMb) * kBytesPerMiB;
    out.configuredMaxOps         = mConfig.vipsMaxOps;
    out.configuredMaxFiles       = mConfig.vipsMaxFiles;
    out.configuredMaxConcurrency = mConfig.vipsMaxConcurrency;
    out.glibThreadPoolTuned      = mGlibTuned.load(std::memory_order_acquire);
    if (out.glibThreadPoolTuned) {
        out.glibMaxUnusedThreads = mGlibApi.getMaxUnused != nullptr ? mGlibApi.getMaxUnused() : mConfig.glibMaxUnusedThreads;
        out.glibMaxIdleTimeMs    = mGlibApi.getMaxIdle != nullptr ? mGlibApi.getMaxIdle()
                                                                  : static_cast<std::uint32_t>(mConfig.glibMaxIdleTimeMs);
    }
    out.trimDropCount            = mTrimDrops.load(std::memory_order_relaxed);
    if (out.attached && out.vipsInitialized && !mVipsShuttingDown.load(std::memory_order_acquire)) {
        if (mApi.getConcurrency != nullptr) {
            out.effectiveConcurrency = mApi.getConcurrency();
        }
        if (mApi.trackedGetMem != nullptr) {
            out.trackedMemBytes = mApi.trackedGetMem();
        }
        if (mApi.trackedGetHighwater != nullptr) {
            out.trackedMemHighwaterBytes = mApi.trackedGetHighwater();
        }
        if (mApi.getSize != nullptr) {
            out.cachedOpsCount = mApi.getSize();
        }
    }
    return out;
}

}
