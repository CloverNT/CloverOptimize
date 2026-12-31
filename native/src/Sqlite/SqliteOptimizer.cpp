#include "CloverOptimize/Sqlite/SqliteOptimizer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Sqlite/SqliteResolver.hpp"

namespace CloverOptimize::Sqlite {
namespace {

    constexpr int kSqliteOk       = 0;
    constexpr int kSqliteBusy     = 5;
    constexpr int kSqliteLocked   = 6;
    constexpr int kSqliteCantOpen = 14;
    constexpr int kSqliteProtocol = 15;

    constexpr int kSqliteOpenNoMutex   = 0x00008000;
    constexpr int kSqliteOpenFullMutex = 0x00010000;
    constexpr int kSqliteOpenReadOnly  = 0x00000001;

    constexpr int kHookPriority = -500;

    using OpenDbSig      = int(const char*, void**, int, const char*);
    using ExecCallback   = int (*)(void*, int, char**, char**);
    using ExecSig        = int(void*, const char*, ExecCallback, void*, char**);
    using PrepareV2Sig   = int(void*, const char*, int, void**, const char**);
    using BusyTimeoutSig = int(void*, int);
    using CloseImplSig   = int(void*, int);
    using CloseSig       = int(void*);
    using FreeSig        = void(void*);

    struct ConnState {
        std::string   path;
        std::string   canonicalKey;
        bool          isHotPrimary{false};
        bool          isReadOnly{false};
        bool          isWalVerified{false};
        bool          pendingPostWalTune{false};
        bool          postWalTuned{false};
        bool          cacheSizeApplied{false};
        std::uint64_t lastTrimEpoch{0};
    };

    struct EngineRuntime {
        std::atomic<OpenDbSig*>      origOpenDb{nullptr};
        std::atomic<ExecSig*>        origExec{nullptr};
        std::atomic<PrepareV2Sig*>   origPrepareV2{nullptr};
        std::atomic<BusyTimeoutSig*> origBusyTimeout{nullptr};
        std::atomic<CloseImplSig*>   origCloseImpl{nullptr};
        std::atomic<CloseSig*>       origClose{nullptr};
        std::atomic<CloseSig*>       origCloseV2{nullptr};
        std::atomic<FreeSig*>        origFree{nullptr};
    };

    struct GlobalSqliteState {
        Core::OptimizeConfig                 config{};
        EngineRuntime                        ntEngine{};
        EngineRuntime                        stdEngine{};
        std::shared_mutex                    connMutex;
        std::unordered_map<void*, ConnState> connections;
        std::unordered_set<std::string>      verifiedWalPaths;
        std::atomic<std::uint64_t>           trimEpoch{0};
        std::atomic<std::uint64_t>           pendingPostWalCount{0};

        std::atomic<std::uint64_t> connectionsOpened{0};
        std::atomic<std::uint64_t> multiInstanceRetries{0};
        std::atomic<std::uint64_t> fullFsyncRewrites{0};
        std::atomic<std::uint64_t> walNormalApplied{0};
        std::atomic<std::uint64_t> cacheSizeTuned{0};
        std::atomic<std::uint64_t> shrinkMemoryCalls{0};
    };

    GlobalSqliteState& state() noexcept {
        static GlobalSqliteState gState;
        return gState;
    }

    thread_local bool          gInInternalSqliteCall = false;
    thread_local void*         gTlsCleanDb           = nullptr;
    thread_local std::uint64_t gTlsCleanEpoch        = 0;

    [[nodiscard]] auto startsWithPragmaAscii(const std::string_view sv) noexcept -> bool {
        if (sv.size() < 7u) {
            return false;
        }
        auto eq = [](const char a, const char lowerB) noexcept -> bool {
            return (a | 0x20) == lowerB;
        };
        return eq(sv[0], 'p') && eq(sv[1], 'r') && eq(sv[2], 'a') && eq(sv[3], 'g') && eq(sv[4], 'm') &&
               eq(sv[5], 'a') && std::isspace(static_cast<unsigned char>(sv[6])) != 0;
    }

    struct ReentrancyGuard {
        bool prev;
        ReentrancyGuard() noexcept : prev(gInInternalSqliteCall) {
            gInInternalSqliteCall = true;
        }
        ~ReentrancyGuard() noexcept {
            gInInternalSqliteCall = prev;
        }
    };

    [[nodiscard]] auto toLowerCopy(const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const char ch: sv) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        return out;
    }

    [[nodiscard]] auto trimAscii(std::string_view sv) noexcept -> std::string_view {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    [[nodiscard]] auto isHotPrimaryDbPath(const std::string_view rawPath) -> bool {
        const auto lower = toLowerCopy(rawPath);
        return lower.contains("nt_msg.db") || lower.contains("group_info.db") || lower.contains("profile_info.db") ||
               lower.contains("guild_msg.db");
    }

    [[nodiscard]] auto isProtectedCipherPragma(const std::string_view lowerSql) noexcept -> bool {
        return lowerSql.contains("cipher") || lowerSql.contains("kdf_iter") || lowerSql.contains("rekey") ||
               lowerSql.contains("pragma key") || lowerSql.contains("page_size");
    }

    [[nodiscard]] auto isRetryableSqliteCode(const int rc) noexcept -> bool {
        const int base = rc & 0xFF;
        return base == kSqliteBusy || base == kSqliteLocked || base == kSqliteProtocol;
    }

    [[nodiscard]] auto isRetryableOpenCode(const int rc, const char* const filename) noexcept -> bool {
        if (isRetryableSqliteCode(rc)) {
            return true;
        }
        if ((rc & 0xFF) == kSqliteCantOpen && filename != nullptr && filename[0] != '\0' &&
            std::string_view{filename} != ":memory:") {

            std::error_code ec;
            const auto      u8Path = std::filesystem::path(reinterpret_cast<const char8_t*>(filename));
            return std::filesystem::exists(u8Path, ec);
        }
        return false;
    }

    void sleepWithJitter(const int baseMs, const std::size_t attempt) noexcept {
        const auto tidHash = std::hash<std::thread::id>{}(std::this_thread::get_id());
        const int  jitter  = static_cast<int>((tidHash ^ (attempt * 31u)) % 11u);
        std::this_thread::sleep_for(std::chrono::milliseconds(baseMs + jitter));
    }

    struct JournalModeQuery {
        bool isWal{false};
    };

    int journalModeCallback(void* const ctx, const int argc, char** const argv, char**  ) noexcept {
        auto* const out = static_cast<JournalModeQuery*>(ctx);
        if (out != nullptr && argc > 0 && argv != nullptr && argv[0] != nullptr) {
            const std::string mode = toLowerCopy(argv[0]);
            if (mode == "wal") {
                out->isWal = true;
            }
        }
        return 0;
    }

    [[nodiscard]] auto queryIsWalMode(EngineRuntime& eng, void* const db) noexcept -> bool {
        auto* const execFn = eng.origExec.load(std::memory_order_acquire);
        if (execFn == nullptr || db == nullptr) {
            return false;
        }
        ReentrancyGuard  guard;
        JournalModeQuery q{};
        char*            err = nullptr;
        const int        rc  = execFn(db, "PRAGMA journal_mode;", &journalModeCallback, &q, &err);
        if (err != nullptr) {
            if (auto* const freeFn = eng.origFree.load(std::memory_order_acquire)) {
                freeFn(err);
            }
        }
        return rc == kSqliteOk && q.isWal;
    }

    void execInternalPragma(EngineRuntime& eng, void* const db, const char* const pragmaSql) noexcept {
        auto* const execFn = eng.origExec.load(std::memory_order_acquire);
        if (execFn == nullptr || db == nullptr || pragmaSql == nullptr) {
            return;
        }
        ReentrancyGuard guard;
        char*           err = nullptr;
        (void) execFn(db, pragmaSql, nullptr, nullptr, &err);
        if (err != nullptr) {
            if (auto* const freeFn = eng.origFree.load(std::memory_order_acquire)) {
                freeFn(err);
            }
        }
    }

    void installInitialBusyTimeout(EngineRuntime& eng, void* const db, const int timeoutMs) noexcept {
        if (db == nullptr || timeoutMs <= 0) {
            return;
        }
        ReentrancyGuard guard;
        if (auto* const btFn = eng.origBusyTimeout.load(std::memory_order_acquire)) {
            (void) btFn(db, timeoutMs);
            return;
        }
        const std::string pragma = std::format("PRAGMA busy_timeout = {};", timeoutMs);
        execInternalPragma(eng, db, pragma.c_str());
    }

    void applyPostWalTuningOnOwnerThread(EngineRuntime& eng, void* const db, const bool allowGeneralCacheTune) noexcept {
        auto&               st       = state();
        const std::uint64_t curEpoch = st.trimEpoch.load(std::memory_order_relaxed);

        if (st.pendingPostWalCount.load(std::memory_order_acquire) == 0u && gTlsCleanDb == db &&
            gTlsCleanEpoch == curEpoch) [[likely]] {
            return;
        }

        bool needsWrite = false;
        bool allTuned   = false;
        {
            std::shared_lock rlock(st.connMutex);
            const auto       it = st.connections.find(db);
            if (it == st.connections.end()) {
                return;
            }
            const bool needCache = allowGeneralCacheTune && !it->second.cacheSizeApplied;
            needsWrite           = (it->second.pendingPostWalTune && !it->second.postWalTuned) || needCache ||
                                   (curEpoch > it->second.lastTrimEpoch);
            allTuned             = it->second.cacheSizeApplied && (!it->second.pendingPostWalTune || it->second.postWalTuned);
        }

        if (!needsWrite) {
            if (allTuned) {
                gTlsCleanDb    = db;
                gTlsCleanEpoch = curEpoch;
            }
            return;
        }

        bool        isHot              = false;
        bool        isReadOnly         = false;
        bool        isWalPathKnown     = false;
        bool        needTune           = false;
        bool        needCacheOnly      = false;
        bool        cacheAlreadyTuned  = false;
        bool        needShrink         = false;
        std::string canonicalKey;
        {
            std::unique_lock lock(st.connMutex);
            auto             it = st.connections.find(db);
            if (it == st.connections.end()) {
                return;
            }
            isHot             = it->second.isHotPrimary;
            isReadOnly        = it->second.isReadOnly;
            cacheAlreadyTuned = it->second.cacheSizeApplied;
            canonicalKey      = it->second.canonicalKey;
            if (it->second.pendingPostWalTune && !it->second.postWalTuned) {
                it->second.pendingPostWalTune = false;
                st.pendingPostWalCount.fetch_sub(1u, std::memory_order_acq_rel);
                needTune       = true;
                isWalPathKnown = !canonicalKey.empty() && st.verifiedWalPaths.contains(canonicalKey);
            }
            if (allowGeneralCacheTune && !it->second.cacheSizeApplied) {
                it->second.cacheSizeApplied = true;
                needCacheOnly               = true;
            }
            if (curEpoch > it->second.lastTrimEpoch) {
                it->second.lastTrimEpoch = curEpoch;
                needShrink               = true;
            }
        }

        if (allowGeneralCacheTune || needTune) {
            gTlsCleanDb    = db;
            gTlsCleanEpoch = curEpoch;
        }

        std::string batchedSql;
        batchedSql.reserve(96u);
        bool cacheAdded = false;

        if (needTune && !isReadOnly) {

            const bool isWal = isWalPathKnown || queryIsWalMode(eng, db);
            if (isWal) {
                {
                    std::unique_lock lock(st.connMutex);
                    if (!canonicalKey.empty()) {
                        st.verifiedWalPaths.insert(canonicalKey);
                    }
                    if (const auto it = st.connections.find(db); it != st.connections.end()) {
                        it->second.isWalVerified    = true;
                        it->second.postWalTuned     = true;
                        it->second.cacheSizeApplied = true;
                    }
                }

                const bool allowNormal =
                        (st.config.sqliteDurabilityMode == "wal_normal") ||
                        (st.config.sqliteDurabilityMode == "strict_full" && !isHot);
                if (allowNormal) {
                    batchedSql += "PRAGMA synchronous=NORMAL;";
                    st.walNormalApplied.fetch_add(1, std::memory_order_relaxed);
                }

                const int cacheKb = isHot ? st.config.sqliteHotCacheKb : st.config.sqliteAuxCacheKb;
                if (!cacheAlreadyTuned && cacheKb > 0) {
                    batchedSql += std::format("PRAGMA cache_size=-{};", cacheKb);
                    st.cacheSizeTuned.fetch_add(1, std::memory_order_relaxed);
                    cacheAdded = true;
                }
            }
        }

        if (needCacheOnly && !cacheAdded) {
            const int cacheKb = isHot ? st.config.sqliteHotCacheKb : st.config.sqliteAuxCacheKb;
            if (cacheKb > 0) {
                batchedSql += std::format("PRAGMA cache_size=-{};", cacheKb);
                st.cacheSizeTuned.fetch_add(1, std::memory_order_relaxed);
            }
        }

        if (needShrink) {

            batchedSql += "PRAGMA shrink_memory;";
            st.shrinkMemoryCalls.fetch_add(1, std::memory_order_relaxed);
        }

        if (!batchedSql.empty()) {
            execInternalPragma(eng, db, batchedSql.c_str());
        }
    }

    [[nodiscard]] auto maybeRewritePragma(EngineRuntime&         eng,
                                          void* const            db,
                                          const std::string_view rawSql,
                                          bool&                  outIsWalSwitch,
                                          bool&                  outIsPragma) -> std::optional<std::string> {
        outIsWalSwitch = false;
        outIsPragma    = false;

        const auto trimmed = trimAscii(rawSql);

        if (!startsWithPragmaAscii(trimmed)) [[likely]] {
            return std::nullopt;
        }
        const std::string lower = toLowerCopy(trimmed);
        outIsPragma             = true;

        if (isProtectedCipherPragma(lower)) {
            return std::nullopt;
        }

        auto& st = state();

        if (lower.contains("journal_mode") && lower.contains("wal")) {
            outIsWalSwitch = true;
            return std::nullopt;
        }

        if (const auto semi = trimmed.find(';'); semi != std::string_view::npos) {
            if (!trimAscii(trimmed.substr(semi + 1u)).empty()) {
                return std::nullopt;
            }
        }

        if (st.config.sqliteDisableFullFsync) {
            if (lower.contains("checkpoint_fullfsync") && (lower.contains("=on") || lower.contains("= on") ||
                                                           lower.contains("=1") || lower.contains("= 1"))) {
                st.fullFsyncRewrites.fetch_add(1, std::memory_order_relaxed);
                return std::string{"PRAGMA checkpoint_fullfsync=OFF;"};
            }
            if (lower.contains("fullfsync") && !lower.contains("checkpoint_fullfsync") &&
                (lower.contains("=1") || lower.contains("= 1") || lower.contains("=on") || lower.contains("= on"))) {
                st.fullFsyncRewrites.fetch_add(1, std::memory_order_relaxed);
                return std::string{"PRAGMA fullfsync=0;"};
            }
        }

        if (st.config.sqliteDurabilityMode != "off" && lower.contains("synchronous") &&
            (lower.contains("full") || lower.contains("=2") || lower.contains("= 2"))) {
            bool isHot      = false;
            bool isWalKnown = false;
            {
                std::shared_lock lock(st.connMutex);
                if (const auto it = st.connections.find(db); it != st.connections.end()) {
                    isHot      = it->second.isHotPrimary;
                    isWalKnown = it->second.isWalVerified;
                }
            }

            const bool allowNormal =
                    (st.config.sqliteDurabilityMode == "wal_normal") ||
                    (st.config.sqliteDurabilityMode == "strict_full" && !isHot);
            if (allowNormal) {
                if (!isWalKnown) {
                    isWalKnown = queryIsWalMode(eng, db);
                    if (isWalKnown) {
                        std::unique_lock lock(st.connMutex);
                        if (const auto it = st.connections.find(db); it != st.connections.end()) {
                            it->second.isWalVerified = true;
                        }
                    }
                }
                if (isWalKnown) {
                    st.walNormalApplied.fetch_add(1, std::memory_order_relaxed);
                    return std::string{"PRAGMA synchronous=NORMAL;"};
                }
            }
        }

        return std::nullopt;
    }

    auto handleOpenDatabase(OpenDbSig* const  original,
                            EngineRuntime&    eng,
                            const char* const filename,
                            void** const      ppDb,
                            int               flags,
                            const char* const zVfs) -> int {
        if (original == nullptr) {
            return kSqliteCantOpen;
        }
        auto& st = state();
        if (gInInternalSqliteCall) {
            return original(filename, ppDb, flags, zVfs);
        }

        if (st.config.sqliteFixMultiInstance) {
            flags = (flags & ~kSqliteOpenNoMutex) | kSqliteOpenFullMutex;
        }

        static constexpr std::array<int, 5> kBackoffMs{15, 30, 60, 120, 240};
        int                                 rc = kSqliteOk;

        for (std::size_t attempt = 0;; ++attempt) {
            rc = original(filename, ppDb, flags, zVfs);
            if (rc == kSqliteOk || !st.config.sqliteFixMultiInstance || attempt >= kBackoffMs.size() ||
                !isRetryableOpenCode(rc, filename)) {
                break;
            }
            if (ppDb != nullptr && *ppDb != nullptr) {
                ReentrancyGuard guard;
                if (auto* const closeImpl = eng.origCloseImpl.load(std::memory_order_acquire)) {
                    (void) closeImpl(*ppDb, 1);
                } else if (auto* const closeV2 = eng.origCloseV2.load(std::memory_order_acquire)) {
                    (void) closeV2(*ppDb);
                } else if (auto* const closeFn = eng.origClose.load(std::memory_order_acquire)) {
                    (void) closeFn(*ppDb);
                }
                *ppDb = nullptr;
            }
            st.multiInstanceRetries.fetch_add(1, std::memory_order_relaxed);
            sleepWithJitter(kBackoffMs[attempt], attempt);
        }

        if (rc == kSqliteOk && ppDb != nullptr && *ppDb != nullptr) {
            void* const db = *ppDb;
            st.connectionsOpened.fetch_add(1, std::memory_order_relaxed);

            if (st.config.sqliteFixMultiInstance) {
                installInitialBusyTimeout(eng, db, st.config.sqliteBusyTimeoutMs);
            }

            ConnState cs{};
            cs.path = filename != nullptr ? std::string{filename} : std::string{};
            if (!cs.path.empty() && cs.path != ":memory:") {
                cs.canonicalKey = toLowerCopy(cs.path);
            }
            cs.isHotPrimary  = isHotPrimaryDbPath(cs.path);
            cs.isReadOnly    = (flags & kSqliteOpenReadOnly) != 0;
            cs.lastTrimEpoch = st.trimEpoch.load(std::memory_order_relaxed);
            {
                std::unique_lock lock(st.connMutex);
                if (const auto old = st.connections.find(db); old != st.connections.end()) {
                    if (old->second.pendingPostWalTune && !old->second.postWalTuned) {
                        st.pendingPostWalCount.fetch_sub(1u, std::memory_order_acq_rel);
                    }
                }
                st.connections.insert_or_assign(db, std::move(cs));
            }
            if (gTlsCleanDb == db) {
                gTlsCleanDb = nullptr;
            }
        }

        return rc;
    }

    auto handleExec(ExecSig* const     original,
                    EngineRuntime&     eng,
                    void* const        db,
                    const char* const  sql,
                    const ExecCallback cb,
                    void* const        arg,
                    char** const       errMsg) -> int {
        if (original == nullptr) {
            return kSqliteOk;
        }
        if (gInInternalSqliteCall || db == nullptr || sql == nullptr) {
            return original(db, sql, cb, arg, errMsg);
        }

        auto&      st          = state();
        const bool isPragmaSql = startsWithPragmaAscii(trimAscii(sql));
        applyPostWalTuningOnOwnerThread(eng, db, !isPragmaSql);

        bool        isWalSwitch = false;
        bool        isPragma    = false;
        const auto  rewritten   = maybeRewritePragma(eng, db, sql, isWalSwitch, isPragma);
        const char* effective   = rewritten ? rewritten->c_str() : sql;

        static constexpr std::array<int, 6> kBackoffMs{20, 40, 80, 150, 250, 400};
        int                                 rc = kSqliteOk;
        for (std::size_t attempt = 0;; ++attempt) {
            rc = original(db, effective, cb, arg, errMsg);
            if (rc == kSqliteOk || !isPragma || !st.config.sqliteFixMultiInstance || attempt >= kBackoffMs.size() ||
                !isRetryableSqliteCode(rc)) {
                break;
            }
            if (errMsg != nullptr && *errMsg != nullptr) {
                if (auto* const freeFn = eng.origFree.load(std::memory_order_acquire)) {
                    ReentrancyGuard guard;
                    freeFn(*errMsg);
                }
                *errMsg = nullptr;
            }
            st.multiInstanceRetries.fetch_add(1, std::memory_order_relaxed);
            sleepWithJitter(kBackoffMs[attempt], attempt);
        }

        if (rc == kSqliteOk && isWalSwitch) {
            {
                std::unique_lock lock(st.connMutex);
                if (const auto it = st.connections.find(db); it != st.connections.end()) {
                    if (!it->second.pendingPostWalTune && !it->second.postWalTuned) {
                        it->second.pendingPostWalTune = true;
                        st.pendingPostWalCount.fetch_add(1u, std::memory_order_acq_rel);
                    }
                }
            }
            applyPostWalTuningOnOwnerThread(eng, db, false);
        }

        return rc;
    }

    auto handlePrepareV2(PrepareV2Sig* const original,
                         EngineRuntime&      eng,
                         void* const         db,
                         const char* const   sql,
                         const int           nByte,
                         void** const        ppStmt,
                         const char** const  pzTail) -> int {
        if (original == nullptr) {
            return kSqliteOk;
        }
        if (gInInternalSqliteCall || db == nullptr || sql == nullptr) {
            return original(db, sql, nByte, ppStmt, pzTail);
        }

        auto&                  st = state();
        const std::string_view sqlView =
                nByte >= 0 ? std::string_view{sql, static_cast<std::size_t>(nByte)} : std::string_view{sql};
        const bool isPragmaSql = startsWithPragmaAscii(trimAscii(sqlView));
        applyPostWalTuningOnOwnerThread(eng, db, !isPragmaSql);

        bool       isWalSwitch = false;
        bool       isPragma    = false;
        const auto rewritten   = maybeRewritePragma(eng, db, sqlView, isWalSwitch, isPragma);

        const char*        effSql   = rewritten ? rewritten->c_str() : sql;
        const int          effLen   = rewritten ? static_cast<int>(rewritten->size()) : nByte;
        const char*        localTail = nullptr;
        const char** const passTail  = rewritten ? &localTail : pzTail;

        static constexpr std::array<int, 6> kBackoffMs{20, 40, 80, 150, 250, 400};
        int                                 rc = kSqliteOk;
        for (std::size_t attempt = 0;; ++attempt) {
            rc = original(db, effSql, effLen, ppStmt, passTail);
            if (rc == kSqliteOk || !isPragma || !st.config.sqliteFixMultiInstance || attempt >= kBackoffMs.size() ||
                !isRetryableSqliteCode(rc)) {
                break;
            }
            st.multiInstanceRetries.fetch_add(1, std::memory_order_relaxed);
            sleepWithJitter(kBackoffMs[attempt], attempt);
        }

        if (rewritten && pzTail != nullptr) {
            *pzTail = (rc == kSqliteOk) ? (sql + sqlView.size()) : sql;
        }

        if (rc == kSqliteOk && isWalSwitch) {

            std::unique_lock lock(st.connMutex);
            if (const auto it = st.connections.find(db); it != st.connections.end()) {
                if (!it->second.pendingPostWalTune && !it->second.postWalTuned) {
                    it->second.pendingPostWalTune = true;
                    st.pendingPostWalCount.fetch_add(1u, std::memory_order_acq_rel);
                }
            }
        }

        return rc;
    }

    void forgetConnection(void* const db) noexcept {
        if (db == nullptr) {
            return;
        }
        if (gTlsCleanDb == db) {
            gTlsCleanDb = nullptr;
        }
        auto&            st = state();
        std::unique_lock lock(st.connMutex);
        if (const auto it = st.connections.find(db); it != st.connections.end()) {
            if (it->second.pendingPostWalTune && !it->second.postWalTuned) {
                st.pendingPostWalCount.fetch_sub(1u, std::memory_order_acq_rel);
            }
            st.connections.erase(it);
        }
    }

    template <int EngineId>
    struct DirectEngineDetours {
        static auto runtime() noexcept -> EngineRuntime& {
            return EngineId == 0 ? state().ntEngine : state().stdEngine;
        }

        static auto onOpenDatabase(const char* const filename, void** const ppDb, const int flags, const char* const zVfs)
                -> int {
            auto& rt = runtime();
            return handleOpenDatabase(rt.origOpenDb.load(std::memory_order_acquire), rt, filename, ppDb, flags, zVfs);
        }

        static auto onExec(void* const db, const char* const sql, const ExecCallback cb, void* const arg, char** const errMsg)
                -> int {
            auto& rt = runtime();
            return handleExec(rt.origExec.load(std::memory_order_acquire), rt, db, sql, cb, arg, errMsg);
        }

        static auto onPrepareV2(void* const        db,
                                const char* const  sql,
                                const int          nByte,
                                void** const       ppStmt,
                                const char** const pzTail) -> int {
            auto& rt = runtime();
            return handlePrepareV2(rt.origPrepareV2.load(std::memory_order_acquire), rt, db, sql, nByte, ppStmt, pzTail);
        }

        static auto onBusyTimeout(void* const db, int ms) noexcept -> int {
            auto& st = state();
            if (!gInInternalSqliteCall && st.config.sqliteFixMultiInstance && ms >= 0 &&
                ms < st.config.sqliteBusyTimeoutMs) {
                ms = st.config.sqliteBusyTimeoutMs;
            }
            if (auto* const orig = runtime().origBusyTimeout.load(std::memory_order_acquire); orig != nullptr) {
                return orig(db, ms);
            }
            return kSqliteOk;
        }

        static auto onCloseImpl(void* const db, const int forceZombie) noexcept -> int {
            if (!gInInternalSqliteCall) {
                forgetConnection(db);
            }
            if (auto* const orig = runtime().origCloseImpl.load(std::memory_order_acquire); orig != nullptr) {
                return orig(db, forceZombie);
            }
            return kSqliteOk;
        }

        static auto onClose(void* const db) noexcept -> int {
            if (!gInInternalSqliteCall) {
                forgetConnection(db);
            }
            if (auto* const orig = runtime().origClose.load(std::memory_order_acquire); orig != nullptr) {
                return orig(db);
            }
            return kSqliteOk;
        }

        static auto onCloseV2(void* const db) noexcept -> int {
            if (!gInInternalSqliteCall) {
                forgetConnection(db);
            }
            if (auto* const orig = runtime().origCloseV2.load(std::memory_order_acquire); orig != nullptr) {
                return orig(db);
            }
            return kSqliteOk;
        }
    };

}

auto SqliteOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                 const Core::OptimizeConfig&                    cfg,
                                 const std::weak_ptr<CloverNT::Plugin::Plugin>& owner) -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig          = cfg;
        mOwner           = owner;
        state().config   = cfg;
    }

    if (!cfg.enableSqliteOptimizer) {
        std::lock_guard lock(mMutex);
        mDetail = "disabled by config";
        return {};
    }

    if (const auto mod = CloverNT::Memory::FindModule("wrapper.node")) {
        (void) attachToWrapper(ctx, mod->base(), mod->size(), "wrapper.node");
    } else if (const auto armMod = CloverNT::Memory::FindModule("wrapper-arm64.node")) {
        (void) attachToWrapper(ctx, armMod->base(), armMod->size(), "wrapper-arm64.node");
    } else {
        std::lock_guard lock(mMutex);
        mDetail = "waiting for wrapper.node load";
    }

    return {};
}

void SqliteOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                     const CloverNT::Event::DllLoadInfo&    info) {
    if (mAttached.load(std::memory_order_acquire)) {
        return;
    }
    const std::string_view probeName = info.baseName.empty() ? info.fullPath : info.baseName;
    if (!Core::Platform::isWrapperModuleName(probeName)) {
        return;
    }
    (void) attachToWrapper(ctx,
                           static_cast<std::uintptr_t>(info.baseAddress),
                           static_cast<std::size_t>(info.imageSize),
                           info.baseName.empty() ? probeName : std::string_view{info.baseName});
}

auto SqliteOptimizer::attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                                      const std::uintptr_t                   moduleBase,
                                      const std::size_t                      moduleSize,
                                      const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableSqliteOptimizer) {
        return false;
    }

    const auto resolved = SqliteResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mDetail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().warn("[SqliteOptimizer] {}", mDetail);
        return false;
    }

    const auto& targets = *resolved;
    if (!targets.hasAnyTargets()) {
        mDetail = std::format("no SQLite anchors matched in '{}' (safe no-op)", moduleName);
        return false;
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    std::size_t installed = 0;

    auto hookEngine = [&]<int EngineId>(const char* const label, const SqliteEngineTargets& t) {
        using Detours = DirectEngineDetours<EngineId>;
        auto& rt      = Detours::runtime();

        if (t.freeFn != 0) {
            rt.origFree.store(reinterpret_cast<FreeSig*>(t.freeFn), std::memory_order_release);
        }

        if (t.closeImpl != 0) {
            if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<CloseImplSig>(
                        t.closeImpl, &Detours::onCloseImpl, rt.origCloseImpl, hookOpts)) {
                mResources.push_back(hold(std::move(*h)));
                ++installed;
            }
        } else {
            if (t.close != 0) {
                if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<CloseSig>(
                            t.close, &Detours::onClose, rt.origClose, hookOpts)) {
                    mResources.push_back(hold(std::move(*h)));
                    ++installed;
                }
            }

            if (t.closeV2 != 0) {
                if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<CloseSig>(
                            t.closeV2, &Detours::onCloseV2, rt.origCloseV2, hookOpts)) {
                    mResources.push_back(hold(std::move(*h)));
                    ++installed;
                }
            }
        }

        if (t.busyTimeout != 0) {
            if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<BusyTimeoutSig>(
                        t.busyTimeout, &Detours::onBusyTimeout, rt.origBusyTimeout, hookOpts)) {
                mResources.push_back(hold(std::move(*h)));
                ++installed;
            }
        }

        if (t.exec != 0) {
            if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<ExecSig>(
                        t.exec, &Detours::onExec, rt.origExec, hookOpts)) {
                mResources.push_back(hold(std::move(*h)));
                ++installed;
            }
        }

        if (t.prepareV2 != 0) {
            if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<PrepareV2Sig>(
                        t.prepareV2, &Detours::onPrepareV2, rt.origPrepareV2, hookOpts)) {
                mResources.push_back(hold(std::move(*h)));
                ++installed;
            }
        }

        if (t.openDatabase != 0) {
            if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<OpenDbSig>(
                        t.openDatabase, &Detours::onOpenDatabase, rt.origOpenDb, hookOpts)) {
                mResources.push_back(hold(std::move(*h)));
                ++installed;
            }
        }

        };

    hookEngine.template operator()<0>("nt_sqlite3", targets.ntSqlite);
    hookEngine.template operator()<1>("std_sqlite3", targets.stdSqlite);

    if (installed == 0) {
        mDetail = "all SQLite inline hooks failed";
        ctx.logger().error("[SqliteOptimizer] {}", mDetail);
        return false;
    }

    mHooksInstalled = installed;
    mDetail         = std::format("active on '{}' ({} direct hooks, mode={}, busyTimeout={}ms, multiInstanceFix={})",
                                  moduleName,
                                  installed,
                                  mConfig.sqliteDurabilityMode,
                                  mConfig.sqliteBusyTimeoutMs,
                                  mConfig.sqliteFixMultiInstance);
    mAttached.store(true, std::memory_order_release);
    return true;
}

auto SqliteOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    auto&           st      = state();
    std::string     summary = mDetail;
    if (mAttached.load(std::memory_order_acquire)) {
        std::size_t activeConns = 0;
        {
            std::shared_lock rlock(st.connMutex);
            activeConns = st.connections.size();
        }
        summary = std::format("{} | opens={}, active={}, retries={}, walNormal={}, fullfsyncFixed={}, cacheTuned={}, shrinks={}",
                              mDetail,
                              st.connectionsOpened.load(std::memory_order_relaxed),
                              activeConns,
                              st.multiInstanceRetries.load(std::memory_order_relaxed),
                              st.walNormalApplied.load(std::memory_order_relaxed),
                              st.fullFsyncRewrites.load(std::memory_order_relaxed),
                              st.cacheSizeTuned.load(std::memory_order_relaxed),
                              st.shrinkMemoryCalls.load(std::memory_order_relaxed));
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableSqliteOptimizer,
            .active      = mAttached.load(std::memory_order_acquire),
            .summary     = std::move(summary),
    };
}

void SqliteOptimizer::trimMemory(const bool force) {
    if (!force || !mAttached.load(std::memory_order_acquire)) {
        return;
    }

    state().trimEpoch.fetch_add(1, std::memory_order_relaxed);
}

auto SqliteOptimizer::sqliteStats() const -> SqliteOptimizerStats {
    std::lock_guard      lock(mMutex);
    auto&                st = state();
    SqliteOptimizerStats out{};
    out.attached             = mAttached.load(std::memory_order_acquire);
    out.hooksInstalled       = mHooksInstalled;
    out.connectionsOpened    = st.connectionsOpened.load(std::memory_order_relaxed);
    {
        std::shared_lock rlock(st.connMutex);
        out.activeConnections = st.connections.size();
    }
    out.multiInstanceRetries = st.multiInstanceRetries.load(std::memory_order_relaxed);
    out.fullFsyncRewrites    = st.fullFsyncRewrites.load(std::memory_order_relaxed);
    out.walNormalApplied     = st.walNormalApplied.load(std::memory_order_relaxed);
    out.cacheSizeTuned       = st.cacheSizeTuned.load(std::memory_order_relaxed);
    out.shrinkMemoryCalls    = st.shrinkMemoryCalls.load(std::memory_order_relaxed);
    out.detail               = mDetail;
    return out;
}

}
