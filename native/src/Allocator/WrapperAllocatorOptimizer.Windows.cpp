#include "CloverOptimize/Allocator/WrapperAllocatorOptimizer.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include <CloverNT/API/Memory/Hook.hpp>

#include <mimalloc.h>

#include "CloverOptimize/Allocator/MimallocBackend.hpp"
#include "CloverOptimize/Core/Platform.hpp"

namespace CloverOptimize::Allocator {
namespace {

    constexpr std::size_t kCrtMaxAllocSize   = std::numeric_limits<std::size_t>::max() - 0x1Fu;
    constexpr int         kHookPriority      = -1000;
    constexpr std::size_t kMaxCppDispatchers = 4u;

#if defined(_MSC_VER)
    #define CLOVER_OPT_NOINLINE __declspec(noinline)
#else
    #define CLOVER_OPT_NOINLINE __attribute__((noinline))
#endif

    using OpNewSig        = void*(std::size_t);
    using OpNewNothrowSig = void*(std::size_t, const void*);
    using OpDeleteSig     = void(void*);

    using MallocBaseSig  = void*(std::size_t);
    using CallocBaseSig  = void*(std::size_t, std::size_t);
    using FreeBaseSig    = void(void*);
    using ReallocBaseSig = void*(void*, std::size_t);
    using ExpandBaseSig  = void*(void*, std::size_t);
    using MsizeBaseSig   = std::size_t(const void*);

    std::array<std::atomic<OpDeleteSig*>, kMaxCppDispatchers> gOrigOpDelete{};
    std::array<std::atomic<OpNewSig*>, kMaxCppDispatchers>    gOrigOpNew{};

    std::atomic<FreeBaseSig*>    gOrigFreeBase{nullptr};
    std::atomic<ReallocBaseSig*> gOrigReallocBase{nullptr};
    std::atomic<MsizeBaseSig*>   gOrigMsizeBase{nullptr};
    std::atomic<ExpandBaseSig*>  gOrigExpandBase{nullptr};
    std::atomic<MallocBaseSig*>  gOrigMallocBase{nullptr};
    std::atomic<CallocBaseSig*>  gOrigCallocBase{nullptr};

    CLOVER_OPT_NOINLINE auto signalCrtEnomem() noexcept -> void* {

        if (auto* fn = gOrigMallocBase.load(std::memory_order_acquire); fn != nullptr) {
            return fn(kCrtMaxAllocSize + 1u);
        }
        return nullptr;
    }

    CLOVER_OPT_NOINLINE auto miAllocRetrySlow(const std::size_t allocSize) noexcept -> void* {
        mi_collect(true);
        return mi_malloc(allocSize);
    }

    CLOVER_OPT_NOINLINE auto opNewSlowPath(const std::size_t size, OpNewSig* const orig) -> void* {
        const std::size_t allocSize = size == 0 ? 1u : size;
        if (void* ptr = miAllocRetrySlow(allocSize); ptr != nullptr) {
            return ptr;
        }

        return orig != nullptr ? orig(size) : nullptr;
    }

    CLOVER_OPT_NOINLINE void opDeleteForeignSlow(void* const ptr, OpDeleteSig* const orig) noexcept {
        if (orig != nullptr) {
            orig(ptr);
        }
    }

    template <std::size_t Idx>
    void directOpDelete(void* const ptr) noexcept {
        if (ptr == nullptr) [[unlikely]] {
            return;
        }

        if (mi_cfree(ptr)) [[likely]] {
            return;
        }
        opDeleteForeignSlow(ptr, gOrigOpDelete[Idx].load(std::memory_order_acquire));
    }

    template <std::size_t Idx>
    auto directOpNew(const std::size_t size) -> void* {
        const std::size_t allocSize = size == 0 ? 1u : size;
        if (void* ptr = mi_malloc(allocSize); ptr != nullptr) [[likely]] {
            return ptr;
        }
        return opNewSlowPath(size, gOrigOpNew[Idx].load(std::memory_order_acquire));
    }

    auto directOpNewNothrow(const std::size_t size, const void*  ) noexcept -> void* {
        const std::size_t allocSize = size == 0 ? 1u : size;
        if (void* ptr = mi_malloc(allocSize); ptr != nullptr) [[likely]] {
            return ptr;
        }
        return miAllocRetrySlow(allocSize);
    }

    CLOVER_OPT_NOINLINE void freeBaseForeignSlow(void* const ptr) noexcept {
        if (auto* const orig = gOrigFreeBase.load(std::memory_order_acquire); orig != nullptr) {
            orig(ptr);
        }
    }

    void directFreeBase(void* const ptr) noexcept {
        if (ptr == nullptr) [[unlikely]] {
            return;
        }
        if (mi_cfree(ptr)) [[likely]] {
            return;
        }
        freeBaseForeignSlow(ptr);
    }

    CLOVER_OPT_NOINLINE auto mallocBaseSlow(const std::size_t size) noexcept -> void* {
        if (size <= kCrtMaxAllocSize) {
            if (void* ptr = miAllocRetrySlow(size == 0 ? 1u : size); ptr != nullptr) {
                return ptr;
            }
        }
        if (auto* const orig = gOrigMallocBase.load(std::memory_order_acquire); orig != nullptr) {
            return orig(size);
        }
        return nullptr;
    }

    auto directMallocBase(const std::size_t size) noexcept -> void* {
        if (size > kCrtMaxAllocSize) [[unlikely]] {
            return mallocBaseSlow(size);
        }
        const std::size_t allocSize = size == 0 ? 1u : size;
        if (void* ptr = mi_malloc(allocSize); ptr != nullptr) [[likely]] {
            return ptr;
        }
        return mallocBaseSlow(size);
    }

    CLOVER_OPT_NOINLINE auto callocBaseSlow(const std::size_t count, const std::size_t size) noexcept -> void* {
        if (count == 0 || kCrtMaxAllocSize / count >= size) {
            const std::size_t total = count * size;
            const std::size_t alloc = total == 0 ? 1u : total;
            mi_collect(true);
            if (void* ptr = mi_calloc(1u, alloc); ptr != nullptr) {
                return ptr;
            }
        }
        if (auto* const orig = gOrigCallocBase.load(std::memory_order_acquire); orig != nullptr) {
            return orig(count, size);
        }
        return nullptr;
    }

    auto directCallocBase(const std::size_t count, const std::size_t size) noexcept -> void* {
        if (count != 0 && kCrtMaxAllocSize / count < size) [[unlikely]] {
            return callocBaseSlow(count, size);
        }
        const std::size_t total = count * size;
        const std::size_t alloc = total == 0 ? 1u : total;
        if (void* ptr = mi_calloc(1u, alloc); ptr != nullptr) [[likely]] {
            return ptr;
        }
        return callocBaseSlow(count, size);
    }

    auto directReallocBase(void* const ptr, const std::size_t size) noexcept -> void* {
        if (ptr == nullptr) [[unlikely]] {
            if (size > kCrtMaxAllocSize) [[unlikely]] {
                return signalCrtEnomem();
            }
            const std::size_t allocSize = size == 0 ? 1u : size;
            if (void* p = mi_malloc(allocSize); p != nullptr) [[likely]] {
                return p;
            }
            if (void* p = miAllocRetrySlow(allocSize); p != nullptr) {
                return p;
            }
            if (auto* const orig = gOrigReallocBase.load(std::memory_order_acquire); orig != nullptr) {
                return orig(nullptr, size);
            }
            return nullptr;
        }
        if (size == 0) [[unlikely]] {
            if (!mi_cfree(ptr)) {
                if (auto* const orig = gOrigReallocBase.load(std::memory_order_acquire); orig != nullptr) {
                    return orig(ptr, 0);
                }
            }
            return nullptr;
        }
        if (size > kCrtMaxAllocSize) [[unlikely]] {
            return signalCrtEnomem();
        }
        if (mi_any_heap_contains(ptr)) [[likely]] {
            if (void* next = mi_realloc(ptr, size); next != nullptr) [[likely]] {
                return next;
            }
            mi_collect(true);
            if (void* next = mi_realloc(ptr, size); next != nullptr) {
                return next;
            }
            return signalCrtEnomem();
        }

        if (auto* const orig = gOrigReallocBase.load(std::memory_order_acquire); orig != nullptr) {
            return orig(ptr, size);
        }
        return nullptr;
    }

    auto directMsizeBase(const void* const ptr) noexcept -> std::size_t {
        if (ptr != nullptr && mi_any_heap_contains(ptr)) [[likely]] {
            return mi_usable_size(ptr);
        }
        if (auto* const orig = gOrigMsizeBase.load(std::memory_order_acquire); orig != nullptr) {
            return orig(ptr);
        }
        return 0u;
    }

    auto directExpandBase(void* const ptr, const std::size_t size) noexcept -> void* {
        if (ptr == nullptr) [[unlikely]] {
            if (auto* const orig = gOrigExpandBase.load(std::memory_order_acquire); orig != nullptr) {
                return orig(nullptr, size);
            }
            return nullptr;
        }
        if (mi_any_heap_contains(ptr)) [[likely]] {
            if (size > kCrtMaxAllocSize) [[unlikely]] {
                return signalCrtEnomem();
            }
            return mi_expand(ptr, size == 0 ? 1u : size);
        }
        if (auto* const orig = gOrigExpandBase.load(std::memory_order_acquire); orig != nullptr) {
            return orig(ptr, size);
        }
        return nullptr;
    }

    [[nodiscard]] auto opDeleteDetourForIndex(const std::size_t idx) noexcept -> OpDeleteSig* {
        switch (idx) {
        case 0:
            return &directOpDelete<0>;
        case 1:
            return &directOpDelete<1>;
        case 2:
            return &directOpDelete<2>;
        case 3:
            return &directOpDelete<3>;
        default:
            return nullptr;
        }
    }

    [[nodiscard]] auto opNewDetourForIndex(const std::size_t idx) noexcept -> OpNewSig* {
        switch (idx) {
        case 0:
            return &directOpNew<0>;
        case 1:
            return &directOpNew<1>;
        case 2:
            return &directOpNew<2>;
        case 3:
            return &directOpNew<3>;
        default:
            return nullptr;
        }
    }

#undef CLOVER_OPT_NOINLINE

}

auto WrapperAllocatorOptimizer::attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                                                const std::uintptr_t                   moduleBase,
                                                const std::size_t                      moduleSize,
                                                const std::string_view                 moduleName,
                                                const std::string_view  ) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableWrapperAllocator) {
        return false;
    }

    const auto resolved = WrapperResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mSummary.detail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().error("[WrapperAllocator] {}", mSummary.detail);
        return false;
    }

    const auto& targets = *resolved;

    if (mConfig.verboseLogging) {
        if (targets.hasCompleteCrtTargets()) {
        }
    }

    if (!Core::Platform::pinSelfModule()) {
        ctx.logger().warn("[WrapperAllocator] failed to pin self module; proceeding with non-unloadable plugin");
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    std::size_t cppHooks = 0;
    std::size_t crtHooks = 0;

    if (mConfig.replaceCppAllocator && targets.hasCompleteCppTargets()) {
        bool                        allDeletesOk = true;
        std::vector<ResourceHandle> pendingDeletes;
        pendingDeletes.reserve(targets.opDelete.size());

        for (std::size_t i = 0; i < targets.opDelete.size(); ++i) {
            if (auto* const detour = opDeleteDetourForIndex(i); detour != nullptr) {
                auto hook = CloverNT::Memory::Hook::Inline::CreateDirect<OpDeleteSig>(
                        targets.opDelete[i], detour, gOrigOpDelete[i], hookOpts);
                if (!hook) {
                    ctx.logger().error("[WrapperAllocator] failed to hook operator delete[{}] @ {:#x}: {}",
                                       i,
                                       targets.opDelete[i],
                                       hook.error().message);
                    allDeletesOk = false;
                    break;
                }
                pendingDeletes.push_back(hold(std::move(*hook)));
            } else {
                auto hook = CloverNT::Memory::Hook::Inline::Create<OpDeleteSig>(
                        targets.opDelete[i],
                        [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteSig>& original, void* const ptr) noexcept {
                            if (ptr == nullptr) [[unlikely]] {
                                return;
                            }
                            if (mi_cfree(ptr)) [[likely]] {
                                return;
                            }
                            original(ptr);
                        },
                        hookOpts);
                if (!hook) {
                    ctx.logger().error("[WrapperAllocator] failed to hook operator delete[{}] @ {:#x}: {}",
                                       i,
                                       targets.opDelete[i],
                                       hook.error().message);
                    allDeletesOk = false;
                    break;
                }
                pendingDeletes.push_back(hold(std::move(*hook)));
            }
        }

        if (!allDeletesOk) {
            pendingDeletes.clear();
        } else {
            cppHooks += pendingDeletes.size();
            for (auto& h: pendingDeletes) {
                mResources.push_back(std::move(h));
            }

            for (std::size_t i = 0; i < targets.opNew.size(); ++i) {
                if (auto* const detour = opNewDetourForIndex(i); detour != nullptr) {
                    auto hook = CloverNT::Memory::Hook::Inline::CreateDirect<OpNewSig>(
                            targets.opNew[i], detour, gOrigOpNew[i], hookOpts);
                    if (hook) {
                        mResources.push_back(hold(std::move(*hook)));
                        ++cppHooks;
                    } else {
                        ctx.logger().error("[WrapperAllocator] failed to hook operator new[{}] @ {:#x}: {}",
                                           i,
                                           targets.opNew[i],
                                           hook.error().message);
                    }
                } else {
                    auto hook = CloverNT::Memory::Hook::Inline::Create<OpNewSig>(
                            targets.opNew[i],
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewSig>& original,
                               const std::size_t                                   size) -> void* {
                                const std::size_t allocSize = size == 0 ? 1u : size;
                                if (void* ptr = mi_malloc(allocSize); ptr != nullptr) [[likely]] {
                                    return ptr;
                                }
                                if (void* ptr = miAllocRetrySlow(allocSize); ptr != nullptr) {
                                    return ptr;
                                }
                                return original(size);
                            },
                            hookOpts);
                    if (hook) {
                        mResources.push_back(hold(std::move(*hook)));
                        ++cppHooks;
                    } else {
                        ctx.logger().error("[WrapperAllocator] failed to hook operator new[{}] @ {:#x}: {}",
                                           i,
                                           targets.opNew[i],
                                           hook.error().message);
                    }
                }
            }

            for (std::size_t i = 0; i < targets.opNewNothrow.size(); ++i) {
                auto hook = CloverNT::Memory::Hook::Inline::CreateDirect<OpNewNothrowSig>(
                        targets.opNewNothrow[i], &directOpNewNothrow, hookOpts);
                if (hook) {
                    mResources.push_back(hold(std::move(*hook)));
                    ++cppHooks;
                } else {
                    ctx.logger().warn("[WrapperAllocator] failed to hook operator new(nothrow)[{}] @ {:#x}: {}",
                                      i,
                                      targets.opNewNothrow[i],
                                      hook.error().message);
                }
            }
        }
    }

    if (mConfig.replaceCrtAllocator && targets.hasCompleteCrtTargets()) {
        auto hFree = CloverNT::Memory::Hook::Inline::CreateDirect<FreeBaseSig>(
                targets.freeBase, &directFreeBase, gOrigFreeBase, hookOpts);
        auto hRealloc = CloverNT::Memory::Hook::Inline::CreateDirect<ReallocBaseSig>(
                targets.reallocBase, &directReallocBase, gOrigReallocBase, hookOpts);

        CloverNT::Expected<CloverNT::Memory::Hook::DirectHandle<MsizeBaseSig>> hMsize =
                CloverNT::Memory::Hook::DirectHandle<MsizeBaseSig>{};
        if (targets.msizeBase != 0) {
            hMsize = CloverNT::Memory::Hook::Inline::CreateDirect<MsizeBaseSig>(
                    targets.msizeBase, &directMsizeBase, gOrigMsizeBase, hookOpts);
        }

        CloverNT::Expected<CloverNT::Memory::Hook::DirectHandle<ExpandBaseSig>> hExpand =
                CloverNT::Memory::Hook::DirectHandle<ExpandBaseSig>{};
        if (targets.expandBase != 0) {
            hExpand = CloverNT::Memory::Hook::Inline::CreateDirect<ExpandBaseSig>(
                    targets.expandBase, &directExpandBase, gOrigExpandBase, hookOpts);
        }

        const bool msizeOk  = targets.msizeBase == 0 || static_cast<bool>(hMsize);
        const bool expandOk = targets.expandBase == 0 || static_cast<bool>(hExpand);

        if (hFree && hRealloc && msizeOk && expandOk) {
            mResources.push_back(hold(std::move(*hFree)));
            mResources.push_back(hold(std::move(*hRealloc)));
            crtHooks += 2;
            if (targets.msizeBase != 0) {
                mResources.push_back(hold(std::move(*hMsize)));
                ++crtHooks;
            }
            if (targets.expandBase != 0) {
                mResources.push_back(hold(std::move(*hExpand)));
                ++crtHooks;
            }

            auto hMalloc = CloverNT::Memory::Hook::Inline::CreateDirect<MallocBaseSig>(
                    targets.mallocBase, &directMallocBase, gOrigMallocBase, hookOpts);
            if (hMalloc) {
                mResources.push_back(hold(std::move(*hMalloc)));
                ++crtHooks;
            } else {
                ctx.logger().error("[WrapperAllocator] failed to hook _malloc_base @ {:#x}: {}",
                                   targets.mallocBase,
                                   hMalloc.error().message);
            }

            auto hCalloc = CloverNT::Memory::Hook::Inline::CreateDirect<CallocBaseSig>(
                    targets.callocBase, &directCallocBase, gOrigCallocBase, hookOpts);
            if (hCalloc) {
                mResources.push_back(hold(std::move(*hCalloc)));
                ++crtHooks;
            } else {
                ctx.logger().error("[WrapperAllocator] failed to hook _calloc_base @ {:#x}: {}",
                                   targets.callocBase,
                                   hCalloc.error().message);
            }
        } else {
            ctx.logger().error("[WrapperAllocator] aborting CRT heap replacement because consumer hooks failed "
                               "(free={}, realloc={}, msize={}, expand={})",
                               static_cast<bool>(hFree),
                               static_cast<bool>(hRealloc),
                               msizeOk,
                               expandOk);
        }
    } else if (mConfig.replaceCrtAllocator) {
        ctx.logger().warn("[WrapperAllocator] static UCRT heap primitives incomplete; skipping CRT heap replacement");
    }

    mSummary.attached              = (cppHooks + crtHooks) > 0;
    mSummary.wrapperBase           = moduleBase;
    mSummary.wrapperSize           = moduleSize;
    mSummary.cppHooksInstalled     = cppHooks;
    mSummary.crtHooksInstalled     = crtHooks;
    mSummary.secondarySlotsPatched = 0;
    mSummary.tlsCallbackCount      = targets.tlsCallbackCount;
    mSummary.detail                = std::format(
            "active on {} (mimalloc v{}, direct inline hooks: C++={}, CRT={}, pinned=true)",
            moduleName,
            MimallocBackend::version(),
            cppHooks,
            crtHooks);

    if (mSummary.attached) {
        for (auto& res: mResources) {
            if (res) {
                res->pin();
            }
        }
    }

    mAttached.store(mSummary.attached, std::memory_order_release);

    if (!mSummary.attached) {
        ctx.logger().error("[WrapperAllocator] no hooks installed for {}", moduleName);
    }
    return mSummary.attached;
}

}
