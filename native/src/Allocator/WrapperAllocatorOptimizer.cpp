#include "CloverOptimize/Allocator/WrapperAllocatorOptimizer.hpp"

#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Allocator/MimallocBackend.hpp"
#include "CloverOptimize/Core/Platform.hpp"

namespace CloverOptimize::Allocator {

auto WrapperAllocatorOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                           const Core::OptimizeConfig&                    cfg,
                                           const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }

    if (!cfg.enableWrapperAllocator) {
        std::lock_guard lock(mMutex);
        mSummary.detail = "disabled by config";
        return {};
    }

    MimallocBackend::initialize(MimallocOptions{
            .purgeDelayMs       = cfg.mimallocPurgeDelayMs,
            .purgeDecommits     = cfg.mimallocPurgeDecommits,
            .eagerCommit        = cfg.mimallocEagerCommit,
            .pageCommitOnDemand = cfg.mimallocPageCommitOnDemand,
            .pageReclaimOnFree  = cfg.mimallocPageReclaimOnFree,
            .pageFullRetain     = cfg.mimallocPageFullRetain,
            .arenaPurgeMult     = cfg.mimallocArenaPurgeMult,
            .genericCollect     = cfg.mimallocGenericCollect,
            .verbose            = cfg.verboseLogging,
    });

    if (const auto mod = CloverNT::Memory::FindModule("wrapper.node")) {
        (void) attachToWrapper(ctx, mod->base(), mod->size(), "wrapper.node", mod->name());
    } else if (const auto armMod = CloverNT::Memory::FindModule("wrapper-arm64.node")) {
        (void) attachToWrapper(ctx, armMod->base(), armMod->size(), "wrapper-arm64.node", armMod->name());
    } else {
        std::lock_guard lock(mMutex);
        mSummary.detail = "waiting for wrapper.node load";
    }

    return {};
}

void WrapperAllocatorOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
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
                           info.baseName.empty() ? probeName : std::string_view{info.baseName},
                           info.fullPath);
}

auto WrapperAllocatorOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableWrapperAllocator,
            .active      = mSummary.attached,
            .summary     = mSummary.detail,
    };
}

void WrapperAllocatorOptimizer::trimMemory(const bool force) {
    if (!mAttached.load(std::memory_order_acquire)) {
        return;
    }
    MimallocBackend::collect(force);
}

auto WrapperAllocatorOptimizer::hookSummary() const -> AllocatorHookSummary {
    std::lock_guard lock(mMutex);
    return mSummary;
}

}
