#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginBase.hpp>

#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Vips {
class VipsCacheOptimizer;
}

namespace CloverOptimize::Sqlite {
class SqliteOptimizer;
}

namespace CloverOptimize::Logger {
class LoggerOptimizer;
}

namespace CloverOptimize::Host {
class QqntEnvCacheOptimizer;
class ShiplyPollOptimizer;
}

namespace CloverOptimize::Fge {
class FgeBitstreamOptimizer;
}

namespace CloverOptimize::Oilpan {
class OilpanPoolOptimizer;
}

namespace CloverOptimize::Plugin {

struct RuntimeInfo {
    std::string mode;
    std::string platform;
    std::string qqVersion;
    std::string buildId;
    std::string pluginVersion;
};

class CloverOptimizePlugin final : public CloverNT::Plugin::PluginBase {
public:
    CloverOptimizePlugin() = default;
    ~CloverOptimizePlugin();

    bool load();

private:
    bool registerBridgeEndpoints();
    bool subscribeModuleEvents();
    void startIdleTrimScheduler();
    void stopIdleTrimScheduler() noexcept;
    Core::OptimizeConfig applyUpdatedConfig(Core::OptimizeConfig next);

    std::weak_ptr<CloverNT::Plugin::Plugin>          mOwner;
    std::mutex                                       mConfigMutex;
    Core::OptimizeConfig                             mConfig{};
    Core::ModuleRegistry                             mRegistry;
    Vips::VipsCacheOptimizer*                        mVipsModule{nullptr};
    Sqlite::SqliteOptimizer*                         mSqliteModule{nullptr};
    Logger::LoggerOptimizer*                         mLoggerModule{nullptr};
    Host::QqntEnvCacheOptimizer*                     mEnvCacheModule{nullptr};
    Host::ShiplyPollOptimizer*                       mShiplyPollModule{nullptr};
    Fge::FgeBitstreamOptimizer*                      mFgeModule{nullptr};
    Oilpan::OilpanPoolOptimizer*                     mOilpanModule{nullptr};
    std::mutex                                       mTrimMutex;
    std::condition_variable                          mTrimCv;
    bool                                             mTrimStop{false};
    std::atomic<bool>                                mIdleTrimStarted{false};
    std::thread                                      mTrimThread;
    std::vector<CloverNT::Event::ScopedSubscription> mSubscriptions;
    std::vector<CloverNT::Bridge::ScopedHandle>      mBridgeHandles;
};

}
