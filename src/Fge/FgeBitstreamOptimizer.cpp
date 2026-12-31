#include "CloverOptimize/Fge/FgeBitstreamOptimizer.hpp"

#include <atomic>
#include <cstdint>
#include <format>

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>

#include "CloverOptimize/Core/Platform.hpp"
#include "CloverOptimize/Fge/FgeBitstreamResolver.hpp"

namespace CloverOptimize::Fge {
namespace {

    constexpr int kHookPriority = -350;

    using ReadBitsSig = std::uint64_t(BitReaderHeader*, std::uint32_t);
    using ReadVbrSig  = std::uint32_t(BitReaderHeader*, std::uint32_t);
    using RefillSig   = void(BitReaderHeader*);
    using AbortFn     = void (*)();

#if defined(_MSC_VER)
    #define CLOVER_OPT_NOINLINE __declspec(noinline)
#else
    #define CLOVER_OPT_NOINLINE __attribute__((noinline))
#endif

    // Flat static globals so CreateDirect detours execute zero-TLS, zero-atomic, zero-EH leaf fast paths.
    // Intentionally omits any hot-path atomic counter to eliminate cross-core cache-line bouncing across
    // concurrent MSFSign / CloverPacketCall worker threads.
    std::atomic<ReadBitsSig*> gOrigReadBits{nullptr};
    std::atomic<ReadVbrSig*>  gOrigReadVbr{nullptr};
    std::atomic<RefillSig*>   gOrigRefill{nullptr};
    std::atomic<RefillSig*>   gRefillTarget{nullptr};
    std::atomic<AbortFn>      gAbortFn{nullptr};
    std::atomic<bool>         gReadBitsHooked{false};
    std::atomic<bool>         gReadVbrHooked{false};
    std::atomic<bool>         gRefillHooked{false};
    bool                      gInlineFastRefill{false};

    CLOVER_OPT_NOINLINE void invokeAbortCold() noexcept {
        if (auto* const fn = gAbortFn.load(std::memory_order_relaxed); fn != nullptr) {
            fn();
        }
    }

    CLOVER_OPT_NOINLINE void invokeOrigRefillCold(BitReaderHeader* const reader) noexcept {
        if (auto* const orig = gOrigRefill.load(std::memory_order_relaxed); orig != nullptr) {
            orig(reader);
            return;
        }
        if (auto* const raw = gRefillTarget.load(std::memory_order_relaxed); raw != nullptr) {
            raw(reader);
        }
    }

    inline void performRefill(BitReaderHeader* const reader) noexcept {
        if (gInlineFastRefill) [[likely]] {
            if (!Detail::fastRefill(reader)) [[unlikely]] {
                invokeAbortCold();
            }
            return;
        }
        invokeOrigRefillCold(reader);
    }

    CLOVER_OPT_NOINLINE auto fallbackReadBitsCold(BitReaderHeader* const reader, const std::uint32_t nbits) noexcept
            -> std::uint64_t {
        if (auto* const orig = gOrigReadBits.load(std::memory_order_acquire); orig != nullptr) {
            return orig(reader, nbits);
        }
        return 0u;
    }

    CLOVER_OPT_NOINLINE auto fallbackReadVbrCold(BitReaderHeader* const reader, const std::uint32_t width) noexcept
            -> std::uint32_t {
        if (auto* const orig = gOrigReadVbr.load(std::memory_order_acquire); orig != nullptr) {
            return orig(reader, width);
        }
        return 0u;
    }

    CLOVER_OPT_NOINLINE auto readBitsRefillCold(BitReaderHeader* const reader, const std::uint32_t nbits) noexcept
            -> std::uint64_t {
        const std::uint32_t avail = reader->bitCount;
        const std::uint64_t low   = (avail == 0u) ? 0u : reader->bitBuf;
        const std::uint32_t need  = nbits - avail;
        performRefill(reader);

        const std::uint32_t newAvail = reader->bitCount;
        if (newAvail < need) [[unlikely]] {
            invokeAbortCold();
            return 0u;
        }

        const std::uint64_t newBuf = reader->bitBuf;
        const std::uint64_t mask   = (std::uint64_t{1} << need) - 1u;
        const std::uint64_t high   = newBuf & mask;
        reader->bitBuf             = newBuf >> need;
        reader->bitCount           = newAvail - need;
        return (high << avail) | low;
    }

    CLOVER_OPT_NOINLINE auto readVbrContinueCold(BitReaderHeader* const reader,
                                                 const std::uint32_t    width,
                                                 const std::uint32_t    first) noexcept -> std::uint32_t {
        const std::uint32_t k       = width - 1u;
        const std::uint32_t contBit = std::uint32_t{1} << k;
        const std::uint32_t mask    = contBit - 1u;
        std::uint32_t       acc     = first & mask;
        std::uint32_t       shift   = k;
        for (;;) {
            const std::uint64_t chunk = Detail::fastReadBits(reader, width, performRefill, invokeAbortCold);
            acc |= (static_cast<std::uint32_t>(chunk) & mask) << (shift & 31u);
            shift += k;
            if ((chunk & contBit) == 0u) {
                return acc;
            }
        }
    }

    CLOVER_OPT_NOINLINE auto readVbrRefillCold(BitReaderHeader* const reader, const std::uint32_t width) noexcept
            -> std::uint32_t {
        const std::uint32_t k       = width - 1u;
        const std::uint32_t contBit = std::uint32_t{1} << k;
        const auto          first   = static_cast<std::uint32_t>(readBitsRefillCold(reader, width));
        if ((first & contBit) == 0u) [[likely]] {
            return first;
        }
        return readVbrContinueCold(reader, width, first);
    }

    // Direct zero-push leaf detour for FGESDK BitReader::ReadBits.
    // Hot path (avail >= nbits): ~10 leaf x86-64 instructions (0 pushes, 0 stack frame, 0 LOCK, 0 TLS, 0 calls).
    auto directReadBits(BitReaderHeader* const reader, const std::uint32_t nbits) noexcept -> std::uint64_t {
        if (reader == nullptr || nbits == 0u || nbits >= 64u) [[unlikely]] {
            return fallbackReadBitsCold(reader, nbits);
        }
        const std::uint32_t avail = reader->bitCount;
        if (avail >= nbits) [[likely]] {
            const std::uint64_t buf  = reader->bitBuf;
            const std::uint64_t mask = (std::uint64_t{1} << nbits) - 1u;
            reader->bitBuf           = buf >> nbits;
            reader->bitCount         = avail - nbits;
            return buf & mask;
        }
       
        return readBitsRefillCold(reader, nbits);
    }

    // Direct zero-push leaf detour for FGESDK BitReader::ReadVBR.
    // Hot path (single-chunk ReadVBR(6) VM fetch): ~14 leaf instructions (0 pushes, 0 stack frame, 0 LOCK, 0 TLS).
    auto directReadVbr(BitReaderHeader* const reader, const std::uint32_t width) noexcept -> std::uint32_t {
        if (reader == nullptr || width < 2u || width > 32u) [[unlikely]] {
            return fallbackReadVbrCold(reader, width);
        }
        const std::uint32_t avail = reader->bitCount;
        if (avail >= width) [[likely]] {
            const std::uint64_t buf     = reader->bitBuf;
            const std::uint64_t mask    = (std::uint64_t{1} << width) - 1u;
            const std::uint32_t first   = static_cast<std::uint32_t>(buf & mask);
            const std::uint32_t contBit = std::uint32_t{1} << (width - 1u);
            reader->bitBuf              = buf >> width;
            reader->bitCount            = avail - width;
            if ((first & contBit) == 0u) [[likely]] {
                return first;
            }
            return readVbrContinueCold(reader, width, first);
        }
        return readVbrRefillCold(reader, width);
    }

    // Direct zero-push leaf detour for FGESDK BitReader::Refill (installed only when struct layout is verified).
    void directRefill(BitReaderHeader* const reader) noexcept {
        if (reader == nullptr) [[unlikely]] {
            invokeOrigRefillCold(reader);
            return;
        }
        if (!Detail::fastRefill(reader)) [[unlikely]] {
            invokeAbortCold();
        }
    }

#undef CLOVER_OPT_NOINLINE

} // namespace

auto FgeBitstreamOptimizer::initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                       const Core::OptimizeConfig&                    cfg,
                                       const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
        -> CloverNT::Expected<void> {
    {
        std::lock_guard lock(mMutex);
        mConfig = cfg;
        mOwner  = owner;
    }

    if (!cfg.enableFgeBitstreamAccel) {
        std::lock_guard lock(mMutex);
        mDetail = "disabled by config";
        ctx.logger().info("[FgeBitstream] disabled by config");
        return {};
    }

    if (const auto mod = CloverNT::Memory::FindModule("wrapper.node")) {
        (void) attachToWrapper(ctx, mod->base(), mod->size(), "wrapper.node");
    } else if (const auto armMod = CloverNT::Memory::FindModule("wrapper-arm64.node")) {
        (void) attachToWrapper(ctx, armMod->base(), armMod->size(), "wrapper-arm64.node");
    } else {
        std::lock_guard lock(mMutex);
        mDetail = "waiting for wrapper.node load";
        ctx.logger().info("[FgeBitstream] wrapper.node not loaded yet; armed DllLoad listener");
    }

    return {};
}

void FgeBitstreamOptimizer::onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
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

auto FgeBitstreamOptimizer::attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                                            const std::uintptr_t                   moduleBase,
                                            const std::size_t                      moduleSize,
                                            const std::string_view                 moduleName) -> bool {
    std::lock_guard lock(mMutex);
    if (mAttached.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!mConfig.enableFgeBitstreamAccel) {
        return false;
    }

    const auto resolved = FgeBitstreamResolver::resolveLive(moduleBase, moduleSize);
    if (!resolved) {
        mDetail = std::format("resolve failed: {}", resolved.error());
        ctx.logger().warn("[FgeBitstream] {}", mDetail);
        return false;
    }

    if (!resolved->hasTargets()) {
        mDetail = std::format("no unique FGESDK bitstream anchor in '{}' (safe no-op)", moduleName);
        ctx.logger().info("[FgeBitstream] {}", mDetail);
        return false;
    }

    // Publish refill/abort pointers and verified layout flag BEFORE installing hooks.
    gRefillTarget.store(reinterpret_cast<RefillSig*>(resolved->refill), std::memory_order_release);
    gAbortFn.store(reinterpret_cast<AbortFn>(resolved->abortFn), std::memory_order_release);
    gInlineFastRefill = resolved->refillLayoutVerified;

    const CloverNT::Memory::Hook::Options hookOpts{
            .owner    = mOwner,
            .priority = kHookPriority,
    };

    bool rfHooked = false;
    if (resolved->refillLayoutVerified) {
        if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<RefillSig>(
                    resolved->refill, &directRefill, gOrigRefill, hookOpts)) {
            mResources.push_back(hold(std::move(*h)));
            rfHooked = true;
            gRefillHooked.store(true, std::memory_order_release);
        } else {
            ctx.logger().warn("[FgeBitstream] failed to hook Refill @ {:#x}: {}",
                              resolved->refill,
                              h.error().message);
        }
    }

    bool rbHooked = false;
    if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<ReadBitsSig>(
                resolved->readBits, &directReadBits, gOrigReadBits, hookOpts)) {
        mResources.push_back(hold(std::move(*h)));
        rbHooked = true;
        gReadBitsHooked.store(true, std::memory_order_release);
    } else {
        ctx.logger().warn("[FgeBitstream] failed to hook ReadBits @ {:#x}: {}",
                          resolved->readBits,
                          h.error().message);
    }

    bool rvHooked = false;
    if (auto h = CloverNT::Memory::Hook::Inline::CreateDirect<ReadVbrSig>(
                resolved->readVbr, &directReadVbr, gOrigReadVbr, hookOpts)) {
        mResources.push_back(hold(std::move(*h)));
        rvHooked = true;
        gReadVbrHooked.store(true, std::memory_order_release);
    } else {
        ctx.logger().warn("[FgeBitstream] failed to hook ReadVBR @ {:#x}: {}",
                          resolved->readVbr,
                          h.error().message);
    }

    if (!rbHooked && !rvHooked && !rfHooked) {
        mDetail = "all FGESDK bitstream hooks failed";
        return false;
    }

    mDetail = std::format("active on '{}' (leaf-direct, ReadBits={:#x} [{}], ReadVBR={:#x} [{}], Refill={:#x} [{}], inlineRefill={})",
                          moduleName,
                          resolved->readBits,
                          rbHooked ? "ok" : "skip",
                          resolved->readVbr,
                          rvHooked ? "ok" : "skip",
                          resolved->refill,
                          rfHooked ? "ok" : "fallback",
                          gInlineFastRefill);
    mAttached.store(true, std::memory_order_release);
    ctx.logger().info("[FgeBitstream] {}", mDetail);
    return true;
}

auto FgeBitstreamOptimizer::status() const -> Core::OptimizationStatus {
    std::lock_guard lock(mMutex);
    return Core::OptimizationStatus{
            .name        = std::string{name()},
            .description = std::string{description()},
            .enabled     = mConfig.enableFgeBitstreamAccel,
            .active      = mAttached.load(std::memory_order_acquire),
            .summary     = mDetail,
    };
}

auto FgeBitstreamOptimizer::fgeStats() const -> FgeBitstreamStats {
    std::lock_guard   lock(mMutex);
    FgeBitstreamStats out{};
    out.attached         = mAttached.load(std::memory_order_acquire);
    out.readBitsHooked   = gReadBitsHooked.load(std::memory_order_acquire);
    out.readVbrHooked    = gReadVbrHooked.load(std::memory_order_acquire);
    out.refillHooked     = gRefillHooked.load(std::memory_order_acquire);
    out.inlineFastRefill = gInlineFastRefill;
    out.detail           = mDetail;
    return out;
}

} // namespace CloverOptimize::Fge
