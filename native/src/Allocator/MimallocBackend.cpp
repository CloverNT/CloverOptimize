#include "CloverOptimize/Allocator/MimallocBackend.hpp"

#include <atomic>
#include <mutex>

#include <mimalloc.h>

namespace CloverOptimize::Allocator {
namespace {

    std::atomic<bool> gInitialized{false};
    std::once_flag    gInitOnce;

}

void MimallocBackend::initialize(const MimallocOptions& options) noexcept {
    std::call_once(gInitOnce, [&options]() noexcept {
        mi_option_set_enabled(mi_option_show_errors, options.verbose);
        mi_option_set_enabled(mi_option_verbose, options.verbose);
        mi_option_set(mi_option_purge_delay, static_cast<long>(options.purgeDelayMs));
        mi_option_set_enabled(mi_option_purge_decommits, options.purgeDecommits);
        mi_option_set(mi_option_arena_eager_commit, options.eagerCommit ? 1L : 0L);

        mi_option_set(mi_option_page_commit_on_demand, options.pageCommitOnDemand ? 1L : 0L);
        mi_option_set(mi_option_page_reclaim_on_free, options.pageReclaimOnFree ? 1L : 0L);
        mi_option_set(mi_option_page_full_retain, static_cast<long>(options.pageFullRetain));
        mi_option_set(mi_option_arena_purge_mult, static_cast<long>(options.arenaPurgeMult));
        mi_option_set(mi_option_generic_collect, static_cast<long>(options.genericCollect));
        mi_option_set(mi_option_arena_purge_min_size, 16L);
        mi_option_set(mi_option_page_cross_thread_max_reclaim, 8L);

        if (void* warmup = mi_malloc(32); warmup != nullptr) {
            mi_free(warmup);
        }

        gInitialized.store(true, std::memory_order_release);
    });
}

void MimallocBackend::collect(const bool force) noexcept {
    if (!isInitialized()) {
        return;
    }
    mi_collect(force);
}

auto MimallocBackend::version() noexcept -> std::int32_t {
    return static_cast<std::int32_t>(mi_version());
}

auto MimallocBackend::stats() noexcept -> MimallocStats {
    MimallocStats out{};
    out.version            = version();
    out.purgeDelayMs       = static_cast<std::int64_t>(mi_option_get(mi_option_purge_delay));
    out.purgeDecommits     = mi_option_is_enabled(mi_option_purge_decommits);
    out.pageCommitOnDemand = mi_option_get(mi_option_page_commit_on_demand) == 1L;
    out.pageReclaimOnFree  = mi_option_get(mi_option_page_reclaim_on_free) == 1L;
    out.pageFullRetain     = static_cast<std::int64_t>(mi_option_get(mi_option_page_full_retain));
    out.arenaPurgeMult     = static_cast<std::int64_t>(mi_option_get(mi_option_arena_purge_mult));
    out.genericCollect     = static_cast<std::int64_t>(mi_option_get(mi_option_generic_collect));

    std::size_t elapsedMs  = 0;
    std::size_t userMs     = 0;
    std::size_t systemMs   = 0;
    std::size_t currentRss = 0;
    std::size_t peakRss    = 0;
    std::size_t currentCom = 0;
    std::size_t peakCom    = 0;
    std::size_t pageFaults = 0;
    mi_process_info(&elapsedMs, &userMs, &systemMs, &currentRss, &peakRss, &currentCom, &peakCom, &pageFaults);

    out.elapsedMs          = static_cast<std::uint64_t>(elapsedMs);
    out.userMs             = static_cast<std::uint64_t>(userMs);
    out.systemMs           = static_cast<std::uint64_t>(systemMs);
    out.currentRssBytes    = static_cast<std::uint64_t>(currentRss);
    out.peakRssBytes       = static_cast<std::uint64_t>(peakRss);
    out.currentCommitBytes = static_cast<std::uint64_t>(currentCom);
    out.peakCommitBytes    = static_cast<std::uint64_t>(peakCom);
    out.pageFaults         = static_cast<std::uint64_t>(pageFaults);
    return out;
}

auto MimallocBackend::isInitialized() noexcept -> bool {
    return gInitialized.load(std::memory_order_acquire);
}

}
