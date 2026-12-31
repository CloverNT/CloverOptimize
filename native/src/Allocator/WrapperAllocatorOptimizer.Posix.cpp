#include "CloverOptimize/Allocator/WrapperAllocatorOptimizer.hpp"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include <mimalloc.h>

#include "CloverOptimize/Allocator/MimallocBackend.hpp"
#include "CloverOptimize/Allocator/PosixBindingScanner.hpp"
#include "CloverOptimize/Core/Platform.hpp"

namespace CloverOptimize::Allocator {
namespace {

    constexpr int kHookPriority = -1000;

#if defined(CloverNT_SYSTEM_MACOS)
    constexpr std::string_view kCImportModule   = "libSystem.B.dylib";
    constexpr std::string_view kCppImportModule = "libc++.1.dylib";
#else

    constexpr std::string_view kCImportModule   = "libc.so.6";
    constexpr std::string_view kCppImportModule = "libstdc++.so.6";
#endif

    using FreeSig          = void(void*);
    using FreeSizedSig     = void(void*, std::size_t);
    using ReallocSig       = void*(void*, std::size_t);
    using ReallocArraySig  = void*(void*, std::size_t, std::size_t);
    using MallocSig        = void*(std::size_t);
    using CallocSig        = void*(std::size_t, std::size_t);
    using PosixMemalignSig = int(void**, std::size_t, std::size_t);
    using AlignedAllocSig  = void*(std::size_t, std::size_t);
    using MallocSizeSig    = std::size_t(const void*);
    using MallocUsableSig  = std::size_t(void*);

    using OpNewSig                = void*(std::size_t);
    using OpNewNothrowSig         = void*(std::size_t, const void*);
    using OpNewAlignedSig         = void*(std::size_t, std::align_val_t);
    using OpNewAlignedNothrowSig  = void*(std::size_t, std::align_val_t, const void*);
    using OpDeleteSig             = void(void*);
    using OpDeleteSizedSig        = void(void*, std::size_t);
    using OpDeleteAlignedSig      = void(void*, std::align_val_t);
    using OpDeleteSizedAlignedSig = void(void*, std::size_t, std::align_val_t);
    using OpDeleteNothrowSig      = void(void*, const void*);
    using OpDeleteAlignNothrowSig = void(void*, std::align_val_t, const void*);

    std::atomic<OpDeleteSig*> gOrigDel{nullptr};
    std::atomic<OpDeleteSig*> gOrigDelArr{nullptr};
    std::atomic<OpNewSig*>    gOrigNew{nullptr};
    std::atomic<OpNewSig*>    gOrigNewArr{nullptr};
    std::atomic<FreeSig*>     gOrigFree{nullptr};
    std::atomic<MallocSig*>   gOrigMalloc{nullptr};

    void directDel(void* const ptr) noexcept {
        if (ptr == nullptr) [[unlikely]] {
            return;
        }
        if (mi_cfree(ptr)) [[likely]] {
            return;
        }
        if (auto* const orig = gOrigDel.load(std::memory_order_acquire); orig != nullptr) {
            orig(ptr);
        }
    }

    void directDelArr(void* const ptr) noexcept {
        if (ptr == nullptr) [[unlikely]] {
            return;
        }
        if (mi_cfree(ptr)) [[likely]] {
            return;
        }
        if (auto* const orig = gOrigDelArr.load(std::memory_order_acquire); orig != nullptr) {
            orig(ptr);
        }
    }

    auto directNew(const std::size_t size) -> void* {
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) [[likely]] {
            return p;
        }
        mi_collect(true);
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) {
            return p;
        }
        if (auto* const orig = gOrigNew.load(std::memory_order_acquire); orig != nullptr) {
            return orig(size);
        }
        return nullptr;
    }

    auto directNewArr(const std::size_t size) -> void* {
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) [[likely]] {
            return p;
        }
        mi_collect(true);
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) {
            return p;
        }
        if (auto* const orig = gOrigNewArr.load(std::memory_order_acquire); orig != nullptr) {
            return orig(size);
        }
        return nullptr;
    }

    void directFree(void* const ptr) noexcept {
        if (ptr == nullptr) [[unlikely]] {
            return;
        }
        if (mi_cfree(ptr)) [[likely]] {
            return;
        }
        if (auto* const orig = gOrigFree.load(std::memory_order_acquire); orig != nullptr) {
            orig(ptr);
        }
    }

    auto directMalloc(const std::size_t size) noexcept -> void* {
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) [[likely]] {
            return p;
        }
        mi_collect(true);
        if (void* p = mi_malloc(size == 0 ? 1u : size); p != nullptr) {
            return p;
        }
        if (auto* const orig = gOrigMalloc.load(std::memory_order_acquire); orig != nullptr) {
            return orig(size);
        }
        return nullptr;
    }

    [[nodiscard]] auto isImportNotFound(const CloverNT::Error& err) noexcept -> bool {
        return err.code == static_cast<std::int32_t>(CloverNT::Memory::ErrorCode::ImportNotFound);
    }

    [[nodiscard]] auto isPowerOfTwo(const std::size_t value) noexcept -> bool {
        return value != 0 && (value & (value - 1u)) == 0;
    }

    [[nodiscard]] auto miAllocRetry(const std::size_t size) noexcept -> void* {
        const std::size_t allocSize = size == 0 ? 1u : size;
        void*             ptr       = mi_malloc(allocSize);
        if (ptr != nullptr) [[likely]] {
            return ptr;
        }
        mi_collect(true);
        return mi_malloc(allocSize);
    }

    [[nodiscard]] auto miAllocAlignedRetry(const std::size_t size, const std::size_t alignment) noexcept -> void* {
        const std::size_t allocSize = size == 0 ? 1u : size;
        void*             ptr       = mi_malloc_aligned(allocSize, alignment);
        if (ptr != nullptr) [[likely]] {
            return ptr;
        }
        mi_collect(true);
        return mi_malloc_aligned(allocSize, alignment);
    }

    [[nodiscard]] auto miCallocRetry(const std::size_t count, const std::size_t size) noexcept -> void* {
        const std::size_t total = count * size;
        const std::size_t alloc = total == 0 ? 1u : total;
        void*             ptr   = mi_calloc(1u, alloc);
        if (ptr != nullptr) [[likely]] {
            return ptr;
        }
        mi_collect(true);
        return mi_calloc(1u, alloc);
    }

    [[nodiscard]] auto pointerBytes(const CloverNT::Memory::Address value) -> std::vector<std::uint8_t> {
        std::vector<std::uint8_t> bytes(sizeof(value));
        std::memcpy(bytes.data(), &value, sizeof(value));
        return bytes;
    }

    auto patchSecondarySlots(const CloverNT::Plugin::PluginContext&                  ctx,
                             const PosixBindingTable&                                bindings,
                             const std::string_view                                  symbol,
                             const CloverNT::Memory::ResourceOptions&                patchOpts,
                             std::vector<WrapperAllocatorOptimizer::ResourceHandle>& outHandles,
                             std::size_t&                                            patchedCount) -> bool {
        const auto* entry = bindings.find(symbol);
        if (entry == nullptr || entry->secondarySlots.empty()) {
            return true;
        }
        if (entry->primarySlots.empty()) {
            ctx.logger().warn("[WrapperAllocator] '{}' has {} secondary binding slot(s) but no primary slot",
                              symbol,
                              entry->secondarySlots.size());
            return false;
        }

        const auto relayAddr = CloverNT::Memory::Read<CloverNT::Memory::Address>(entry->primarySlots.front());
        if (!relayAddr || *relayAddr == 0) {
            ctx.logger().error("[WrapperAllocator] failed to read hooked relay pointer for '{}' @ {:#x}",
                               symbol,
                               entry->primarySlots.front());
            return false;
        }

        const auto bytes = pointerBytes(*relayAddr);
        for (const auto slotAddr: entry->secondarySlots) {

            if (!CloverNT::Memory::IsWritable(slotAddr, sizeof(CloverNT::Memory::Address))) {
                auto protRes = CloverNT::Memory::SetProtection(
                        slotAddr, sizeof(CloverNT::Memory::Address), CloverNT::Memory::MemoryProtection::ReadWrite);
                if (!protRes) {
                    ctx.logger().error("[WrapperAllocator] failed to make secondary slot for '{}' @ {:#x} writable: {}",
                                       symbol,
                                       slotAddr,
                                       protRes.error().message);
                    return false;
                }
            }

            auto patch = CloverNT::Memory::CreatePatch(slotAddr, bytes, patchOpts);
            if (!patch) {
                ctx.logger().error("[WrapperAllocator] failed to patch secondary slot for '{}' @ {:#x}: {}",
                                   symbol,
                                   slotAddr,
                                   patch.error().message);
                return false;
            }
            outHandles.push_back(WrapperAllocatorOptimizer::hold(std::move(*patch)));
            ++patchedCount;
        }

        return true;
    }

    enum class OptionalHookOutcome {
        Installed,
        NotImported,
        Failed,
    };

    template <typename Sig>
    auto tryInstallDirectImportHook(const CloverNT::Plugin::PluginContext&                                    ctx,
                                    const std::string_view                                                    moduleName,
                                    const std::string_view                                                    importModule,
                                    const std::string_view                                                    symbol,
                                    typename CloverNT::Memory::Hook::Detail::FunctionTraits<Sig>::Pointer     detour,
                                    std::atomic<typename CloverNT::Memory::Hook::Detail::FunctionTraits<Sig>::Pointer>&
                                                                                                              origSlot,
                                    const CloverNT::Memory::Hook::Options&                                    hookOpts,
                                    std::vector<WrapperAllocatorOptimizer::ResourceHandle>&                   handles)
            -> OptionalHookOutcome {
        auto hook = CloverNT::Memory::Hook::Import::CreateDirect<Sig>(
                moduleName, importModule, symbol, detour, origSlot, hookOpts);
        if (hook) {
            handles.push_back(WrapperAllocatorOptimizer::hold(std::move(*hook)));
            return OptionalHookOutcome::Installed;
        }
        if (isImportNotFound(hook.error())) {
            return OptionalHookOutcome::NotImported;
        }
        ctx.logger().error(
                "[WrapperAllocator] direct import hook failed for '{}' ({}): {}",
                symbol,
                importModule,
                hook.error().message);
        return OptionalHookOutcome::Failed;
    }

    template <typename Sig, typename Detour>
    auto tryInstallImportHook(const CloverNT::Plugin::PluginContext&                  ctx,
                              const std::string_view                                  moduleName,
                              const std::string_view                                  importModule,
                              const std::string_view                                  symbol,
                              Detour&&                                                detour,
                              const CloverNT::Memory::Hook::Options&                  hookOpts,
                              std::vector<WrapperAllocatorOptimizer::ResourceHandle>& handles) -> OptionalHookOutcome {
        auto hook = CloverNT::Memory::Hook::Import::Create<Sig>(
                moduleName, importModule, symbol, std::forward<Detour>(detour), hookOpts);
        if (hook) {
            handles.push_back(WrapperAllocatorOptimizer::hold(std::move(*hook)));
            return OptionalHookOutcome::Installed;
        }
        if (isImportNotFound(hook.error())) {
            return OptionalHookOutcome::NotImported;
        }
        ctx.logger().error(
                "[WrapperAllocator] import hook failed for '{}' ({}): {}", symbol, importModule, hook.error().message);
        return OptionalHookOutcome::Failed;
    }

}

auto WrapperAllocatorOptimizer::attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                                                const std::uintptr_t                   moduleBase,
                                                const std::size_t                      moduleSize,
                                                const std::string_view                 moduleName,
                                                const std::string_view                 modulePath) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableWrapperAllocator) {
        return false;
    }

    std::string effectiveModule{modulePath};
    if (effectiveModule.empty()) {
        if (const auto mod = CloverNT::Memory::FindModule(moduleName)) {
            effectiveModule = mod->name();
        } else {
            effectiveModule = std::string{moduleName};
        }
    }

    PosixBindingTable bindings;
#if defined(__linux__)
    if (auto scanned = PosixBindingScanner::scanLiveLinux(effectiveModule)) {
        bindings = std::move(*scanned);
    } else {
        ctx.logger().warn("[WrapperAllocator] ELF binding scan failed ({}); secondary GOT slots will not be patched",
                          scanned.error());
    }
#elif defined(__APPLE__)
    if (auto scanned = PosixBindingScanner::scanLiveDarwin(moduleBase, effectiveModule)) {
        bindings = std::move(*scanned);
    } else {
        ctx.logger().warn(
                "[WrapperAllocator] Mach-O binding scan failed ({}); secondary data slots will not be patched",
                scanned.error());
    }
#endif

    if (!Core::Platform::pinSelfModule()) {
        ctx.logger().warn("[WrapperAllocator] failed to pin self module; proceeding with non-unloadable plugin");
    }

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };
    const CloverNT::Memory::ResourceOptions patchOpts{
            .owner = mOwner,
    };

    std::size_t cppHooks       = 0;
    std::size_t crtHooks       = 0;
    std::size_t secondaryCount = 0;

    if (mConfig.replaceCppAllocator) {
        std::vector<ResourceHandle> pendingCpp;
        std::size_t                 pendingSecondary = 0;

        const auto delRes = tryInstallDirectImportHook<OpDeleteSig>(
                ctx, effectiveModule, kCppImportModule, "_ZdlPv", &directDel, gOrigDel, hookOpts, pendingCpp);

        const auto delArrRes = tryInstallDirectImportHook<OpDeleteSig>(
                ctx, effectiveModule, kCppImportModule, "_ZdaPv", &directDelArr, gOrigDelArr, hookOpts, pendingCpp);

        const auto delAlignRes = tryInstallImportHook<OpDeleteAlignedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdlPvSt11align_val_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteAlignedSig>& original,
                   void* const                                                   ptr,
                   const std::align_val_t                                        al) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, al);
                },
                hookOpts,
                pendingCpp);

        const auto delArrAlignRes = tryInstallImportHook<OpDeleteAlignedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdaPvSt11align_val_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteAlignedSig>& original,
                   void* const                                                   ptr,
                   const std::align_val_t                                        al) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, al);
                },
                hookOpts,
                pendingCpp);

        const auto delSizedRes = tryInstallImportHook<OpDeleteSizedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdlPvm",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteSizedSig>& original,
                   void* const                                                 ptr,
                   const std::size_t                                           sz) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, sz);
                },
                hookOpts,
                pendingCpp);

        const auto delArrSizedRes = tryInstallImportHook<OpDeleteSizedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdaPvm",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteSizedSig>& original,
                   void* const                                                 ptr,
                   const std::size_t                                           sz) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, sz);
                },
                hookOpts,
                pendingCpp);

        const auto delSizedAlignRes = tryInstallImportHook<OpDeleteSizedAlignedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdlPvmSt11align_val_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteSizedAlignedSig>& original,
                   void* const                                                        ptr,
                   const std::size_t                                                  sz,
                   const std::align_val_t                                             al) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, sz, al);
                },
                hookOpts,
                pendingCpp);

        const auto delArrSizedAlignRes = tryInstallImportHook<OpDeleteSizedAlignedSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdaPvmSt11align_val_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteSizedAlignedSig>& original,
                   void* const                                                        ptr,
                   const std::size_t                                                  sz,
                   const std::align_val_t                                             al) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, sz, al);
                },
                hookOpts,
                pendingCpp);

        const auto delNothrowRes = tryInstallImportHook<OpDeleteNothrowSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdlPvRKSt9nothrow_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteNothrowSig>& original,
                   void* const                                                   ptr,
                   const void* const                                             tag) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, tag);
                },
                hookOpts,
                pendingCpp);

        const auto delArrNothrowRes = tryInstallImportHook<OpDeleteNothrowSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdaPvRKSt9nothrow_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteNothrowSig>& original,
                   void* const                                                   ptr,
                   const void* const                                             tag) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, tag);
                },
                hookOpts,
                pendingCpp);

        const auto delAlignNothrowRes = tryInstallImportHook<OpDeleteAlignNothrowSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdlPvSt11align_val_tRKSt9nothrow_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteAlignNothrowSig>& original,
                   void* const                                                        ptr,
                   const std::align_val_t                                             al,
                   const void* const                                                  tag) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, al, tag);
                },
                hookOpts,
                pendingCpp);

        const auto delArrAlignNothrowRes = tryInstallImportHook<OpDeleteAlignNothrowSig>(
                ctx,
                effectiveModule,
                kCppImportModule,
                "_ZdaPvSt11align_val_tRKSt9nothrow_t",
                [](CloverNT::Memory::Hook::OriginalFunction<OpDeleteAlignNothrowSig>& original,
                   void* const                                                        ptr,
                   const std::align_val_t                                             al,
                   const void* const                                                  tag) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, al, tag);
                },
                hookOpts,
                pendingCpp);

        const bool anyDeleteFailed =
                delRes == OptionalHookOutcome::Failed || delArrRes == OptionalHookOutcome::Failed ||
                delAlignRes == OptionalHookOutcome::Failed || delArrAlignRes == OptionalHookOutcome::Failed ||
                delSizedRes == OptionalHookOutcome::Failed || delArrSizedRes == OptionalHookOutcome::Failed ||
                delSizedAlignRes == OptionalHookOutcome::Failed || delArrSizedAlignRes == OptionalHookOutcome::Failed ||
                delNothrowRes == OptionalHookOutcome::Failed || delArrNothrowRes == OptionalHookOutcome::Failed ||
                delAlignNothrowRes == OptionalHookOutcome::Failed ||
                delArrAlignNothrowRes == OptionalHookOutcome::Failed;

        bool secondaryDeleteOk = true;
        if (!anyDeleteFailed) {
            if (delRes == OptionalHookOutcome::Installed) {
                secondaryDeleteOk &=
                        patchSecondarySlots(ctx, bindings, "_ZdlPv", patchOpts, pendingCpp, pendingSecondary);
            }
            if (delArrRes == OptionalHookOutcome::Installed) {
                secondaryDeleteOk &=
                        patchSecondarySlots(ctx, bindings, "_ZdaPv", patchOpts, pendingCpp, pendingSecondary);
            }
            if (delAlignRes == OptionalHookOutcome::Installed) {
                secondaryDeleteOk &= patchSecondarySlots(
                        ctx, bindings, "_ZdlPvSt11align_val_t", patchOpts, pendingCpp, pendingSecondary);
            }
            if (delArrAlignRes == OptionalHookOutcome::Installed) {
                secondaryDeleteOk &= patchSecondarySlots(
                        ctx, bindings, "_ZdaPvSt11align_val_t", patchOpts, pendingCpp, pendingSecondary);
            }
        }

        if (anyDeleteFailed || !secondaryDeleteOk) {
            ctx.logger().error("[WrapperAllocator] aborting C++ operator replacement because delete hooks failed");
            pendingCpp.clear();
        } else if (!pendingCpp.empty()) {
            const std::size_t deleteHookCount = pendingCpp.size() - pendingSecondary;
            cppHooks += deleteHookCount;
            secondaryCount += pendingSecondary;
            for (auto& h: pendingCpp) {
                mResources.push_back(std::move(h));
            }

            if (delRes == OptionalHookOutcome::Installed) {
                if (tryInstallDirectImportHook<OpNewSig>(
                            ctx, effectiveModule, kCppImportModule, "_Znwm", &directNew, gOrigNew, hookOpts, mResources) ==
                    OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(ctx, bindings, "_Znwm", patchOpts, mResources, secondaryCount);
                }

                if (tryInstallImportHook<OpNewNothrowSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnwmRKSt9nothrow_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewNothrowSig>&  ,
                               const std::size_t size,
                               const void*  ) noexcept -> void* { return miAllocRetry(size); },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(
                            ctx, bindings, "_ZnwmRKSt9nothrow_t", patchOpts, mResources, secondaryCount);
                }
            }

            if (delArrRes == OptionalHookOutcome::Installed) {
                if (tryInstallDirectImportHook<OpNewSig>(
                            ctx, effectiveModule, kCppImportModule, "_Znam", &directNewArr, gOrigNewArr, hookOpts, mResources) ==
                    OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(ctx, bindings, "_Znam", patchOpts, mResources, secondaryCount);
                }

                if (tryInstallImportHook<OpNewNothrowSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnamRKSt9nothrow_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewNothrowSig>&  ,
                               const std::size_t size,
                               const void*  ) noexcept -> void* { return miAllocRetry(size); },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(
                            ctx, bindings, "_ZnamRKSt9nothrow_t", patchOpts, mResources, secondaryCount);
                }
            }

            if (delAlignRes == OptionalHookOutcome::Installed) {
                if (tryInstallImportHook<OpNewAlignedSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnwmSt11align_val_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewAlignedSig>& original,
                               const std::size_t                                          size,
                               const std::align_val_t                                     al) -> void* {
                                const auto align = static_cast<std::size_t>(al);
                                if (!isPowerOfTwo(align)) [[unlikely]] {
                                    return original(size, al);
                                }
                                if (void* p = miAllocAlignedRetry(size, align); p != nullptr) [[likely]] {
                                    return p;
                                }
                                return original(size, al);
                            },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(
                            ctx, bindings, "_ZnwmSt11align_val_t", patchOpts, mResources, secondaryCount);
                }

                if (tryInstallImportHook<OpNewAlignedNothrowSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnwmSt11align_val_tRKSt9nothrow_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewAlignedNothrowSig>&  ,
                               const std::size_t      size,
                               const std::align_val_t al,
                               const void*  ) noexcept -> void* {
                                const auto align = static_cast<std::size_t>(al);
                                if (!isPowerOfTwo(align)) [[unlikely]] {
                                    return nullptr;
                                }
                                return miAllocAlignedRetry(size, align);
                            },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                }
            }

            if (delArrAlignRes == OptionalHookOutcome::Installed) {
                if (tryInstallImportHook<OpNewAlignedSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnamSt11align_val_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewAlignedSig>& original,
                               const std::size_t                                          size,
                               const std::align_val_t                                     al) -> void* {
                                const auto align = static_cast<std::size_t>(al);
                                if (!isPowerOfTwo(align)) [[unlikely]] {
                                    return original(size, al);
                                }
                                if (void* p = miAllocAlignedRetry(size, align); p != nullptr) [[likely]] {
                                    return p;
                                }
                                return original(size, al);
                            },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                    (void) patchSecondarySlots(
                            ctx, bindings, "_ZnamSt11align_val_t", patchOpts, mResources, secondaryCount);
                }

                if (tryInstallImportHook<OpNewAlignedNothrowSig>(
                            ctx,
                            effectiveModule,
                            kCppImportModule,
                            "_ZnamSt11align_val_tRKSt9nothrow_t",
                            [](CloverNT::Memory::Hook::OriginalFunction<OpNewAlignedNothrowSig>&  ,
                               const std::size_t      size,
                               const std::align_val_t al,
                               const void*  ) noexcept -> void* {
                                const auto align = static_cast<std::size_t>(al);
                                if (!isPowerOfTwo(align)) [[unlikely]] {
                                    return nullptr;
                                }
                                return miAllocAlignedRetry(size, align);
                            },
                            hookOpts,
                            mResources) == OptionalHookOutcome::Installed) {
                    ++cppHooks;
                }
            }
        }
    }

    if (mConfig.replaceCrtAllocator) {
        std::vector<ResourceHandle> pendingC;
        std::size_t                 pendingSecondary = 0;

        const auto freeRes = tryInstallDirectImportHook<FreeSig>(
                ctx, effectiveModule, kCImportModule, "free", &directFree, gOrigFree, hookOpts, pendingC);

        const auto reallocRes = tryInstallImportHook<ReallocSig>(
                ctx,
                effectiveModule,
                kCImportModule,
                "realloc",
                [](CloverNT::Memory::Hook::OriginalFunction<ReallocSig>& original,
                   void* const                                           ptr,
                   const std::size_t                                     size) noexcept -> void* {
                    if (ptr == nullptr) [[unlikely]] {
                        if (void* p = miAllocRetry(size); p != nullptr) [[likely]] {
                            return p;
                        }
                        return original(nullptr, size);
                    }
                    if (mi_any_heap_contains(ptr)) [[likely]] {
                        if (size == 0) [[unlikely]] {
#if defined(CloverNT_SYSTEM_MACOS)
                            return mi_realloc(ptr, 1u);
#else
                            mi_free(ptr);
                            return nullptr;
#endif
                        }
                        void* next = mi_realloc(ptr, size);
                        if (next != nullptr) [[likely]] {
                            return next;
                        }
                        mi_collect(true);
                        next = mi_realloc(ptr, size);
                        if (next != nullptr) {
                            return next;
                        }
                        errno = ENOMEM;
                        return nullptr;
                    }
                    return original(ptr, size);
                },
                hookOpts,
                pendingC);

        const auto reallocArrayRes = tryInstallImportHook<ReallocArraySig>(
                ctx,
                effectiveModule,
                kCImportModule,
                "reallocarray",
                [](CloverNT::Memory::Hook::OriginalFunction<ReallocArraySig>& original,
                   void* const                                                ptr,
                   const std::size_t                                          nmemb,
                   const std::size_t                                          size) noexcept -> void* {
                    if (nmemb != 0 && std::numeric_limits<std::size_t>::max() / nmemb < size) [[unlikely]] {
                        errno = ENOMEM;
                        return nullptr;
                    }
                    const std::size_t total = nmemb * size;
                    if (ptr == nullptr) [[unlikely]] {
                        if (void* p = miAllocRetry(total); p != nullptr) [[likely]] {
                            return p;
                        }
                        return original(nullptr, nmemb, size);
                    }
                    if (mi_any_heap_contains(ptr)) [[likely]] {
                        if (total == 0) [[unlikely]] {
                            mi_free(ptr);
                            return nullptr;
                        }
                        void* next = mi_realloc(ptr, total);
                        if (next != nullptr) [[likely]] {
                            return next;
                        }
                        mi_collect(true);
                        next = mi_realloc(ptr, total);
                        if (next != nullptr) {
                            return next;
                        }
                        errno = ENOMEM;
                        return nullptr;
                    }
                    return original(ptr, nmemb, size);
                },
                hookOpts,
                pendingC);

#if defined(CloverNT_SYSTEM_MACOS)
        const auto sizeQueryRes = tryInstallImportHook<MallocSizeSig>(
                ctx,
                effectiveModule,
                kCImportModule,
                "malloc_size",
                [](CloverNT::Memory::Hook::OriginalFunction<MallocSizeSig>& original,
                   const void* const                                        ptr) noexcept -> std::size_t {
                    if (ptr != nullptr && mi_any_heap_contains(ptr)) [[likely]] {
                        return mi_usable_size(ptr);
                    }
                    return original(ptr);
                },
                hookOpts,
                pendingC);

        const auto freeDefiniteRes = tryInstallImportHook<FreeSizedSig>(
                ctx,
                effectiveModule,
                kCImportModule,
                "free_definite_size",
                [](CloverNT::Memory::Hook::OriginalFunction<FreeSizedSig>& original,
                   void* const                                             ptr,
                   const std::size_t                                       size) noexcept {
                    if (ptr == nullptr) [[unlikely]] {
                        return;
                    }
                    if (mi_cfree(ptr)) [[likely]] {
                        return;
                    }
                    original(ptr, size);
                },
                hookOpts,
                pendingC);
#else
        const auto sizeQueryRes = tryInstallImportHook<MallocUsableSig>(
                ctx,
                effectiveModule,
                kCImportModule,
                "malloc_usable_size",
                [](CloverNT::Memory::Hook::OriginalFunction<MallocUsableSig>& original,
                   void* const                                                ptr) noexcept -> std::size_t {
                    if (ptr != nullptr && mi_any_heap_contains(ptr)) [[likely]] {
                        return mi_usable_size(ptr);
                    }
                    return original(ptr);
                },
                hookOpts,
                pendingC);

        constexpr auto freeDefiniteRes = OptionalHookOutcome::NotImported;
#endif

        bool consumersOk = freeRes == OptionalHookOutcome::Installed && reallocRes != OptionalHookOutcome::Failed &&
                           reallocArrayRes != OptionalHookOutcome::Failed &&
                           sizeQueryRes != OptionalHookOutcome::Failed &&
                           freeDefiniteRes != OptionalHookOutcome::Failed;

        if (consumersOk) {
            consumersOk &= patchSecondarySlots(ctx, bindings, "free", patchOpts, pendingC, pendingSecondary);
            if (reallocRes == OptionalHookOutcome::Installed) {
                consumersOk &= patchSecondarySlots(ctx, bindings, "realloc", patchOpts, pendingC, pendingSecondary);
            }
        }

        if (!consumersOk) {
            ctx.logger().error("[WrapperAllocator] aborting C heap replacement because consumer hooks/patches failed");
            pendingC.clear();
        } else {
            const std::size_t cConsumerHooks = pendingC.size() - pendingSecondary;
            crtHooks += cConsumerHooks;
            secondaryCount += pendingSecondary;
            for (auto& h: pendingC) {
                mResources.push_back(std::move(h));
            }

            if (tryInstallDirectImportHook<MallocSig>(
                        ctx, effectiveModule, kCImportModule, "malloc", &directMalloc, gOrigMalloc, hookOpts, mResources) ==
                OptionalHookOutcome::Installed) {
                ++crtHooks;
                (void) patchSecondarySlots(ctx, bindings, "malloc", patchOpts, mResources, secondaryCount);
            }

            if (tryInstallImportHook<CallocSig>(
                        ctx,
                        effectiveModule,
                        kCImportModule,
                        "calloc",
                        [](CloverNT::Memory::Hook::OriginalFunction<CallocSig>& original,
                           const std::size_t                                    count,
                           const std::size_t                                    size) noexcept -> void* {
                            if (count != 0 && std::numeric_limits<std::size_t>::max() / count < size) [[unlikely]] {
                                return original(count, size);
                            }
                            if (void* p = miCallocRetry(count, size); p != nullptr) [[likely]] {
                                return p;
                            }
                            return original(count, size);
                        },
                        hookOpts,
                        mResources) == OptionalHookOutcome::Installed) {
                ++crtHooks;
                (void) patchSecondarySlots(ctx, bindings, "calloc", patchOpts, mResources, secondaryCount);
            }

            if (tryInstallImportHook<PosixMemalignSig>(
                        ctx,
                        effectiveModule,
                        kCImportModule,
                        "posix_memalign",
                        [](CloverNT::Memory::Hook::OriginalFunction<PosixMemalignSig>& original,
                           void** const                                                memptr,
                           const std::size_t                                           alignment,
                           const std::size_t                                           size) noexcept -> int {
                            if (memptr == nullptr || alignment < sizeof(void*) || !isPowerOfTwo(alignment))
                                    [[unlikely]] {
                                return EINVAL;
                            }
                            if (void* p = miAllocAlignedRetry(size, alignment); p != nullptr) [[likely]] {
                                *memptr = p;
                                return 0;
                            }
                            return original(memptr, alignment, size);
                        },
                        hookOpts,
                        mResources) == OptionalHookOutcome::Installed) {
                ++crtHooks;
                (void) patchSecondarySlots(ctx, bindings, "posix_memalign", patchOpts, mResources, secondaryCount);
            }

            if (tryInstallImportHook<AlignedAllocSig>(
                        ctx,
                        effectiveModule,
                        kCImportModule,
                        "aligned_alloc",
                        [](CloverNT::Memory::Hook::OriginalFunction<AlignedAllocSig>& original,
                           const std::size_t                                          alignment,
                           const std::size_t                                          size) noexcept -> void* {
                            if (!isPowerOfTwo(alignment)) [[unlikely]] {
                                return original(alignment, size);
                            }
                            if (void* p = miAllocAlignedRetry(size, alignment); p != nullptr) [[likely]] {
                                return p;
                            }
                            return original(alignment, size);
                        },
                        hookOpts,
                        mResources) == OptionalHookOutcome::Installed) {
                ++crtHooks;
                (void) patchSecondarySlots(ctx, bindings, "aligned_alloc", patchOpts, mResources, secondaryCount);
            }

            if (tryInstallImportHook<AlignedAllocSig>(
                        ctx,
                        effectiveModule,
                        kCImportModule,
                        "memalign",
                        [](CloverNT::Memory::Hook::OriginalFunction<AlignedAllocSig>& original,
                           const std::size_t                                          alignment,
                           const std::size_t                                          size) noexcept -> void* {
                            if (!isPowerOfTwo(alignment)) [[unlikely]] {
                                return original(alignment, size);
                            }
                            if (void* p = miAllocAlignedRetry(size, alignment); p != nullptr) [[likely]] {
                                return p;
                            }
                            return original(alignment, size);
                        },
                        hookOpts,
                        mResources) == OptionalHookOutcome::Installed) {
                ++crtHooks;
            }
        }
    }

    mSummary.attached              = (cppHooks + crtHooks) > 0;
    mSummary.wrapperBase           = moduleBase;
    mSummary.wrapperSize           = moduleSize;
    mSummary.cppHooksInstalled     = cppHooks;
    mSummary.crtHooksInstalled     = crtHooks;
    mSummary.secondarySlotsPatched = secondaryCount;
    mSummary.tlsCallbackCount      = 0;
    mSummary.detail =
            std::format("active on {} (mimalloc v{}, CloverCore import hooks: C++={}, C={}, secondarySlots={}, pinned=true)",
                        moduleName,
                        MimallocBackend::version(),
                        cppHooks,
                        crtHooks,
                        secondaryCount);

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
