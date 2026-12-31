#include "CloverOptimize/Host/ShiplyPollOptimizer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <vector>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Host/ShiplyPollResolver.hpp"

namespace CloverOptimize::Host {
namespace {

    constexpr int kHookPriority = -500;

    using ResHubQueueCtorSig = void*(void*, const void*, int);

    std::atomic<ResHubQueueCtorSig*> gOrigResHubQueueCtor{nullptr};
    std::atomic<int>                 gShiplyMaxQueueThreads{0};
    std::atomic<std::uint64_t>       gShiplyThreadsSaved{0};

    auto directResHubQueueCtor(void* const self, const void* const queueName, int threadCount) -> void* {
        const int cap = gShiplyMaxQueueThreads.load(std::memory_order_relaxed);
        if (cap > 0 && threadCount > cap) {
            gShiplyThreadsSaved.fetch_add(static_cast<std::uint64_t>(threadCount - cap), std::memory_order_relaxed);
            threadCount = cap;
        }
        if (auto* const orig = gOrigResHubQueueCtor.load(std::memory_order_acquire); orig != nullptr) {
            return orig(self, queueName, threadCount);
        }
        return self;
    }

    template <class T>
    [[nodiscard]] auto toBytes(const T val) -> std::vector<std::uint8_t> {
        std::vector<std::uint8_t> out(sizeof(T));
        std::memcpy(out.data(), &val, sizeof(T));
        return out;
    }

}

auto ShiplyPollOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                     const Core::OptimizeConfig&                    cfg,
                                     const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }

    if (!cfg.enableShiplyPollThrottle) {
        std::lock_guard lock(mMutex);
        mDetail = "disabled by config";
        return {};
    }

    gShiplyMaxQueueThreads.store(cfg.shiplyMaxQueueThreads, std::memory_order_release);

    if (const auto mod = CloverNT::Memory::FindModule("shiply-pcqq.node")) {
        (void) attachToShiply(ctx, mod->base(), mod->size(), "shiply-pcqq.node");
    } else {
        std::lock_guard lock(mMutex);
        mDetail = "waiting for shiply-pcqq.node load";
    }

    if (cfg.shiplyMaxQueueThreads > 0) {
        if (const auto dllMod = CloverNT::Memory::FindModule("shiply.dll")) {
            (void) attachToShiplyDll(ctx, dllMod->base(), dllMod->size(), "shiply.dll");
        }
    }

    return {};
}

void ShiplyPollOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                                         const CloverNT::Event::DllLoadInfo&    info) {
    const std::string_view probeName = info.baseName.empty() ? info.fullPath : info.baseName;
    if (!mAttached.load(std::memory_order_acquire) && Core::Platform::isShiplyPcqqModuleName(probeName)) {
        (void) attachToShiply(ctx,
                              static_cast<std::uintptr_t>(info.baseAddress),
                              static_cast<std::size_t>(info.imageSize),
                              info.baseName.empty() ? probeName : std::string_view{info.baseName});
    }
    if (!mThreadCapAttached.load(std::memory_order_acquire) && mConfig.shiplyMaxQueueThreads > 0 &&
        Core::Platform::isShiplyDllModuleName(probeName)) {
        (void) attachToShiplyDll(ctx,
                                 static_cast<std::uintptr_t>(info.baseAddress),
                                 static_cast<std::size_t>(info.imageSize),
                                 info.baseName.empty() ? probeName : std::string_view{info.baseName});
    }
}

auto ShiplyPollOptimizer::attachToShiply(const CloverNT::Plugin::PluginContext& ctx,
                                         const std::uintptr_t                   moduleBase,
                                         const std::size_t                      moduleSize,
                                         const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableShiplyPollThrottle) {
        return false;
    }

    const int iters   = std::clamp(100 / std::clamp(mConfig.shiplyPollSliceMs, 10, 100), 1, 10);
    const int sliceMs = 100 / iters;
    if (iters >= 10) {
        mDetail = "configured at native 10ms x 10 (no-op)";
        return false;
    }

    const auto resolved = ShiplyPollResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mDetail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().warn("[ShiplyPoll] {}", mDetail);
        return false;
    }
    if (!resolved->hasTargets()) {
        mDetail = std::format("no unique 10ms timer loop anchor in '{}' (safe no-op)", moduleName);
        return false;
    }

    constexpr std::uint32_t kOrigSliceNs = 10'000'000u;
    constexpr std::int64_t  kOrigGuard   = std::numeric_limits<std::int64_t>::max() - kOrigSliceNs;
    constexpr std::uint8_t  kOrigIters   = 10u;

    const auto newSliceNs = static_cast<std::uint32_t>(sliceMs) * 1'000'000u;
    const auto newGuard   = std::numeric_limits<std::int64_t>::max() - static_cast<std::int64_t>(newSliceNs);
    const auto newIters   = static_cast<std::uint8_t>(iters);

    const auto expGuard = toBytes(kOrigGuard);
    const auto expSlice = toBytes(kOrigSliceNs);
    const auto expIters = toBytes(kOrigIters);

    const auto repGuard = toBytes(newGuard);
    const auto repSlice = toBytes(newSliceNs);
    const auto repIters = toBytes(newIters);

    const auto curGuard = CloverNT::Memory::ReadBytes(moduleBase + resolved->guardImmRva, expGuard.size());
    const auto curSlice = CloverNT::Memory::ReadBytes(moduleBase + resolved->sliceImmRva, expSlice.size());
    const auto curIters = CloverNT::Memory::ReadBytes(moduleBase + resolved->iterImmRva, expIters.size());

    if (!curGuard || !curSlice || !curIters ||
        (*curGuard != expGuard && *curGuard != repGuard) ||
        (*curSlice != expSlice && *curSlice != repSlice) ||
        (*curIters != expIters && *curIters != repIters)) {
        mDetail = std::format("byte verification mismatch on '{}' (fail-closed)", moduleName);
        ctx.logger().warn("[ShiplyPoll] {}", mDetail);
        return false;
    }

    const CloverNT::Memory::ResourceOptions patchOpts{.owner = mOwner};
    std::vector<CloverNT::Memory::PatchHandle> pending;
    pending.reserve(3u);

    auto applyIfNeeded = [&](const std::uint32_t rva,
                             const std::vector<std::uint8_t>& cur,
                             const std::vector<std::uint8_t>& rep) -> bool {
        if (cur == rep) {
            return true;
        }
        auto h = CloverNT::Memory::CreatePatch(moduleBase + rva, rep, patchOpts);
        if (!h) {
            ctx.logger().warn("[ShiplyPoll] patch @ +{:#x} failed: {}", rva, h.error().message);
            return false;
        }
        pending.push_back(std::move(*h));
        return true;
    };

    if (!applyIfNeeded(resolved->guardImmRva, *curGuard, repGuard) ||
        !applyIfNeeded(resolved->sliceImmRva, *curSlice, repSlice) ||
        !applyIfNeeded(resolved->iterImmRva, *curIters, repIters)) {
        mDetail = "patch aborted (rolled back)";
        return false;
    }

    for (auto& h: pending) {
        mResources.push_back(hold(std::move(h)));
    }

    mEffectiveSliceMs    = sliceMs;
    mEffectiveIterations = iters;
    mDetail = std::format("active on '{}' ({}ms x {} = {}ms cadence, slice=+{:#x}, iter=+{:#x})",
                          moduleName,
                          sliceMs,
                          iters,
                          sliceMs * iters,
                          resolved->sliceImmRva,
                          resolved->iterImmRva);
    mAttached.store(true, std::memory_order_release);
    return true;
}

auto ShiplyPollOptimizer::attachToShiplyDll(const CloverNT::Plugin::PluginContext& ctx,
                                            const std::uintptr_t                   moduleBase,
                                            const std::size_t                      moduleSize,
                                            const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mThreadCapAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableShiplyPollThrottle || mConfig.shiplyMaxQueueThreads <= 0) {
        return false;
    }

    const auto resolved = ShiplyPollResolver::resolveShiplyThreadPoolLive(moduleBase, moduleSize);
    if (!resolved) {
        mThreadCapDetail = std::format("thread-cap resolve failed on '{}': {}", moduleName, resolved.error());
        ctx.logger().warn("[ShiplyPoll] {}", mThreadCapDetail);
        return false;
    }
    if (!resolved->hasTargets()) {
        mThreadCapDetail = std::format("no ResHubOperationQueue::ctor anchor on '{}' (safe no-op)", moduleName);
        return false;
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };
    auto h = CloverNT::Memory::Hook::Inline::CreateDirect<ResHubQueueCtorSig>(
            resolved->resHubQueueCtor, &directResHubQueueCtor, gOrigResHubQueueCtor, hookOpts);
    if (!h) {
        mThreadCapDetail = std::format("hook ResHubOperationQueue::ctor failed: {}", h.error().message);
        ctx.logger().warn("[ShiplyPoll] {}", mThreadCapDetail);
        return false;
    }

    mResources.push_back(hold(std::move(*h)));
    mThreadCapDetail = std::format("shiply.dll thread cap active (max={}, ctor=+{:#x})",
                                   mConfig.shiplyMaxQueueThreads,
                                   resolved->resHubQueueCtor - moduleBase);
    mThreadCapAttached.store(true, std::memory_order_release);
    return true;
}

auto ShiplyPollOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    std::string     summary = mDetail;
    if (mThreadCapAttached.load(std::memory_order_acquire)) {
        summary = std::format("{} | {}, savedThreads={}",
                              mDetail,
                              mThreadCapDetail,
                              gShiplyThreadsSaved.load(std::memory_order_relaxed));
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableShiplyPollThrottle,
            .active      = mAttached.load(std::memory_order_acquire) || mThreadCapAttached.load(std::memory_order_acquire),
            .summary     = std::move(summary),
    };
}

auto ShiplyPollOptimizer::shiplyPollStats() const -> ShiplyPollStats {
    std::lock_guard lock(mMutex);
    return ShiplyPollStats{
            .attached            = mAttached.load(std::memory_order_acquire),
            .effectiveSliceMs    = mEffectiveSliceMs,
            .effectiveIterations = mEffectiveIterations,
            .threadCapAttached   = mThreadCapAttached.load(std::memory_order_acquire),
            .maxQueueThreads     = mConfig.shiplyMaxQueueThreads,
            .threadsSaved        = gShiplyThreadsSaved.load(std::memory_order_relaxed),
            .detail              = mThreadCapDetail.empty() ? mDetail : std::format("{} | {}", mDetail, mThreadCapDetail),
    };
}

}
