#include "CloverOptimize/Core/Config.hpp"

#include <algorithm>

namespace CloverOptimize::Core {

void sanitizeConfig(OptimizeConfig& cfg) noexcept {
    cfg.mimallocPurgeDelayMs   = std::clamp(cfg.mimallocPurgeDelayMs, -1, 60000);
    cfg.mimallocPageFullRetain = std::clamp(cfg.mimallocPageFullRetain, 0, 16);
    cfg.mimallocArenaPurgeMult = std::clamp(cfg.mimallocArenaPurgeMult, 1, 16);
    cfg.mimallocGenericCollect = std::clamp(cfg.mimallocGenericCollect, 100, 100000);
    cfg.idleTrimIntervalSec    = std::clamp(cfg.idleTrimIntervalSec, 0, 3600);

    cfg.vipsMaxMemMb         = std::clamp(cfg.vipsMaxMemMb, 4, 256);
    cfg.vipsMaxOps           = std::clamp(cfg.vipsMaxOps, 10, 1000);
    cfg.vipsMaxFiles         = std::clamp(cfg.vipsMaxFiles, 8, 256);
    cfg.vipsMaxConcurrency   = std::clamp(cfg.vipsMaxConcurrency, 0, 16);
    cfg.glibMaxUnusedThreads = std::clamp(cfg.glibMaxUnusedThreads, -1, 32);
    cfg.glibMaxIdleTimeMs    = std::clamp(cfg.glibMaxIdleTimeMs, 0, 300000);

    cfg.sqliteBusyTimeoutMs = std::clamp(cfg.sqliteBusyTimeoutMs, 1000, 60000);
    cfg.sqliteHotCacheKb    = std::clamp(cfg.sqliteHotCacheKb, 0, 65536);
    cfg.sqliteAuxCacheKb    = std::clamp(cfg.sqliteAuxCacheKb, 0, 16384);
    if (cfg.sqliteDurabilityMode != "wal_normal" && cfg.sqliteDurabilityMode != "strict_full" &&
        cfg.sqliteDurabilityMode != "off") {
        cfg.sqliteDurabilityMode = "wal_normal";
    }

    cfg.wrapperMinLogLevel    = std::clamp(cfg.wrapperMinLogLevel, 0, 6);
    cfg.shiplyPollSliceMs     = std::clamp(cfg.shiplyPollSliceMs, 10, 100);
    cfg.shiplyMaxQueueThreads = std::clamp(cfg.shiplyMaxQueueThreads, 0, 16);
}

}
