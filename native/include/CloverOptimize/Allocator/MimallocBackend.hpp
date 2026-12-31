#pragma once

#include <cstddef>
#include <cstdint>

namespace CloverOptimize::Allocator {

struct MimallocOptions {
    std::int32_t purgeDelayMs{250};
    bool         purgeDecommits{true};
    bool         eagerCommit{false};
    bool         pageCommitOnDemand{true};
    bool         pageReclaimOnFree{true};
    std::int32_t pageFullRetain{0};
    std::int32_t arenaPurgeMult{1};
    std::int32_t genericCollect{2000};
    bool         verbose{false};
};

struct MimallocStats {
    std::int32_t  version{0};
    std::uint64_t elapsedMs{0};
    std::uint64_t userMs{0};
    std::uint64_t systemMs{0};
    std::uint64_t currentRssBytes{0};
    std::uint64_t peakRssBytes{0};
    std::uint64_t currentCommitBytes{0};
    std::uint64_t peakCommitBytes{0};
    std::uint64_t pageFaults{0};
    std::int64_t  purgeDelayMs{0};
    bool          purgeDecommits{true};
    bool          pageCommitOnDemand{false};
    bool          pageReclaimOnFree{false};
    std::int64_t  pageFullRetain{0};
    std::int64_t  arenaPurgeMult{0};
    std::int64_t  genericCollect{0};
};

class MimallocBackend {
public:
    static void initialize(const MimallocOptions& options) noexcept;

    static void collect(bool force) noexcept;

    [[nodiscard]] static auto version() noexcept -> std::int32_t;

    [[nodiscard]] static auto stats() noexcept -> MimallocStats;

    [[nodiscard]] static auto isInitialized() noexcept -> bool;
};

}
