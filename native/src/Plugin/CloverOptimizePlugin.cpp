#include "CloverOptimize/Plugin/CloverOptimizePlugin.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <CloverNT/API/Events/PlatformEvents.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>

#include "CloverOptimize/Allocator/MimallocBackend.hpp"
#include "CloverOptimize/Allocator/WrapperAllocatorOptimizer.hpp"
#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Fge/FgeBitstreamOptimizer.hpp"
#include "CloverOptimize/Host/QqntEnvCacheOptimizer.hpp"
#include "CloverOptimize/Host/ShiplyPollOptimizer.hpp"
#include "CloverOptimize/Logger/LoggerOptimizer.hpp"
#include "CloverOptimize/Oilpan/OilpanPoolOptimizer.hpp"
#include "CloverOptimize/Sqlite/SqliteOptimizer.hpp"
#include "CloverOptimize/Vips/VipsCacheOptimizer.hpp"

namespace CloverOptimize::Plugin {

CloverOptimizePlugin::~CloverOptimizePlugin() {
    stopIdleTrimScheduler();
}

bool CloverOptimizePlugin::load() {
    mSubscriptions.clear();
    mBridgeHandles.clear();
    mOwner = CloverNT::Plugin::PluginManager::currentPlugin();

    auto cfgWrap = config(Core::OptimizeConfig{});
    {
        std::lock_guard lock(mConfigMutex);
        mConfig = cfgWrap.get();
        Core::sanitizeConfig(mConfig);
    }

    mRegistry.registerModule(std::make_unique<Allocator::WrapperAllocatorOptimizer>());

    auto vipsMod = std::make_unique<Vips::VipsCacheOptimizer>();
    mVipsModule  = vipsMod.get();
    mRegistry.registerModule(std::move(vipsMod));

    auto sqliteMod = std::make_unique<Sqlite::SqliteOptimizer>();
    mSqliteModule  = sqliteMod.get();
    mRegistry.registerModule(std::move(sqliteMod));

    auto loggerMod = std::make_unique<Logger::LoggerOptimizer>();
    mLoggerModule  = loggerMod.get();
    mRegistry.registerModule(std::move(loggerMod));

    auto envCacheMod = std::make_unique<Host::QqntEnvCacheOptimizer>();
    mEnvCacheModule  = envCacheMod.get();
    mRegistry.registerModule(std::move(envCacheMod));

    auto shiplyPollMod = std::make_unique<Host::ShiplyPollOptimizer>();
    mShiplyPollModule  = shiplyPollMod.get();
    mRegistry.registerModule(std::move(shiplyPollMod));

    auto fgeMod = std::make_unique<Fge::FgeBitstreamOptimizer>();
    mFgeModule  = fgeMod.get();
    mRegistry.registerModule(std::move(fgeMod));

    auto oilpanMod = std::make_unique<Oilpan::OilpanPoolOptimizer>();
    mOilpanModule  = oilpanMod.get();
    mRegistry.registerModule(std::move(oilpanMod));

    if (!subscribeModuleEvents()) {
        return false;
    }

    Core::OptimizeConfig activeCfg;
    {
        std::lock_guard lock(mConfigMutex);
        activeCfg = mConfig;
    }
    (void) mRegistry.initializeAll(context(), activeCfg, mOwner);

    if (!registerBridgeEndpoints()) {
        logger().warn("Bridge RPC registration incomplete");
    }

    startIdleTrimScheduler();
    return true;
}

Core::OptimizeConfig CloverOptimizePlugin::applyUpdatedConfig(Core::OptimizeConfig next) {
    Core::sanitizeConfig(next);
    auto cfgWrap = config(Core::OptimizeConfig{});
    (void) cfgWrap.save(next);
    {
        std::lock_guard lock(mConfigMutex);
        mConfig = next;
    }
    if (mLoggerModule != nullptr) {
        mLoggerModule->setMinLevel(next.wrapperMinLogLevel);
    }
    return next;
}

bool CloverOptimizePlugin::subscribeModuleEvents() {
    auto dllSub = events().on<CloverNT::Event::Events::DllLoad>(
            [this](const CloverNT::Event::DllLoadInfo& info) { mRegistry.onModuleLoaded(context(), info); });
    if (!dllSub) {
        logger().error("DllLoad subscription failed: {}", dllSub.error().message);
        return false;
    }
    mSubscriptions.push_back(std::move(*dllSub));
    return true;
}

void CloverOptimizePlugin::startIdleTrimScheduler() {
    int intervalSec = 0;
    {
        std::lock_guard lock(mConfigMutex);
        intervalSec = mConfig.idleTrimIntervalSec;
    }
    if (intervalSec <= 0) {
        return;
    }
    if (mIdleTrimStarted.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    {
        std::lock_guard lock(mTrimMutex);
        mTrimStop = false;
    }

    mTrimThread = std::thread([this]() noexcept {
        std::uint64_t    tick = 0;
        std::unique_lock lock(mTrimMutex);
        while (!mTrimStop) {
            int curIntervalSec = 45;
            {
                std::lock_guard cfgLock(mConfigMutex);
                curIntervalSec = mConfig.idleTrimIntervalSec;
            }
            const auto period = std::chrono::seconds(curIntervalSec > 0 ? curIntervalSec : 60);
            if (mTrimCv.wait_for(lock, period, [this]() noexcept { return mTrimStop; })) {
                break;
            }
            if (curIntervalSec <= 0) {
                continue;
            }
            lock.unlock();
            try {
                const bool forceArenaPurge = ((++tick % 3u) == 0u);
                mRegistry.trimAll(forceArenaPurge);
                if (forceArenaPurge) {
                    (void) Core::Platform::compactProcessHeaps();
                }
            } catch (...) {}
            lock.lock();
        }
    });
}

void CloverOptimizePlugin::stopIdleTrimScheduler() noexcept {
    {
        std::lock_guard lock(mTrimMutex);
        mTrimStop = true;
    }
    mTrimCv.notify_all();
    if (mTrimThread.joinable()) {
        try {
            if (mTrimThread.get_id() == std::this_thread::get_id()) {
                mTrimThread.detach();
            } else {
                mTrimThread.join();
            }
        } catch (...) {}
    }
}

bool CloverOptimizePlugin::registerBridgeEndpoints() {
    const CloverNT::Bridge::HandleOptions opts{
            .visibility = CloverNT::Bridge::Visibility::Public,
            .exposure   = CloverNT::Bridge::Exposure::Renderer,
    };

    bool allOk = true;

    auto registerHandle = [&](const char* const name, auto&& handler) {
        auto h = bridge().handle(name, std::forward<decltype(handler)>(handler), opts);
        if (h) {
            mBridgeHandles.push_back(std::move(*h));
        } else {
            logger().error("Bridge register failed ({}): {}", name, h.error().message);
            allOk = false;
        }
    };

    registerHandle("status", [this]() -> std::vector<Core::OptimizationStatus> { return mRegistry.statuses(); });
    registerHandle("runtimeInfo", [this]() -> RuntimeInfo {
        const auto hostEnv = env();
        return RuntimeInfo{
                .mode          = hostEnv.mode,
                .platform      = std::string{Core::Platform::targetTriple()},
                .qqVersion     = hostEnv.qqVersion,
                .buildId       = hostEnv.buildId,
                .pluginVersion = "0.1.0",
        };
    });
    registerHandle("allocatorStats", []() -> Allocator::MimallocStats { return Allocator::MimallocBackend::stats(); });
    registerHandle("vipsStats", [this]() -> Vips::VipsCacheStats {
        return mVipsModule != nullptr ? mVipsModule->vipsStats() : Vips::VipsCacheStats{};
    });
    registerHandle("sqliteStats", [this]() -> Sqlite::SqliteOptimizerStats {
        return mSqliteModule != nullptr ? mSqliteModule->sqliteStats() : Sqlite::SqliteOptimizerStats{};
    });
    registerHandle("loggerStats", [this]() -> Logger::LoggerOptimizerStats {
        return mLoggerModule != nullptr ? mLoggerModule->loggerStats() : Logger::LoggerOptimizerStats{};
    });
    registerHandle("envCacheStats", [this]() -> Host::QqntEnvCacheStats {
        return mEnvCacheModule != nullptr ? mEnvCacheModule->envCacheStats() : Host::QqntEnvCacheStats{};
    });
    registerHandle("shiplyPollStats", [this]() -> Host::ShiplyPollStats {
        return mShiplyPollModule != nullptr ? mShiplyPollModule->shiplyPollStats() : Host::ShiplyPollStats{};
    });
    registerHandle("fgeStats", [this]() -> Fge::FgeBitstreamStats {
        return mFgeModule != nullptr ? mFgeModule->fgeStats() : Fge::FgeBitstreamStats{};
    });
    registerHandle("oilpanStats", [this]() -> Oilpan::OilpanPoolStats {
        return mOilpanModule != nullptr ? mOilpanModule->oilpanStats() : Oilpan::OilpanPoolStats{};
    });
    registerHandle("setWrapperLogLevel", [this](const std::int32_t level) -> bool {
        if (mLoggerModule == nullptr) {
            return false;
        }
        mLoggerModule->setMinLevel(level);
        return true;
    });
    registerHandle("trimMemory", [this](const bool force) -> bool {
        mRegistry.trimAll(force);
        if (force) {
            (void) Core::Platform::compactProcessHeaps();
        }
        return true;
    });
    registerHandle("hasVisibleWindow",
                   [](const std::uint32_t pid) -> bool { return Core::Platform::hasVisibleWindowForPid(pid); });
    registerHandle("config", [this]() -> Core::OptimizeConfig {
        std::lock_guard lock(mConfigMutex);
        return mConfig;
    });
    registerHandle("updateConfig",
                   [this](const Core::OptimizeConfig next) -> Core::OptimizeConfig { return applyUpdatedConfig(next); });
    registerHandle("resetConfig",
                   [this]() -> Core::OptimizeConfig { return applyUpdatedConfig(Core::OptimizeConfig{}); });

    return allOk;
}

}
