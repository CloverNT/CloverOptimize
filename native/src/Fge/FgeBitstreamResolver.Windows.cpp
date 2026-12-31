#include "CloverOptimize/Fge/FgeBitstreamResolver.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <string_view>

namespace CloverOptimize::Fge {
namespace {

    constexpr std::uint16_t kPeDosMagic    = 0x5A4Du;
    constexpr std::uint32_t kPeNtSignature = 0x00004550u;
    constexpr std::uint16_t kPeOptMagic64  = 0x020Bu;
    constexpr std::uint16_t kMachineAmd64  = 0x8664u;

#pragma pack(push, 1)
    struct PeDosHeader {
        std::uint16_t eMagic;
        std::uint8_t  pad[58];
        std::int32_t  eLfanew;
    };

    struct PeFileHeader {
        std::uint16_t machine;
        std::uint16_t numberOfSections;
        std::uint32_t timeDateStamp;
        std::uint32_t pointerToSymbolTable;
        std::uint32_t numberOfSymbols;
        std::uint16_t sizeOfOptionalHeader;
        std::uint16_t characteristics;
    };

    struct PeRuntimeFunction {
        std::uint32_t beginAddress;
        std::uint32_t endAddress;
        std::uint32_t unwindData;
    };

    struct PeSectionHeader {
        char          name[8];
        std::uint32_t virtualSize;
        std::uint32_t virtualAddress;
        std::uint32_t sizeOfRawData;
        std::uint32_t pointerToRawData;
        std::uint32_t pointerToRelocations;
        std::uint32_t pointerToLinenumbers;
        std::uint16_t numberOfRelocations;
        std::uint16_t numberOfLinenumbers;
        std::uint32_t characteristics;
    };
#pragma pack(pop)

    template <class T>
    [[nodiscard]] auto readPod(const std::span<const std::uint8_t> image, const std::size_t off) noexcept
            -> std::optional<T> {
        if (off + sizeof(T) > image.size()) {
            return std::nullopt;
        }
        T val{};
        std::memcpy(&val, image.data() + off, sizeof(T));
        return val;
    }

    struct FuncRange {
        std::uint32_t begin{0};
        std::uint32_t end{0};
    };

    [[nodiscard]] auto findFunctionBounds(const std::span<const std::uint8_t> image,
                                          const std::uint32_t                 pdataRva,
                                          const std::uint32_t                 pdataSize,
                                          const std::uint32_t                 targetRva) noexcept -> FuncRange {
        if (pdataRva == 0 || pdataSize < sizeof(PeRuntimeFunction)) {
            return {};
        }
        const std::size_t count = pdataSize / sizeof(PeRuntimeFunction);
        std::size_t       lo    = 0;
        std::size_t       hi    = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2u;
            const auto        rf  = readPod<PeRuntimeFunction>(
                    image, static_cast<std::size_t>(pdataRva) + mid * sizeof(PeRuntimeFunction));
            if (!rf) {
                return {};
            }
            if (targetRva < rf->beginAddress) {
                hi = mid;
            } else if (targetRva >= rf->endAddress) {
                lo = mid + 1u;
            } else {
                return FuncRange{.begin = rf->beginAddress, .end = rf->endAddress};
            }
        }
        return {};
    }

    [[nodiscard]] auto hasExpectedObfuscatedPrologue(const std::span<const std::uint8_t> image,
                                                     const std::uint32_t                 fnRva) noexcept -> bool {
        if (static_cast<std::size_t>(fnRva) + 20u > image.size()) {
            return false;
        }

        const std::uint8_t* p = image.data() + fnRva;
        return p[0] == 0x41u && p[1] == 0x53u && p[2] == 0x49u && p[3] == 0xC7u && p[4] == 0xC3u;
    }

    [[nodiscard]] auto decodeRel32Call(const std::span<const std::uint8_t> image,
                                       const std::size_t                   callRva,
                                       const std::uint32_t                 textRva,
                                       const std::size_t                   textEnd) noexcept -> std::uint32_t {
        if (callRva + 5u > image.size() || image[callRva] != 0xE8u) {
            return 0;
        }
        std::int32_t disp = 0;
        std::memcpy(&disp, image.data() + callRva + 1u, sizeof(disp));
        const auto target = static_cast<std::int64_t>(callRva + 5u) + disp;
        if (target < static_cast<std::int64_t>(textRva) || target + 8 > static_cast<std::int64_t>(textEnd)) {
            return 0;
        }
        return static_cast<std::uint32_t>(target);
    }

}

auto FgeBitstreamResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t baseAddress)
        -> std::expected<FgeBitstreamTargets, std::string> {
    const auto dos = readPod<PeDosHeader>(mappedImage, 0);
    if (!dos || dos->eMagic != kPeDosMagic || dos->eLfanew <= 0) {
        return std::unexpected("invalid PE DOS header");
    }

    const auto ntOff = static_cast<std::size_t>(dos->eLfanew);
    const auto ntSig = readPod<std::uint32_t>(mappedImage, ntOff);
    const auto fh    = readPod<PeFileHeader>(mappedImage, ntOff + 4u);
    const auto magic = readPod<std::uint16_t>(mappedImage, ntOff + 24u);
    if (!ntSig || *ntSig != kPeNtSignature || !fh || !magic || *magic != kPeOptMagic64) {
        return std::unexpected("invalid PE64 NT headers");
    }

    FgeBitstreamTargets out{};
    out.machine = fh->machine;
    if (fh->machine != kMachineAmd64) {
        return out;
    }

    std::uint32_t     textRva   = 0;
    std::uint32_t     textSize  = 0;
    std::uint32_t     pdataRva  = 0;
    std::uint32_t     pdataSize = 0;
    const std::size_t secOff    = ntOff + 24u + fh->sizeOfOptionalHeader;
    for (std::uint16_t i = 0; i < fh->numberOfSections; ++i) {
        const auto sec =
                readPod<PeSectionHeader>(mappedImage, secOff + static_cast<std::size_t>(i) * sizeof(PeSectionHeader));
        if (!sec) {
            break;
        }
        const std::string_view secName(sec->name, strnlen(sec->name, 8u));
        const std::uint32_t    clampedSz = static_cast<std::uint32_t>(std::min<std::size_t>(
                sec->virtualSize,
                sec->virtualAddress < mappedImage.size() ? mappedImage.size() - sec->virtualAddress : 0u));
        if (secName == ".text") {
            textRva  = sec->virtualAddress;
            textSize = clampedSz;
        } else if (secName == ".pdata") {
            pdataRva  = sec->virtualAddress;
            pdataSize = clampedSz;
        }
    }

    if (textRva == 0 || textSize < 64u || pdataRva == 0) {
        return std::unexpected("missing .text or .pdata section");
    }

    const std::size_t textEnd = static_cast<std::size_t>(textRva) + textSize;
    const auto        tBegin  = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
    const auto        tEnd    = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd);

    static constexpr std::array<std::uint8_t, 10> kReadBitsSig{
            0x89u, 0xD3u, 0x48u, 0x89u, 0xCFu, 0x8Bu, 0x71u, 0x18u, 0x39u, 0xD6u};

    FuncRange   rbRange{};
    std::size_t rbHitPos = 0;
    std::size_t rbCount  = 0;
    for (auto it = tBegin; it < tEnd;) {
        it = std::search(it, tEnd, kReadBitsSig.begin(), kReadBitsSig.end());
        if (it == tEnd) {
            break;
        }
        const auto pos = static_cast<std::size_t>(it - mappedImage.begin());
        const auto fn  = findFunctionBounds(mappedImage, pdataRva, pdataSize, static_cast<std::uint32_t>(pos));
        if (fn.begin != 0 && fn.end > fn.begin + 128u && fn.end - fn.begin < 2048u &&
            hasExpectedObfuscatedPrologue(mappedImage, fn.begin)) {
            if (rbRange.begin != fn.begin) {
                rbRange  = fn;
                rbHitPos = pos;
                ++rbCount;
            }
        }
        ++it;
    }

    if (rbCount != 1u || rbRange.begin == 0) {
        return out;
    }

    static constexpr std::array<std::uint8_t, 4> kMovR8dBitCount{0x44u, 0x8Bu, 0x47u, 0x18u};
    const auto                                   rbEndIt = mappedImage.begin() + static_cast<std::ptrdiff_t>(rbRange.end);
    const auto                                   rbHitIt = mappedImage.begin() + static_cast<std::ptrdiff_t>(rbHitPos);
    const auto                                   movIt   = std::search(rbHitIt, rbEndIt, kMovR8dBitCount.begin(), kMovR8dBitCount.end());
    if (movIt == rbEndIt) {
        return out;
    }
    const auto          movRva    = static_cast<std::size_t>(movIt - mappedImage.begin());
    const std::uint32_t refillRva = movRva >= 5u ? decodeRel32Call(mappedImage, movRva - 5u, textRva, textEnd) : 0u;
    if (refillRva == 0 || (refillRva >= rbRange.begin && refillRva < rbRange.end)) {
        return out;
    }

    static constexpr std::array<std::uint8_t, 4> kSubR8dJb{0x41u, 0x29u, 0xD8u, 0x72u};
    static constexpr std::array<std::uint8_t, 3> kPopR11Call{0x41u, 0x5Bu, 0xE8u};
    const auto                                   jbIt = std::search(movIt, rbEndIt, kSubR8dJb.begin(), kSubR8dJb.end());
    if (jbIt == rbEndIt) {
        return out;
    }
    std::uint32_t abortRva = 0;
    for (auto pIt = jbIt + 4; pIt + 7 <= rbEndIt;) {
        pIt = std::search(pIt, rbEndIt, kPopR11Call.begin(), kPopR11Call.end());
        if (pIt == rbEndIt) {
            break;
        }
        const auto          callRva = static_cast<std::size_t>(pIt - mappedImage.begin()) + 2u;
        const std::uint32_t tgt     = decodeRel32Call(mappedImage, callRva, textRva, textEnd);
        if (tgt != 0 && !(tgt >= rbRange.begin && tgt < rbRange.end)) {
            abortRva = tgt;
            break;
        }
        ++pIt;
    }
    if (abortRva == 0) {
        return out;
    }

    static constexpr std::array<std::uint8_t, 18> kReadVbrSig{
            0x45u, 0x8Du, 0x67u, 0xFFu, 0xBEu, 0x01u, 0x00u, 0x00u, 0x00u,
            0x44u, 0x89u, 0xE1u, 0xD3u, 0xE6u, 0x4Cu, 0x0Fu, 0xA3u, 0xE0u};

    FuncRange   rvRange{};
    std::size_t rvCount = 0;
    for (auto it = tBegin; it < tEnd;) {
        it = std::search(it, tEnd, kReadVbrSig.begin(), kReadVbrSig.end());
        if (it == tEnd) {
            break;
        }
        const auto pos = static_cast<std::size_t>(it - mappedImage.begin());
        const auto fn  = findFunctionBounds(mappedImage, pdataRva, pdataSize, static_cast<std::uint32_t>(pos));
        if (fn.begin != 0 && fn.end > fn.begin + 128u && fn.end - fn.begin < 2048u &&
            hasExpectedObfuscatedPrologue(mappedImage, fn.begin)) {
            if (rvRange.begin != fn.begin) {
                rvRange = fn;
                ++rvCount;
            }
        }
        ++it;
    }

    if (rvCount != 1u || rvRange.begin == 0) {
        return out;
    }

    const auto rfRange = findFunctionBounds(mappedImage, pdataRva, pdataSize, refillRva);
    if (rfRange.begin == refillRva && rfRange.end > rfRange.begin + 128u && rfRange.end - rfRange.begin < 4096u &&
        hasExpectedObfuscatedPrologue(mappedImage, rfRange.begin)) {
        const auto rfBeginIt = mappedImage.begin() + static_cast<std::ptrdiff_t>(rfRange.begin);
        const auto rfEndIt   = mappedImage.begin() + static_cast<std::ptrdiff_t>(rfRange.end);

        static constexpr std::array<std::uint8_t, 4>  kLeaBitBuf{0x48u, 0x8Du, 0x51u, 0x10u};
        static constexpr std::array<std::uint8_t, 8>  kLoadSizeOff{0x4Cu, 0x8Bu, 0x48u, 0x08u, 0x4Cu, 0x8Bu, 0x70u, 0x20u};
        static constexpr std::array<std::uint8_t, 6>  kLoadDataAdd{0x48u, 0x8Bu, 0x38u, 0x4Cu, 0x01u, 0xF7u};
        static constexpr std::array<std::uint8_t, 10> kStoreOffCnt{
                0x48u, 0x01u, 0x48u, 0x20u, 0xC1u, 0xE6u, 0x03u, 0x89u, 0x70u, 0x18u};

        const bool hasAll = std::search(rfBeginIt, rfEndIt, kLeaBitBuf.begin(), kLeaBitBuf.end()) != rfEndIt &&
                            std::search(rfBeginIt, rfEndIt, kLoadSizeOff.begin(), kLoadSizeOff.end()) != rfEndIt &&
                            std::search(rfBeginIt, rfEndIt, kLoadDataAdd.begin(), kLoadDataAdd.end()) != rfEndIt &&
                            std::search(rfBeginIt, rfEndIt, kStoreOffCnt.begin(), kStoreOffCnt.end()) != rfEndIt;
        out.refillLayoutVerified = hasAll;
    }

    out.readBits = baseAddress + static_cast<std::uintptr_t>(rbRange.begin);
    out.readVbr  = baseAddress + static_cast<std::uintptr_t>(rvRange.begin);
    out.refill   = baseAddress + static_cast<std::uintptr_t>(refillRva);
    out.abortFn  = baseAddress + static_cast<std::uintptr_t>(abortRva);
    return out;
}

auto FgeBitstreamResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<FgeBitstreamTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid wrapper module range");
    }
    const auto view = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolve(view, moduleBase);
}

}
