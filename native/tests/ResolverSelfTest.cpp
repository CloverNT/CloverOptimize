#include "CloverOptimize/Allocator/MimallocBackend.hpp"
#include "CloverOptimize/Allocator/PosixBindingScanner.hpp"
#include "CloverOptimize/Allocator/WrapperResolver.hpp"
#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Fge/FgeBitstreamMath.hpp"
#include "CloverOptimize/Fge/FgeBitstreamResolver.hpp"
#include "CloverOptimize/Host/QqntEnvResolver.hpp"
#include "CloverOptimize/Host/ShiplyPollResolver.hpp"
#include "CloverOptimize/Logger/LoggerResolver.hpp"
#include "CloverOptimize/Oilpan/OilpanResolver.hpp"
#include "CloverOptimize/Sqlite/SqliteResolver.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <mimalloc.h>

#if defined(_WIN32)
    #include <Windows.h>
#endif

namespace {

struct MappedPe {
    std::vector<std::uint8_t> image;
    std::uintptr_t            preferredBase{0};
};

auto loadPeMapped(const std::filesystem::path& filePath) -> std::expected<MappedPe, std::string> {
    std::ifstream ifs(filePath, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return std::unexpected("failed to open file: " + filePath.string());
    }
    const auto fileSize = static_cast<std::size_t>(ifs.tellg());
    ifs.seekg(0);
    std::vector<std::uint8_t> raw(fileSize);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(fileSize))) {
        return std::unexpected("failed to read file");
    }

    if (raw.size() < 0x100 || raw[0] != 'M' || raw[1] != 'Z') {
        return std::unexpected("not a PE file");
    }
    std::int32_t eLfanew = 0;
    std::memcpy(&eLfanew, raw.data() + 0x3C, sizeof(eLfanew));
    const auto ntOff = static_cast<std::size_t>(eLfanew);
    if (ntOff + 0x108 > raw.size()) {
        return std::unexpected("truncated NT headers");
    }

    std::uint16_t numSections = 0;
    std::uint16_t optSize     = 0;
    std::memcpy(&numSections, raw.data() + ntOff + 6, sizeof(numSections));
    std::memcpy(&optSize, raw.data() + ntOff + 20, sizeof(optSize));

    const std::size_t optOff = ntOff + 24;
    std::uint64_t     imgBase = 0;
    std::uint32_t     imgSize = 0;
    std::uint32_t     hdrSize = 0;
    std::memcpy(&imgBase, raw.data() + optOff + 24, sizeof(imgBase));
    std::memcpy(&imgSize, raw.data() + optOff + 56, sizeof(imgSize));
    std::memcpy(&hdrSize, raw.data() + optOff + 60, sizeof(hdrSize));

    MappedPe out{};
    out.preferredBase = static_cast<std::uintptr_t>(imgBase);
    out.image.assign(imgSize, 0u);
    std::memcpy(out.image.data(), raw.data(), std::min<std::size_t>(hdrSize, raw.size()));

    const std::size_t secOff = optOff + optSize;
    for (std::uint16_t i = 0; i < numSections; ++i) {
        const std::size_t s = secOff + static_cast<std::size_t>(i) * 40u;
        if (s + 40u > raw.size()) {
            break;
        }
        std::uint32_t vaddr = 0;
        std::uint32_t rsize = 0;
        std::uint32_t rptr  = 0;
        std::memcpy(&vaddr, raw.data() + s + 12, sizeof(vaddr));
        std::memcpy(&rsize, raw.data() + s + 16, sizeof(rsize));
        std::memcpy(&rptr, raw.data() + s + 20, sizeof(rptr));
        if (rsize == 0 || rptr >= raw.size() || vaddr >= out.image.size()) {
            continue;
        }
        const std::size_t copyLen = std::min<std::size_t>({rsize, raw.size() - rptr, out.image.size() - vaddr});
        std::memcpy(out.image.data() + vaddr, raw.data() + rptr, copyLen);
    }

    return out;
}

bool testConfigSanitization() {
    CloverOptimize::Core::OptimizeConfig cfg{};
    cfg.mimallocPurgeDelayMs   = 999999;
    cfg.mimallocPageFullRetain = -5;
    cfg.mimallocArenaPurgeMult = 0;
    cfg.mimallocGenericCollect = 10;
    cfg.idleTrimIntervalSec    = -10;
    cfg.vipsMaxMemMb           = 1;
    cfg.vipsMaxConcurrency     = 99;
    cfg.glibMaxUnusedThreads   = 99;
    cfg.glibMaxIdleTimeMs      = -5;
    cfg.sqliteBusyTimeoutMs    = 0;
    cfg.sqliteDurabilityMode   = "unsafe_off";
    cfg.wrapperMinLogLevel     = 99;
    cfg.shiplyPollSliceMs      = 500;

    CloverOptimize::Core::sanitizeConfig(cfg);
    const bool ok = cfg.mimallocPurgeDelayMs == 60000 && cfg.mimallocPageFullRetain == 0 &&
                    cfg.mimallocArenaPurgeMult == 1 && cfg.mimallocGenericCollect == 100 &&
                    cfg.idleTrimIntervalSec == 0 && cfg.vipsMaxMemMb == 4 && cfg.vipsMaxConcurrency == 16 &&
                    cfg.glibMaxUnusedThreads == 32 && cfg.glibMaxIdleTimeMs == 0 && cfg.sqliteBusyTimeoutMs == 1000 &&
                    cfg.sqliteDurabilityMode == "wal_normal" && cfg.wrapperMinLogLevel == 6 &&
                    cfg.shiplyPollSliceMs == 100;
    std::cout << "[SelfTest] Config sanitization: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok;
}

bool testMixedHeapStress() {
    CloverOptimize::Allocator::MimallocBackend::initialize({
            .purgeDelayMs       = 250,
            .purgeDecommits     = true,
            .eagerCommit        = false,
            .pageCommitOnDemand = true,
            .pageReclaimOnFree  = true,
            .pageFullRetain     = 0,
            .arenaPurgeMult     = 1,
            .genericCollect     = 2000,
            .verbose            = false,
    });

    constexpr std::size_t kThreads = 8;
    constexpr std::size_t kIters   = 25000;

    std::atomic<bool> ok{true};

#if defined(_WIN32)
    HANDLE procHeap = GetProcessHeap();
#endif

    const auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (std::size_t t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            std::vector<void*> miPtrs;
            miPtrs.reserve(128);

            for (std::size_t i = 0; i < kIters; ++i) {
                const std::size_t sz = 16u + ((i * 73u + t * 17u) % 2048u);
                void*             p  = mi_malloc(sz);
                if (p == nullptr) {
                    ok.store(false);
                    return;
                }
                std::memset(p, static_cast<int>(i & 0xFFu), std::min<std::size_t>(sz, 32u));
                miPtrs.push_back(p);

                if (miPtrs.size() == 128) {
                    for (void* q: miPtrs) {
                        if (!mi_cfree(q)) {
                            ok.store(false);
                            return;
                        }
                    }
                    miPtrs.clear();
                }

#if defined(_WIN32)
                if ((i & 63u) == 0) {

                    void* foreign = HeapAlloc(procHeap, 0, 64);
                    if (foreign == nullptr || mi_any_heap_contains(foreign) || mi_cfree(foreign)) {
                        ok.store(false);
                        if (foreign != nullptr) {
                            HeapFree(procHeap, 0, foreign);
                        }
                        return;
                    }
                    HeapFree(procHeap, 0, foreign);
                }
#endif
            }

            for (void* q: miPtrs) {
                if (!mi_cfree(q)) {
                    ok.store(false);
                }
            }
        });
    }

    for (auto& w: workers) {
        w.join();
    }

    const auto elapsedUs =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();

    CloverOptimize::Allocator::MimallocBackend::collect(true);
    const auto st = CloverOptimize::Allocator::MimallocBackend::stats();

    const bool optsOk = st.pageCommitOnDemand && st.pageReclaimOnFree && st.pageFullRetain == 0 &&
                        st.arenaPurgeMult == 1 && st.genericCollect == 2000;
    if (!optsOk) {
        std::cerr << "[SelfTest] FAIL mimalloc density options not reflected in stats()\n";
        ok.store(false);
    }

    std::cout << "[SelfTest] Mixed-heap stress (" << kThreads << " threads x " << kIters
              << " alloc/free pairs): " << (ok.load() ? "PASS" : "FAIL") << " in " << elapsedUs
              << " us, mimalloc v" << st.version << ", demandCommit=" << st.pageCommitOnDemand
              << ", reclaimOnFree=" << st.pageReclaimOnFree << ", RSS=" << (st.currentRssBytes / 1024) << " KiB\n";

    return ok.load();
}

bool testWrapperBinary(const std::filesystem::path& path, const bool expectExact55539X64) {
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing binary: " << path.string() << "\n";
        return true;
    }

    auto mapped = loadPeMapped(path);
    if (!mapped) {
        std::cerr << "[SelfTest] FAIL mapping " << path.string() << ": " << mapped.error() << "\n";
        return false;
    }

    auto res = CloverOptimize::Allocator::WrapperResolver::resolve(mapped->image, mapped->preferredBase);
    if (!res) {
        std::cerr << "[SelfTest] FAIL resolving " << path.string() << ": " << res.error() << "\n";
        return false;
    }

    const auto& t = *res;
    std::cout << "[SelfTest] Resolved " << path.filename().string() << " (machine=0x" << std::hex << t.machine
              << ", tlsCallbacks=" << std::dec << t.tlsCallbackCount << "):\n"
              << std::hex
              << "  isNoTcmalloc = 0x" << t.isNoTcmalloc << "\n"
              << "  tcNew        = 0x" << t.tcNew << " (dispatchers=" << std::dec << t.opNew.size() << ")\n"
              << std::hex
              << "  tcDelete     = 0x" << t.tcDelete << " (dispatchers=" << std::dec << t.opDelete.size() << ")\n"
              << std::hex
              << "  tcNewNothrow = 0x" << t.tcNewNothrow << " (dispatchers=" << std::dec << t.opNewNothrow.size()
              << ")\n"
              << std::hex
              << "  crtHeap      = 0x" << t.crtHeapHandle << "\n"
              << "  _malloc_base = 0x" << t.mallocBase << "\n"
              << "  _calloc_base = 0x" << t.callocBase << "\n"
              << "  _free_base   = 0x" << t.freeBase << "\n"
              << "  _realloc_base= 0x" << t.reallocBase << "\n"
              << "  _expand_base = 0x" << t.expandBase << "\n"
              << "  _msize_base  = 0x" << t.msizeBase << std::dec << "\n";

    if (t.opNew.size() != 2 || t.opDelete.size() != 2 || t.opNewNothrow.size() != 2) {
        std::cerr << "[SelfTest] FAIL expected 2 dispatchers per C++ operator group\n";
        return false;
    }
    if (!t.hasCompleteCrtTargets()) {
        std::cerr << "[SelfTest] FAIL incomplete CRT heap targets\n";
        return false;
    }

    if (expectExact55539X64) {
        auto check = [](const char* label, std::uintptr_t got, std::uintptr_t expect) -> bool {
            if (got != expect) {
                std::cerr << "[SelfTest] MISMATCH " << label << ": got=0x" << std::hex << got << ", expect=0x"
                          << expect << std::dec << "\n";
                return false;
            }
            return true;
        };
        bool exact = true;
        exact &= check("isNoTcmalloc", t.isNoTcmalloc, 0x180C2532BuLL);
        exact &= check("opNew[0]", t.opNew[0], 0x180C24BB8uLL);
        exact &= check("opNew[1]", t.opNew[1], 0x180C2547CuLL);
        exact &= check("opDelete[0]", t.opDelete[0], 0x180C24BE1uLL);
        exact &= check("opDelete[1]", t.opDelete[1], 0x180C254A5uLL);
        exact &= check("opNewNothrow[0]", t.opNewNothrow[0], 0x180C254CEuLL);
        exact &= check("opNewNothrow[1]", t.opNewNothrow[1], 0x180C254F7uLL);
        exact &= check("crtHeapHandle", t.crtHeapHandle, 0x187139990uLL);
        exact &= check("_malloc_base", t.mallocBase, 0x1840D8CC0uLL);
        exact &= check("_calloc_base", t.callocBase, 0x1840D5930uLL);
        exact &= check("_free_base", t.freeBase, 0x1840D59B0uLL);
        exact &= check("_realloc_base", t.reallocBase, 0x1840DE7C0uLL);
        exact &= check("_expand_base", t.expandBase, 0x1840DA1D0uLL);
        exact &= check("_msize_base", t.msizeBase, 0x1840BF770uLL);
        if (!exact) {
            return false;
        }
    }

    auto sqlRes = CloverOptimize::Sqlite::SqliteResolver::resolve(mapped->image, mapped->preferredBase);
    if (!sqlRes) {
        std::cerr << "[SelfTest] FAIL SqliteResolver on " << path.string() << ": " << sqlRes.error() << "\n";
        return false;
    }
    auto logRes = CloverOptimize::Logger::LoggerResolver::resolve(mapped->image, mapped->preferredBase);
    if (!logRes) {
        std::cerr << "[SelfTest] FAIL LoggerResolver on " << path.string() << ": " << logRes.error() << "\n";
        return false;
    }
    auto fgeRes = CloverOptimize::Fge::FgeBitstreamResolver::resolve(mapped->image, mapped->preferredBase);
    if (!fgeRes) {
        std::cerr << "[SelfTest] FAIL FgeBitstreamResolver on " << path.string() << ": " << fgeRes.error() << "\n";
        return false;
    }

    if (t.machine == 0x8664u) {
        const auto& s = *sqlRes;
        const auto& l = *logRes;
        const auto& f = *fgeRes;
        std::cout << "[SelfTest] SQLite/XLogger/FGESDK resolved on " << path.parent_path().filename().string() << "/"
                  << path.filename().string() << ":\n"
                  << std::hex
                  << "  nt_sqlite3 : open=0x" << s.ntSqlite.openDatabase << " exec=0x" << s.ntSqlite.exec
                  << " prep=0x" << s.ntSqlite.prepareV2 << " busy=0x" << s.ntSqlite.busyTimeout
                  << " closeImpl=0x" << s.ntSqlite.closeImpl << " free=0x" << s.ntSqlite.freeFn << "\n"
                  << "  std_sqlite3: open=0x" << s.stdSqlite.openDatabase << " exec=0x" << s.stdSqlite.exec
                  << " closeImpl=0x" << s.stdSqlite.closeImpl << "\n"
                  << "  xlogger    : isEnabledFor=0x" << l.isEnabledFor << " xlogger_Level=0x" << l.xloggerLevel
                  << " sendLog=0x" << l.sendLog << " memberToStr=0x" << l.notifyMemberInfoToString
                  << " napiCbSlot=0x" << l.napiGetCbInfoSlot
                  << " napiI32Slot=0x" << l.napiGetValueInt32Slot << "\n"
                  << "  fge        : readBits=0x" << f.readBits << " readVbr=0x" << f.readVbr
                  << " refill=0x" << f.refill << " (layoutOk=" << std::dec << f.refillLayoutVerified << ")"
                  << std::hex << " abort=0x" << f.abortFn
                  << std::dec << "\n";

        if (s.ntSqlite.openDatabase == 0 || s.ntSqlite.exec == 0 || s.ntSqlite.prepareV2 == 0 ||
            s.ntSqlite.busyTimeout == 0 || s.ntSqlite.closeImpl == 0 || s.ntSqlite.freeFn == 0 ||
            s.stdSqlite.openDatabase == 0 || s.stdSqlite.exec == 0 || s.stdSqlite.closeImpl == 0 ||
            !l.hasTarget() || !l.hasSendLogTarget() || !f.hasTargets()) {
            std::cerr << "[SelfTest] FAIL incomplete SQLite/XLogger/FGESDK resolution on x64 binary "
                      << path.string() << "\n";
            return false;
        }

        if (expectExact55539X64) {
            auto check = [](const char* label, std::uintptr_t got, std::uintptr_t expect) -> bool {
                if (got != expect) {
                    std::cerr << "[SelfTest] MISMATCH " << label << ": got=0x" << std::hex << got << ", expect=0x"
                              << expect << std::dec << "\n";
                    return false;
                }
                return true;
            };
            bool exact = true;
            exact &= check("nt_openDatabase", s.ntSqlite.openDatabase, 0x180D2FE80uLL);
            exact &= check("nt_exec", s.ntSqlite.exec, 0x180D30ED0uLL);
            exact &= check("nt_prepareV2", s.ntSqlite.prepareV2, 0x180D335F0uLL);
            exact &= check("nt_busyTimeout", s.ntSqlite.busyTimeout, 0x180D2EAB0uLL);
            exact &= check("nt_closeImpl", s.ntSqlite.closeImpl, 0x180D2E3D0uLL);
            exact &= check("nt_free", s.ntSqlite.freeFn, 0x182261EF0uLL);
            exact &= check("std_openDatabase", s.stdSqlite.openDatabase, 0x180D6ECF0uLL);
            exact &= check("std_exec", s.stdSqlite.exec, 0x180D6ABB0uLL);
            exact &= check("std_closeImpl", s.stdSqlite.closeImpl, 0x180D6DA50uLL);
            exact &= check("xlogger_Level", l.xloggerLevel, 0x180DEC9C5uLL);
            exact &= check("sendLog", l.sendLog, 0x1810F6852uLL);
            exact &= check("notifyMemberInfoToString", l.notifyMemberInfoToString, 0x180A0E050uLL);
            exact &= check("fge_readBits", f.readBits, 0x1837A04ACuLL);
            exact &= check("fge_readVbr", f.readVbr, 0x18379F852uLL);
            exact &= check("fge_refill", f.refill, 0x1837A0630uLL);
            exact &= check("fge_abort", f.abortFn, 0x1840C7290uLL);
            if (!f.refillLayoutVerified) {
                std::cerr << "[SelfTest] FAIL expected refillLayoutVerified=true on 55539\n";
                exact = false;
            }
            return exact;
        }
    }

    if (t.machine == 0xAA64u && t.isNoTcmalloc == 0x180C028B4uLL) {
        auto check = [](const char* label, std::uintptr_t got, std::uintptr_t expect) -> bool {
            if (got != expect) {
                std::cerr << "[SelfTest] ARM64 MISMATCH " << label << ": got=0x" << std::hex << got << ", expect=0x"
                          << expect << std::dec << "\n";
                return false;
            }
            return true;
        };
        bool exact = true;
        exact &= check("opNew[0]", t.opNew[0], 0x180C021E0uLL);
        exact &= check("opNew[1]", t.opNew[1], 0x180C02A10uLL);
        exact &= check("opDelete[0]", t.opDelete[0], 0x180C02214uLL);
        exact &= check("opDelete[1]", t.opDelete[1], 0x180C02A44uLL);
        exact &= check("opNewNothrow[0]", t.opNewNothrow[0], 0x180C02A78uLL);
        exact &= check("opNewNothrow[1]", t.opNewNothrow[1], 0x180C02AACuLL);
        exact &= check("crtHeapHandle", t.crtHeapHandle, 0x186D320B0uLL);
        exact &= check("_malloc_base", t.mallocBase, 0x183ED9B48uLL);
        exact &= check("_calloc_base", t.callocBase, 0x183ED6160uLL);
        exact &= check("_free_base", t.freeBase, 0x183ED6218uLL);
        exact &= check("_realloc_base", t.reallocBase, 0x183EDF7A0uLL);
        exact &= check("_msize_base", t.msizeBase, 0x183EC42B0uLL);
        return exact;
    }

    return true;
}

auto readBinaryFile(const std::filesystem::path& filePath) -> std::expected<std::vector<std::uint8_t>, std::string> {
    std::ifstream ifs(filePath, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return std::unexpected("failed to open file: " + filePath.string());
    }
    const auto sz = static_cast<std::size_t>(ifs.tellg());
    ifs.seekg(0);
    std::vector<std::uint8_t> data(sz);
    if (!ifs.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(sz))) {
        return std::unexpected("failed to read file: " + filePath.string());
    }
    return data;
}

bool testLinuxElfBinary(const std::filesystem::path& path,
                        const std::uintptr_t         expectedFreeGlobDat,
                        const std::uintptr_t         expectedMallocGlobDat) {
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing Linux ELF binary: " << path.string() << "\n";
        return true;
    }

    auto raw = readBinaryFile(path);
    if (!raw) {
        std::cerr << "[SelfTest] FAIL reading " << path.string() << ": " << raw.error() << "\n";
        return false;
    }

    auto table = CloverOptimize::Allocator::PosixBindingScanner::scanElfImage(*raw);
    if (!table) {
        std::cerr << "[SelfTest] FAIL scanning ELF " << path.string() << ": " << table.error() << "\n";
        return false;
    }

    std::size_t totalPrimary   = 0;
    std::size_t totalSecondary = 0;
    for (const auto& s: table->symbols) {
        totalPrimary += s.primarySlots.size();
        totalSecondary += s.secondarySlots.size();
    }
    std::cout << "[SelfTest] Scanned Linux ELF " << path.filename().string() << ": trackedSymbols="
              << table->symbols.size() << ", primarySlots=" << totalPrimary << ", secondarySlots=" << totalSecondary
              << "\n";

    const char* requiredSymbols[] = {
            "free",
            "malloc",
            "calloc",
            "realloc",
            "posix_memalign",
            "_ZdlPv",
            "_ZdaPv",
            "_ZdlPvSt11align_val_t",
            "_ZdaPvSt11align_val_t",
            "_Znwm",
            "_Znam",
            "_ZnwmRKSt9nothrow_t",
            "_ZnwmSt11align_val_t",
            "_ZnamSt11align_val_t",
    };

    bool ok = true;
    for (const char* sym: requiredSymbols) {
        const auto* entry = table->find(sym);
        if (entry == nullptr || entry->primarySlots.empty()) {
            std::cerr << "[SelfTest] FAIL Linux ELF missing primary GOT slot for " << sym << "\n";
            ok = false;
        }
    }

    const auto* freeEntry   = table->find("free");
    const auto* mallocEntry = table->find("malloc");
    if (freeEntry == nullptr || freeEntry->secondarySlots.size() != 1 ||
        freeEntry->secondarySlots[0] != expectedFreeGlobDat) {
        std::cerr << "[SelfTest] FAIL Linux ELF free GLOB_DAT mismatch (expected 0x" << std::hex << expectedFreeGlobDat
                  << std::dec << ")\n";
        ok = false;
    }
    if (mallocEntry == nullptr || mallocEntry->secondarySlots.size() != 1 ||
        mallocEntry->secondarySlots[0] != expectedMallocGlobDat) {
        std::cerr << "[SelfTest] FAIL Linux ELF malloc GLOB_DAT mismatch (expected 0x" << std::hex
                  << expectedMallocGlobDat << std::dec << ")\n";
        ok = false;
    }
    return ok;
}

bool testMacOsMachOBinary(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing macOS Mach-O binary: " << path.string() << "\n";
        return true;
    }

    auto raw = readBinaryFile(path);
    if (!raw) {
        std::cerr << "[SelfTest] FAIL reading " << path.string() << ": " << raw.error() << "\n";
        return false;
    }

    const auto slices = CloverOptimize::Allocator::PosixBindingScanner::listFatMachOSlices(*raw);
    if (slices.empty()) {
        std::cerr << "[SelfTest] FAIL no Mach-O slices found in " << path.string() << "\n";
        return false;
    }

    bool ok = true;
    for (const auto& sl: slices) {
        const std::span<const std::uint8_t> view{raw->data() + sl.offset, sl.size};
        auto table = CloverOptimize::Allocator::PosixBindingScanner::scanMachOSlice(view);
        if (!table) {
            std::cerr << "[SelfTest] FAIL scanning Mach-O slice cpu=0x" << std::hex << sl.cpuType << std::dec << ": "
                      << table.error() << "\n";
            ok = false;
            continue;
        }

        std::size_t totalPrimary   = 0;
        std::size_t totalSecondary = 0;
        for (const auto& s: table->symbols) {
            totalPrimary += s.primarySlots.size();
            totalSecondary += s.secondarySlots.size();
        }
        std::cout << "[SelfTest] Scanned macOS Mach-O slice cpu=0x" << std::hex << sl.cpuType << std::dec
                  << ": trackedSymbols=" << table->symbols.size() << ", primarySlots=" << totalPrimary
                  << ", secondarySlots=" << totalSecondary << "\n";

        const char* requiredSymbols[] = {
                "free",
                "malloc",
                "calloc",
                "realloc",
                "_ZdlPv",
                "_ZdaPv",
                "_ZdlPvSt11align_val_t",
                "_Znwm",
                "_Znam",
                "_ZnwmRKSt9nothrow_t",
                "_ZnwmSt11align_val_t",
        };
        for (const char* sym: requiredSymbols) {
            const auto* entry = table->find(sym);
            if (entry == nullptr || entry->primarySlots.empty()) {
                std::cerr << "[SelfTest] FAIL macOS slice missing primary slot for " << sym << "\n";
                ok = false;
            }
        }

        const auto* freeEntry    = table->find("free");
        const auto* mallocEntry  = table->find("malloc");
        const auto* callocEntry  = table->find("calloc");
        const auto* reallocEntry = table->find("realloc");
        if (freeEntry == nullptr || freeEntry->secondarySlots.size() != 9u) {
            std::cerr << "[SelfTest] FAIL macOS slice expected 9 secondary __DATA/__const slots for free, got "
                      << (freeEntry ? freeEntry->secondarySlots.size() : 0u) << "\n";
            ok = false;
        }
        if (mallocEntry == nullptr || mallocEntry->secondarySlots.size() != 7u) {
            std::cerr << "[SelfTest] FAIL macOS slice expected 7 secondary __DATA/__const slots for malloc, got "
                      << (mallocEntry ? mallocEntry->secondarySlots.size() : 0u) << "\n";
            ok = false;
        }
        if (callocEntry == nullptr || callocEntry->secondarySlots.size() != 4u) {
            std::cerr << "[SelfTest] FAIL macOS slice expected 4 secondary __DATA/__const slots for calloc, got "
                      << (callocEntry ? callocEntry->secondarySlots.size() : 0u) << "\n";
            ok = false;
        }
        if (reallocEntry == nullptr || reallocEntry->secondarySlots.size() != 1u) {
            std::cerr << "[SelfTest] FAIL macOS slice expected 1 secondary __DATA/__const slot for realloc, got "
                      << (reallocEntry ? reallocEntry->secondarySlots.size() : 0u) << "\n";
            ok = false;
        }
    }

    return ok;
}

bool testFgeBitstreamBitExactness() {

    std::vector<std::uint8_t> bytes(4096u);
    std::uint64_t             rng = 0x9E3779B97F4A7C15uLL;
    for (auto& b: bytes) {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        b = static_cast<std::uint8_t>((rng * 0x2545F4914F6CDD1DuLL) >> 56);
    }

    auto readOracleBits = [&](std::size_t& bitPos, const std::uint32_t nbits) -> std::uint64_t {
        std::uint64_t acc = 0;
        for (std::uint32_t i = 0; i < nbits; ++i) {
            const std::size_t byteIdx = bitPos / 8u;
            const std::size_t bitIdx  = bitPos % 8u;
            const std::uint64_t bit   = (bytes[byteIdx] >> bitIdx) & 1u;
            acc |= (bit << i);
            ++bitPos;
        }
        return acc;
    };

    auto readOracleVbr = [&](std::size_t& bitPos, const std::uint32_t width) -> std::uint32_t {
        const std::uint32_t k       = width - 1u;
        const std::uint32_t contBit = std::uint32_t{1} << k;
        const std::uint32_t mask    = contBit - 1u;
        std::uint32_t       acc     = 0;
        std::uint32_t       shift   = 0;
        for (;;) {
            const auto chunk = static_cast<std::uint32_t>(readOracleBits(bitPos, width));
            acc |= (chunk & mask) << (shift & 31u);
            if ((chunk & contBit) == 0u) {
                return acc;
            }
            shift += k;
        }
    };

    struct TestReader {
        CloverOptimize::Fge::BitReaderHeader hdr{};
        const std::uint8_t*                  data{nullptr};
        std::size_t                          size{0};
        std::size_t                          bytePos{0};
        bool                                 aborted{false};
    };

    auto refill = [](CloverOptimize::Fge::BitReaderHeader* const h) noexcept {
        auto* const r = reinterpret_cast<TestReader*>(h);
        if (r->bytePos >= r->size) {
            r->hdr.bitBuf   = 0;
            r->hdr.bitCount = 0;
            return;
        }
        const std::size_t availBytes = std::min<std::size_t>(8u, r->size - r->bytePos);
        std::uint64_t     word       = 0;
        std::memcpy(&word, r->data + r->bytePos, availBytes);
        r->bytePos += availBytes;
        r->hdr.bitBuf   = word;
        r->hdr.bitCount = static_cast<std::uint32_t>(availBytes * 8u);
    };

    {
        TestReader  tr{.data = bytes.data(), .size = bytes.size()};
        std::size_t oBitPos = 0;
        std::size_t count   = 0;
        while (oBitPos + 63u < bytes.size() * 8u) {
            rng ^= rng >> 12;
            rng ^= rng << 25;
            rng ^= rng >> 27;
            const std::uint32_t nbits = 1u + static_cast<std::uint32_t>(rng % 63u);
            const std::uint64_t got   = CloverOptimize::Fge::Detail::fastReadBits(
                    &tr.hdr, nbits, refill, [&]() noexcept { tr.aborted = true; });
            const std::uint64_t exp = readOracleBits(oBitPos, nbits);
            if (tr.aborted || got != exp) {
                std::cerr << "[SelfTest] FAIL fastReadBits mismatch at iter " << count << " nbits=" << nbits
                          << " got=0x" << std::hex << got << " exp=0x" << exp << std::dec << "\n";
                return false;
            }
            ++count;
        }
    }

    {
        TestReader  tr{.data = bytes.data(), .size = bytes.size()};
        std::size_t oBitPos = 0;
        std::size_t count   = 0;
        while (oBitPos + 256u < bytes.size() * 8u) {
            rng ^= rng >> 12;
            rng ^= rng << 25;
            rng ^= rng >> 27;
            const std::uint32_t width = 2u + static_cast<std::uint32_t>(rng % 31u);
            const std::uint32_t got   = CloverOptimize::Fge::Detail::fastReadVbr(
                    &tr.hdr, width, refill, [&]() noexcept { tr.aborted = true; });
            const std::uint32_t exp = readOracleVbr(oBitPos, width);
            if (tr.aborted || got != exp) {
                std::cerr << "[SelfTest] FAIL fastReadVbr mismatch at iter " << count << " width=" << width
                          << " got=0x" << std::hex << got << " exp=0x" << exp << std::dec << "\n";
                return false;
            }
            ++count;
        }
    }

    for (std::size_t tailLen = 1u; tailLen <= 15u; ++tailLen) {
        CloverOptimize::Fge::BitReaderHeader hdr{
                .data     = bytes.data(),
                .size     = tailLen,
                .bitBuf   = 0,
                .bitCount = 0,
                .reserved = 0,
                .offset   = 0,
        };
        std::size_t oBitPos = 0;
        bool        aborted = false;
        auto        doRefill = [&](CloverOptimize::Fge::BitReaderHeader* const r) noexcept {
            if (!CloverOptimize::Fge::Detail::fastRefill(r)) {
                aborted = true;
            }
        };
        while (oBitPos + 5u <= tailLen * 8u) {
            const std::uint64_t got =
                    CloverOptimize::Fge::Detail::fastReadBits(&hdr, 5u, doRefill, [&]() noexcept { aborted = true; });
            const std::uint64_t exp = readOracleBits(oBitPos, 5u);
            if (aborted || got != exp) {
                std::cerr << "[SelfTest] FAIL fastRefill tailLen=" << tailLen << " got=0x" << std::hex << got
                          << " exp=0x" << exp << std::dec << "\n";
                return false;
            }
        }

        hdr.offset = tailLen;
        if (CloverOptimize::Fge::Detail::fastRefill(&hdr)) {
            std::cerr << "[SelfTest] FAIL fastRefill succeeded past EOF for tailLen=" << tailLen << "\n";
            return false;
        }
    }

    {
        std::uint8_t tiny[2]{0xAAu, 0x55u};
        TestReader   tr{.data = tiny, .size = sizeof(tiny)};
        (void) CloverOptimize::Fge::Detail::fastReadBits(&tr.hdr, 24u, refill, [&]() noexcept { tr.aborted = true; });
        if (!tr.aborted) {
            std::cerr << "[SelfTest] FAIL fastReadBits underflow did not trigger abort callback\n";
            return false;
        }
    }

    std::cout << "[SelfTest] FGESDK BitReader differential fuzz (ReadBits + ReadVBR + fastRefill tails 1..15 + underflow): PASS\n";
    return true;
}

bool testShiplyPcqqBinary(const std::filesystem::path& path) {
#if !defined(_WIN32)
    (void) path;
    return true;
#else
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing shiply-pcqq.node: " << path.string() << "\n";
        return true;
    }
    auto mapped = loadPeMapped(path);
    if (!mapped) {
        std::cerr << "[SelfTest] FAIL mapping " << path.string() << ": " << mapped.error() << "\n";
        return false;
    }
    auto res = CloverOptimize::Host::ShiplyPollResolver::resolve(mapped->image);
    if (!res || !res->hasTargets()) {
        std::cerr << "[SelfTest] FAIL ShiplyPollResolver on " << path.string() << "\n";
        return false;
    }
    std::cout << "[SelfTest] ShiplyPollResolver resolved " << path.filename().string() << ": guardImm=+0x" << std::hex
              << res->guardImmRva << " sliceImm=+0x" << res->sliceImmRva << " iterImm=+0x" << res->iterImmRva
              << std::dec << "\n";

    const std::uint8_t saved          = mapped->image[res->iterImmRva];
    mapped->image[res->iterImmRva]    = 0x01u;
    const auto neg                    = CloverOptimize::Host::ShiplyPollResolver::resolve(mapped->image);
    mapped->image[res->iterImmRva]    = saved;
    if (!neg || neg->hasTargets()) {
        std::cerr << "[SelfTest] FAIL ShiplyPollResolver negative test did not reject mutated loop\n";
        return false;
    }
    return true;
#endif
}

bool verifyOilpanOnMapped(std::vector<std::uint8_t>& image,
                          const std::uintptr_t       preferredBase,
                          const std::string&         label,
                          const std::uint32_t        expectedSite0Rva,
                          const std::size_t          expectedSite0Len,
                          const bool                 runNegativeRegressions) {
#if !defined(_WIN32)
    (void) image;
    (void) preferredBase;
    (void) label;
    (void) expectedSite0Rva;
    (void) expectedSite0Len;
    (void) runNegativeRegressions;
    return true;
#else
    auto res = CloverOptimize::Oilpan::OilpanResolver::resolve(image, preferredBase);
    if (!res) {
        std::cerr << "[SelfTest] FAIL OilpanResolver on " << label << ": " << res.error() << "\n";
        return false;
    }
    const auto& plan = *res;
    if (plan.status != CloverOptimize::Oilpan::OilpanResolveStatus::Vulnerable || !plan.isPatchable()) {
        std::cerr << "[SelfTest] FAIL OilpanResolver expected Vulnerable on " << label << " (" << plan.note << ")\n";
        return false;
    }
    if (expectedSite0Rva != 0 && plan.site0.rva != expectedSite0Rva) {
        std::cerr << "[SelfTest] FAIL OilpanResolver Site0 RVA mismatch on " << label << ": got=0x" << std::hex
                  << plan.site0.rva << ", expect=0x" << expectedSite0Rva << std::dec << "\n";
        return false;
    }
    if (expectedSite0Len != 0 && plan.site0.expectedOriginal.size() != expectedSite0Len) {
        std::cerr << "[SelfTest] FAIL OilpanResolver Site0 len mismatch on " << label << ": got="
                  << plan.site0.expectedOriginal.size() << ", expect=" << expectedSite0Len << "\n";
        return false;
    }
    if (plan.freeMemoryHandlingOffset != 0x108u || plan.engineBGuards.size() != 4u || !plan.decommitFlagVerified ||
        plan.decommitFlagDefault != 1u) {
        std::cerr << "[SelfTest] FAIL OilpanResolver invariant mismatch on " << label << ": disp=0x" << std::hex
                  << plan.freeMemoryHandlingOffset << std::dec << ", guards=" << plan.engineBGuards.size()
                  << ", flagVerified=" << plan.decommitFlagVerified
                  << ", flagDefault=" << static_cast<unsigned>(plan.decommitFlagDefault) << "\n";
        return false;
    }

    std::cout << "[SelfTest] OilpanResolver " << label << " (machine=0x" << std::hex << plan.machine
              << "): Site0=0x" << plan.site0.rva << " (" << std::dec << plan.site0.expectedOriginal.size()
              << "B), disp=+0x" << std::hex << plan.freeMemoryHandlingOffset << ", FinishIfRunning=0x"
              << plan.finishIfRunningRva << std::dec << ", EngineB guards=" << plan.engineBGuards.size()
              << ", decommitFlag=" << static_cast<unsigned>(plan.decommitFlagDefault) << "\n";

    if (runNegativeRegressions) {

        {
            std::vector<std::uint8_t> saved(image.begin() + plan.site0.rva,
                                            image.begin() + plan.site0.rva + plan.site0.replacement.size());
            std::memcpy(image.data() + plan.site0.rva, plan.site0.replacement.data(), plan.site0.replacement.size());
            const auto neg1 = CloverOptimize::Oilpan::OilpanResolver::resolve(image, preferredBase);
            std::memcpy(image.data() + plan.site0.rva, saved.data(), saved.size());
            if (!neg1 || neg1->status != CloverOptimize::Oilpan::OilpanResolveStatus::NotAffected ||
                neg1->isPatchable()) {
                std::cerr << "[SelfTest] FAIL OilpanResolver negative test #1 (already-NOP Site0) did not return NotAffected\n";
                return false;
            }
        }

        {

            const std::uint32_t cmpImmRva = 0x102769Cu + 6u;
            const std::uint8_t  origByte  = image[cmpImmRva];
            if (origByte != 0x01u) {
                std::cerr << "[SelfTest] FAIL OilpanResolver negative test #2 setup mismatch at 0x" << std::hex
                          << cmpImmRva << std::dec << "\n";
                return false;
            }
            image[cmpImmRva] = 0x02u;
            const auto neg2  = CloverOptimize::Oilpan::OilpanResolver::resolve(image, preferredBase);
            image[cmpImmRva] = origByte;
            if (!neg2 || neg2->status != CloverOptimize::Oilpan::OilpanResolveStatus::NotAffected ||
                neg2->isPatchable()) {
                std::cerr << "[SelfTest] FAIL OilpanResolver negative test #2 (Chrome 145+ FinishIfRunning) did not return NotAffected\n";
                return false;
            }
        }

        {
            const auto&        g0       = plan.engineBGuards[0];
            const std::uint8_t origByte = image[g0.rva];
            image[g0.rva]               = 0x02u;
            const auto neg3             = CloverOptimize::Oilpan::OilpanResolver::resolve(image, preferredBase);
            image[g0.rva]               = origByte;
            if (neg3.has_value()) {
                std::cerr << "[SelfTest] FAIL OilpanResolver negative test #3 (broken Engine B guard) did not fail closed\n";
                return false;
            }
        }

        std::cout << "[SelfTest] OilpanResolver negative regressions (NOP-Site0 / Chrome145+ / Fail-Closed EngineB): PASS\n";
    }

    return true;
#endif
}

bool testQqntHostBinary(const std::filesystem::path& path,
                        const bool                   expectEnvCache,
                        const std::uint32_t          expectedOilpanSite0 = 0,
                        const std::size_t            expectedOilpanLen   = 0,
                        const bool                   runOilpanNegatives  = false) {
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing QQNT.dll binary: " << path.string() << "\n";
        return true;
    }

    auto mapped = loadPeMapped(path);
    if (!mapped) {
        std::cerr << "[SelfTest] FAIL mapping " << path.string() << ": " << mapped.error() << "\n";
        return false;
    }

    bool ok = true;
    if (expectEnvCache) {
        auto res = CloverOptimize::Host::QqntEnvResolver::resolve(mapped->image, mapped->preferredBase);
        if (!res) {
            std::cerr << "[SelfTest] FAIL QqntEnvResolver on " << path.string() << ": " << res.error() << "\n";
            ok = false;
        } else if (!res->hasTarget() || res->v8ThreadCheckCallsites < 4u) {
            std::cerr << "[SelfTest] FAIL QqntEnvResolver missed V8_THREAD_CHECK target on " << path.string() << "\n";
            ok = false;
        } else {
            std::cout << "[SelfTest] QQNT.dll getenv(V8_THREAD_CHECK) resolved on "
                      << path.parent_path().filename().string() << "/" << path.filename().string() << ": getenvBody=0x"
                      << std::hex << res->getenvBody << std::dec << " callsites=" << res->v8ThreadCheckCallsites
                      << "\n";
        }
    }

    const std::string label = path.parent_path().filename().string() + "/" + path.filename().string();
    ok &= verifyOilpanOnMapped(
            mapped->image, mapped->preferredBase, label, expectedOilpanSite0, expectedOilpanLen, runOilpanNegatives);
    return ok;
}

bool testShiplyDllBinary(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) {
        std::cout << "[SelfTest] Skipping missing shiply.dll binary: " << path.string() << "\n";
        return true;
    }
    auto mapped = loadPeMapped(path);
    if (!mapped) {
        std::cerr << "[SelfTest] FAIL mapping " << path.string() << ": " << mapped.error() << "\n";
        return false;
    }
    auto res = CloverOptimize::Host::ShiplyPollResolver::resolveShiplyThreadPool(mapped->image, mapped->preferredBase);
    if (!res || !res->hasTargets()) {
        std::cerr << "[SelfTest] FAIL ShiplyPollResolver::resolveShiplyThreadPool on " << path.string() << "\n";
        return false;
    }
    const auto rva = res->resHubQueueCtor - mapped->preferredBase;
    std::cout << "[SelfTest] shiply.dll ResHubOperationQueue::ctor resolved: va=0x" << std::hex
              << res->resHubQueueCtor << " (rva=+0x" << rva << ")" << std::dec << "\n";
    return true;
}

}

int main(int argc, char** argv) {
    bool allPass = true;

    allPass &= testConfigSanitization();
    allPass &= testFgeBitstreamBitExactness();
    allPass &= testMixedHeapStress();

    if (argc >= 2) {
        for (int i = 1; i < argc; ++i) {
            const std::filesystem::path p{argv[i]};
            allPass &= testWrapperBinary(p, false);
        }
    } else {
        allPass &= testWrapperBinary(R"(E:\QQNT\55539-Windows\wrapper.node)", true);
        allPass &= testWrapperBinary(R"(C:\Program Files\Tencent\QQNT\versions\9.9.38-55173\resources\app\wrapper.node)",
                                     false);
        allPass &= testWrapperBinary(R"(E:\QQNT\54985-Windows\wrapper.node)", false);
        allPass &= testWrapperBinary(R"(E:\QQNT\49738-Windows\wrapper.node)", false);
        allPass &= testWrapperBinary(R"(E:\QQNT\55539-Windows\wrapper-arm64.node)", false);
        allPass &= testShiplyPcqqBinary(R"(C:\Program Files\Tencent\QQNT\versions\9.9.38-55173\resources\app\shiply-pcqq.node)");
        allPass &= testShiplyDllBinary(R"(C:\Program Files\Tencent\QQNT\versions\9.9.38-55173\resources\app\shiply.dll)");
        allPass &= testQqntHostBinary(
                R"(C:\Program Files\Tencent\QQNT\versions\9.9.38-55173\QQNT.dll)", true, 0x476D5D1u, 8u, false);
        allPass &= testQqntHostBinary(R"(E:\QQNT\54395-Windows\QQNT.dll)", true, 0x476D501u, 8u, true);
        allPass &= testQqntHostBinary(R"(E:\QQNT\51728-Windows\QQNT.dll)", true, 0x47454A1u, 8u, false);
        allPass &= testQqntHostBinary(R"(E:\QQNT\49738-Windows\QQNT.dll)", true, 0x42EA28Du, 7u, false);
        allPass &= testQqntHostBinary(R"(E:\QQNT\54395-Windows\QQNT_arm64.dll)", false, 0x3E7DD94u, 4u, false);
        allPass &= testQqntHostBinary(R"(E:\QQNT\49738-Windows\QQNT-arm64.dll)", false, 0x39F9B70u, 4u, false);
        allPass &= testLinuxElfBinary(R"(E:\QQNT\55539-Linux\wrapper.node)", 0x9274490uLL, 0x9274498uLL);
        allPass &= testLinuxElfBinary(R"(E:\QQNT\55539-Linux\wrapper-arm64.node)", 0x8D7EB30uLL, 0x8D7BA38uLL);
        allPass &= testMacOsMachOBinary(R"(E:\QQNT\55173-macOS\wrapper.node)");
    }

    return allPass ? 0 : 1;
}
