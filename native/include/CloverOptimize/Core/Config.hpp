#pragma once

#include <cstdint>
#include <string>

namespace CloverOptimize::Core {

struct OptimizeConfig {

    bool         enableWrapperAllocator{true};
    bool         replaceCppAllocator{true};
    bool         replaceCrtAllocator{true};
    std::int32_t mimallocPurgeDelayMs{250};
    bool         mimallocPurgeDecommits{true};
    bool         mimallocEagerCommit{false};
    bool         mimallocPageCommitOnDemand{true};
    bool         mimallocPageReclaimOnFree{true};
    std::int32_t mimallocPageFullRetain{0};
    std::int32_t mimallocArenaPurgeMult{1};
    std::int32_t mimallocGenericCollect{500};
    std::int32_t idleTrimIntervalSec{45};

    bool         enableVipsCacheLimit{true};
    std::int32_t vipsMaxMemMb{16};
    std::int32_t vipsMaxOps{100};
    std::int32_t vipsMaxFiles{32};
    std::int32_t vipsMaxConcurrency{2};
    std::int32_t glibMaxUnusedThreads{8};
    std::int32_t glibMaxIdleTimeMs{30000};

    bool         enableSqliteOptimizer{true};
    bool         sqliteFixMultiInstance{true};
    std::int32_t sqliteBusyTimeoutMs{15000};
    bool         sqliteDisableFullFsync{true};
    std::string  sqliteDurabilityMode{"wal_normal"};
    std::int32_t sqliteHotCacheKb{2048};
    std::int32_t sqliteAuxCacheKb{512};

    bool         enableLoggerThrottle{true};
    bool         enableJsSendLogThrottle{true};
    bool         enableNotifyMemberInfoLogSkip{true};
    std::int32_t wrapperMinLogLevel{3};

    bool         enableQqntEnvCache{true};
    bool         enableFgeBitstreamAccel{true};
    bool         enableShiplyPollThrottle{true};
    std::int32_t shiplyPollSliceMs{100};
    std::int32_t shiplyMaxQueueThreads{1};

    bool         enableOilpanPoolDecommit{true};
    bool         patchMainProcessOilpan{true};

    bool         verboseLogging{false};
};

void sanitizeConfig(OptimizeConfig& cfg) noexcept;

}
