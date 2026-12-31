#include "CloverOptimize/Logger/LoggerOptimizer.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Logger/LoggerResolver.hpp"

namespace CloverOptimize::Logger {
namespace {

    constexpr int kHookPriority = -400;

    using XloggerLevelSig             = int();
    using SendLogNapiSig              = void*(void*, void*);
    using NotifyMemberInfoToStringSig = void*(void*, const void*);
    using NapiGetCbInfoFn             = int (*)(void*, void*, std::size_t*, void**, void**, void**);
    using NapiGetValueInt32Fn         = int (*)(void*, void*, std::int32_t*);

    struct GlobalLoggerState {
        std::atomic<XloggerLevelSig*>             origXloggerLevel{nullptr};
        std::atomic<SendLogNapiSig*>              origSendLog{nullptr};
        std::atomic<NotifyMemberInfoToStringSig*> origNotifyMemberInfoToString{nullptr};
        std::atomic<std::int32_t>                 minLevel{3};
        std::atomic<bool>                         sendLogThrottleEnabled{true};
        std::atomic<bool>                         sendLogHooked{false};
        std::atomic<bool>                         notifyMemberInfoSkipEnabled{true};
        std::atomic<bool>                         notifyMemberInfoHooked{false};
        std::atomic<NapiGetCbInfoFn>              napiGetCbInfo{nullptr};
        std::atomic<NapiGetValueInt32Fn>          napiGetValueInt32{nullptr};
        std::atomic<std::uint64_t>                queriesIntercepted{0};
        std::atomic<std::uint64_t>                sendLogShortCircuits{0};
        std::atomic<std::uint64_t>                notifyMemberInfoSkips{0};
    };

    GlobalLoggerState& state() noexcept {
        static GlobalLoggerState gState;
        return gState;
    }

    auto directXloggerLevel() noexcept -> int {
        auto&       st    = state();
        auto* const orig  = st.origXloggerLevel.load(std::memory_order_acquire);
        const int   origL = orig != nullptr ? orig() : 0;
        const int   minL  = st.minLevel.load(std::memory_order_relaxed);
        if (minL > origL) {
            st.queriesIntercepted.fetch_add(1u, std::memory_order_relaxed);
            return minL;
        }
        return origL;
    }

    auto directSendLog(void* const env, void* const info) noexcept -> void* {
        auto& st = state();
        if (st.sendLogThrottleEnabled.load(std::memory_order_relaxed)) {
            const auto getCb  = st.napiGetCbInfo.load(std::memory_order_acquire);
            const auto getI32 = st.napiGetValueInt32.load(std::memory_order_acquire);
            if (getCb != nullptr && getI32 != nullptr) {
                std::size_t argc = 3u;
                void*       argv[3]{};
                if (getCb(env, info, &argc, argv, nullptr, nullptr) == 0 && argc == 3u) {
                    std::int32_t level = 0;
                    if (getI32(env, argv[0], &level) == 0 && level < st.minLevel.load(std::memory_order_relaxed)) {

                        st.sendLogShortCircuits.fetch_add(1u, std::memory_order_relaxed);
                        return nullptr;
                    }
                }
            }
        }
        if (auto* const orig = st.origSendLog.load(std::memory_order_acquire); orig != nullptr) {
            return orig(env, info);
        }
        return nullptr;
    }

    auto directNotifyMemberInfoToString(void* const outStr, const void* const memberInfo) noexcept -> void* {
        auto& st = state();
        if (outStr != nullptr && st.notifyMemberInfoSkipEnabled.load(std::memory_order_relaxed) &&
            st.minLevel.load(std::memory_order_relaxed) > 1) {

            std::memset(outStr, 0, 24u);
            st.notifyMemberInfoSkips.fetch_add(1u, std::memory_order_relaxed);
            return outStr;
        }
        if (auto* const orig = st.origNotifyMemberInfoToString.load(std::memory_order_acquire); orig != nullptr) {
            return orig(outStr, memberInfo);
        }
        if (outStr != nullptr) {
            std::memset(outStr, 0, 24u);
        }
        return outStr;
    }

    [[nodiscard]] constexpr auto levelName(const std::int32_t level) noexcept -> std::string_view {
        switch (level) {
        case 0:
            return "VERBOSE";
        case 1:
            return "DEBUG";
        case 2:
            return "INFO";
        case 3:
            return "WARN";
        case 4:
            return "ERROR";
        case 5:
            return "FATAL";
        default:
            return "NONE";
        }
    }

}

auto LoggerOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                 const Core::OptimizeConfig&                    cfg,
                                 const std::weak_ptr<CloverNT::Plugin::Plugin>& owner) -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }
    state().minLevel.store(cfg.wrapperMinLogLevel, std::memory_order_release);
    state().sendLogThrottleEnabled.store(cfg.enableJsSendLogThrottle, std::memory_order_release);
    state().notifyMemberInfoSkipEnabled.store(cfg.enableNotifyMemberInfoLogSkip, std::memory_order_release);

    if (!cfg.enableLoggerThrottle) {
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

void LoggerOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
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

auto LoggerOptimizer::attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                                      const std::uintptr_t                   moduleBase,
                                      const std::size_t                      moduleSize,
                                      const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableLoggerThrottle) {
        return false;
    }

    const auto resolved = LoggerResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mDetail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().warn("[XLoggerThrottle] {}", mDetail);
        return false;
    }

    if (!resolved->hasTarget()) {
        mDetail = std::format("no unique XLogger anchor in '{}' (safe no-op)", moduleName);
        return false;
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    bool anyHooked = false;

    if (resolved->xloggerLevel != 0) {
        auto hook = CloverNT::Memory::Hook::Inline::CreateDirect<XloggerLevelSig>(
                resolved->xloggerLevel, &directXloggerLevel, state().origXloggerLevel, hookOpts);
        if (hook) {
            mResources.push_back(hold(std::move(*hook)));
            anyHooked = true;
        } else {
            ctx.logger().error("[XLoggerThrottle] failed to hook xlogger_Level @ {:#x}: {}",
                               resolved->xloggerLevel,
                               hook.error().message);
        }
    }

    bool sendLogHooked = false;
    if (mConfig.enableJsSendLogThrottle && resolved->hasSendLogTarget()) {
        const auto cbInfoFn = *reinterpret_cast<const NapiGetCbInfoFn*>(resolved->napiGetCbInfoSlot);
        const auto valI32Fn = *reinterpret_cast<const NapiGetValueInt32Fn*>(resolved->napiGetValueInt32Slot);
        if (cbInfoFn != nullptr && valI32Fn != nullptr) {
            state().napiGetCbInfo.store(cbInfoFn, std::memory_order_release);
            state().napiGetValueInt32.store(valI32Fn, std::memory_order_release);

            auto slHook = CloverNT::Memory::Hook::Inline::CreateDirect<SendLogNapiSig>(
                    resolved->sendLog, &directSendLog, state().origSendLog, hookOpts);
            if (slHook) {
                mResources.push_back(hold(std::move(*slHook)));
                sendLogHooked = true;
                anyHooked     = true;
                state().sendLogHooked.store(true, std::memory_order_release);
            } else {
                ctx.logger().warn("[XLoggerThrottle] failed to hook sendLog @ {:#x}: {}",
                                  resolved->sendLog,
                                  slHook.error().message);
            }
        }
    }

    bool notifyHooked = false;
    if (mConfig.enableNotifyMemberInfoLogSkip && resolved->notifyMemberInfoToString != 0) {
        auto nHook = CloverNT::Memory::Hook::Inline::CreateDirect<NotifyMemberInfoToStringSig>(
                resolved->notifyMemberInfoToString,
                &directNotifyMemberInfoToString,
                state().origNotifyMemberInfoToString,
                hookOpts);
        if (nHook) {
            mResources.push_back(hold(std::move(*nHook)));
            notifyHooked = true;
            anyHooked    = true;
            state().notifyMemberInfoHooked.store(true, std::memory_order_release);
        } else {
            ctx.logger().warn("[XLoggerThrottle] failed to hook NotifyMemberInfo::ToString @ {:#x}: {}",
                              resolved->notifyMemberInfoToString,
                              nHook.error().message);
        }
    }

    if (!anyHooked) {
        mDetail = "all logger inline hooks failed";
        return false;
    }

    mDetail = std::format(
            "active on '{}' (direct, minLevel={} [{}], xlogger_Level={:#x}, sendLog={:#x} [{}], memberLogSkip={:#x} [{}])",
            moduleName,
            mConfig.wrapperMinLogLevel,
            levelName(mConfig.wrapperMinLogLevel),
            resolved->xloggerLevel,
            resolved->sendLog,
            sendLogHooked ? "hooked" : "off",
            resolved->notifyMemberInfoToString,
            notifyHooked ? "hooked" : "off");
    mAttached.store(true, std::memory_order_release);
    return true;
}

auto LoggerOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    const auto&     st      = state();
    const auto      minL    = st.minLevel.load(std::memory_order_relaxed);
    std::string     summary = mDetail;
    if (mAttached.load(std::memory_order_acquire)) {
        summary = std::format("minLevel={} [{}] | xlogChecks={}, jsSendLogDrops={}, memberToStrSkips={}",
                              minL,
                              levelName(minL),
                              st.queriesIntercepted.load(std::memory_order_relaxed),
                              st.sendLogShortCircuits.load(std::memory_order_relaxed),
                              st.notifyMemberInfoSkips.load(std::memory_order_relaxed));
    }
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableLoggerThrottle,
            .active      = mAttached.load(std::memory_order_acquire),
            .summary     = std::move(summary),
    };
}

void LoggerOptimizer::setMinLevel(const std::int32_t level) noexcept {
    state().minLevel.store(std::clamp(level, 0, 6), std::memory_order_release);
}

auto LoggerOptimizer::loggerStats() const -> LoggerOptimizerStats {
    std::lock_guard      lock(mMutex);
    const auto&          st = state();
    LoggerOptimizerStats out{};
    out.attached               = mAttached.load(std::memory_order_acquire);
    out.sendLogHooked          = st.sendLogHooked.load(std::memory_order_acquire);
    out.notifyMemberInfoHooked = st.notifyMemberInfoHooked.load(std::memory_order_acquire);
    out.minLevel               = st.minLevel.load(std::memory_order_relaxed);
    out.queriesIntercepted     = st.queriesIntercepted.load(std::memory_order_relaxed);
    out.sendLogShortCircuits   = st.sendLogShortCircuits.load(std::memory_order_relaxed);
    out.notifyMemberInfoSkips  = st.notifyMemberInfoSkips.load(std::memory_order_relaxed);
    out.detail                 = mDetail;
    return out;
}

}
