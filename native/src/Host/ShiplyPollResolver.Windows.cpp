#include "CloverOptimize/Host/ShiplyPollResolver.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <string_view>

namespace CloverOptimize::Host {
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

}

auto ShiplyPollResolver::resolve(const std::span<const std::uint8_t> mappedImage)
        -> std::expected<ShiplyPollTargets, std::string> {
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

    ShiplyPollTargets out{};
    out.machine = fh->machine;
    if (fh->machine != kMachineAmd64) {
        return out;
    }

    std::uint32_t     textRva  = 0;
    std::uint32_t     textSize = 0;
    const std::size_t secOff   = ntOff + 24u + fh->sizeOfOptionalHeader;
    for (std::uint16_t i = 0; i < fh->numberOfSections; ++i) {
        const auto sec =
                readPod<PeSectionHeader>(mappedImage, secOff + static_cast<std::size_t>(i) * sizeof(PeSectionHeader));
        if (!sec) {
            break;
        }
        const std::string_view secName(sec->name, strnlen(sec->name, 8u));
        if (secName == ".text") {
            textRva  = sec->virtualAddress;
            textSize = static_cast<std::uint32_t>(std::min<std::size_t>(
                    sec->virtualSize,
                    sec->virtualAddress < mappedImage.size() ? mappedImage.size() - sec->virtualAddress : 0u));
            break;
        }
    }

    if (textRva == 0 || textSize < 128u) {
        return std::unexpected("missing .text section");
    }

    const std::size_t textEnd = static_cast<std::size_t>(textRva) + textSize;

    static constexpr std::array<std::uint8_t, 7>  kAddRbx10Ms{0x48u, 0x81u, 0xC3u, 0x80u, 0x96u, 0x98u, 0x00u};
    static constexpr std::array<std::uint8_t, 10> kMovR15Guard{
            0x49u, 0xBFu, 0x7Fu, 0x69u, 0x67u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x7Fu};
    static constexpr std::array<std::uint8_t, 5> kIncCmpEdi10{0xFFu, 0xC7u, 0x83u, 0xFFu, 0x0Au};

    auto              it      = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
    const auto        endIt   = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd);
    std::size_t       matches = 0;
    ShiplyPollTargets found{};
    found.machine = fh->machine;

    while (it < endIt) {
        it = std::search(it, endIt, kAddRbx10Ms.begin(), kAddRbx10Ms.end());
        if (it == endIt) {
            break;
        }
        const auto addPos = static_cast<std::size_t>(it - mappedImage.begin());
        if (addPos >= static_cast<std::size_t>(textRva) + 0x50u && addPos + 0x90u <= textEnd) {
            const auto guardBegin = mappedImage.begin() + static_cast<std::ptrdiff_t>(addPos - 0x50u);
            const auto guardEnd   = mappedImage.begin() + static_cast<std::ptrdiff_t>(addPos);
            const auto guardIt    = std::search(guardBegin, guardEnd, kMovR15Guard.begin(), kMovR15Guard.end());

            const auto cmpBegin = mappedImage.begin() + static_cast<std::ptrdiff_t>(addPos + kAddRbx10Ms.size());
            const auto cmpEnd   = mappedImage.begin() + static_cast<std::ptrdiff_t>(addPos + 0x90u);
            const auto cmpIt    = std::search(cmpBegin, cmpEnd, kIncCmpEdi10.begin(), kIncCmpEdi10.end());

            if (guardIt != guardEnd && cmpIt != cmpEnd) {
                const auto cmpPos     = static_cast<std::size_t>(cmpIt - mappedImage.begin());
                const auto jccPos     = cmpPos + kIncCmpEdi10.size();
                bool       validBackJ = false;
                if (jccPos + 6u <= textEnd && mappedImage[jccPos] == 0x0Fu && mappedImage[jccPos + 1u] == 0x8Cu) {
                    std::int32_t rel32 = 0;
                    std::memcpy(&rel32, mappedImage.data() + jccPos + 2u, sizeof(rel32));
                    const auto target = static_cast<std::int64_t>(jccPos + 6u) + rel32;
                    validBackJ        = (rel32 < 0) && target < static_cast<std::int64_t>(addPos) &&
                                        target >= static_cast<std::int64_t>(addPos - 0x60u);
                } else if (jccPos + 2u <= textEnd && mappedImage[jccPos] == 0x7Cu) {
                    const auto rel8   = static_cast<std::int8_t>(mappedImage[jccPos + 1u]);
                    const auto target = static_cast<std::int64_t>(jccPos + 2u) + rel8;
                    validBackJ        = (rel8 < 0) && target < static_cast<std::int64_t>(addPos);
                }

                if (validBackJ) {
                    const auto guardPos = static_cast<std::size_t>(guardIt - mappedImage.begin());
                    found.guardImmRva   = static_cast<std::uint32_t>(guardPos + 2u);
                    found.sliceImmRva   = static_cast<std::uint32_t>(addPos + 3u);
                    found.iterImmRva    = static_cast<std::uint32_t>(cmpPos + 4u);
                    ++matches;
                }
            }
        }
        ++it;
    }

    if (matches == 1u) {
        return found;
    }
    return out;
}

auto ShiplyPollResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<ShiplyPollTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid shiply-pcqq module range");
    }
    const auto view = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolve(view);
}

auto ShiplyPollResolver::resolveShiplyThreadPool(const std::span<const std::uint8_t> mappedImage,
                                                 const std::uintptr_t                baseAddress)
        -> std::expected<ShiplyThreadPoolTargets, std::string> {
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

    ShiplyThreadPoolTargets out{};
    out.machine = fh->machine;
    if (fh->machine != kMachineAmd64) {
        return out;
    }

    std::uint32_t     textRva = 0, textSize = 0;
    std::uint32_t     rdataRva = 0, rdataSize = 0;
    std::uint32_t     pdataRva = 0, pdataSize = 0;
    const std::size_t secOff = ntOff + 24u + fh->sizeOfOptionalHeader;
    for (std::uint16_t i = 0; i < fh->numberOfSections; ++i) {
        const auto sec =
                readPod<PeSectionHeader>(mappedImage, secOff + static_cast<std::size_t>(i) * sizeof(PeSectionHeader));
        if (!sec) {
            break;
        }
        const std::string_view secName(sec->name, strnlen(sec->name, 8u));
        const auto clamped = static_cast<std::uint32_t>(std::min<std::size_t>(
                sec->virtualSize,
                sec->virtualAddress < mappedImage.size() ? mappedImage.size() - sec->virtualAddress : 0u));
        if (secName == ".text") {
            textRva  = sec->virtualAddress;
            textSize = clamped;
        } else if (secName == ".rdata") {
            rdataRva  = sec->virtualAddress;
            rdataSize = clamped;
        } else if (secName == ".pdata") {
            pdataRva  = sec->virtualAddress;
            pdataSize = clamped;
        }
    }

    if (textRva == 0 || rdataRva == 0 || pdataRva == 0 || textSize < 128u || pdataSize < 12u) {
        return out;
    }

    static constexpr std::string_view kAnchor = "[ResHub][Init][Error] ResHubOperationQueue[";
    const auto rdataBegin = mappedImage.begin() + static_cast<std::ptrdiff_t>(rdataRva);
    const auto rdataEnd   = rdataBegin + static_cast<std::ptrdiff_t>(rdataSize);
    const auto strIt      = std::search(rdataBegin, rdataEnd, kAnchor.begin(), kAnchor.end());
    if (strIt == rdataEnd) {
        return out;
    }
    const auto strRva = static_cast<std::uint32_t>(strIt - mappedImage.begin());

    auto findEnclosingPdata = [&](const std::uint32_t rva) noexcept -> std::optional<std::pair<std::uint32_t, std::uint32_t>> {
        const std::size_t endP = static_cast<std::size_t>(pdataRva) + pdataSize;
        for (std::size_t o = pdataRva; o + 12u <= endP; o += 12u) {
            std::uint32_t b = 0, e = 0;
            std::memcpy(&b, mappedImage.data() + o, 4u);
            std::memcpy(&e, mappedImage.data() + o + 4u, 4u);
            if (b != 0 && rva >= b && rva < e) {
                return std::make_pair(b, e);
            }
        }
        return std::nullopt;
    };

    auto prologueUsesR8d = [&](const std::uint32_t fnRva, const std::uint32_t fnEnd) noexcept -> bool {
        const std::size_t lim = std::min<std::size_t>({mappedImage.size(),
                                                       static_cast<std::size_t>(fnEnd),
                                                       static_cast<std::size_t>(fnRva) + 0x30u});
        for (std::size_t p = fnRva; p + 4u <= lim; ++p) {
            const std::uint8_t b0 = mappedImage[p];
            const std::uint8_t b1 = mappedImage[p + 1u];
            const std::uint8_t b2 = mappedImage[p + 2u];
            const std::uint8_t b3 = mappedImage[p + 3u];

            if (b0 == 0x44u && b1 == 0x89u && b2 == 0x44u && b3 == 0x24u) {
                return true;
            }

            if ((b0 == 0x41u || b0 == 0x45u) && b1 == 0x8Bu && (b2 & 0xC7u) == 0xC0u) {
                return true;
            }

            if ((b0 == 0x44u || b0 == 0x45u) && b1 == 0x89u && (b2 & 0xF8u) == 0xC0u) {
                return true;
            }
        }
        return false;
    };

    const std::size_t textEnd   = static_cast<std::size_t>(textRva) + textSize;
    std::uint32_t     matchedFn = 0;
    std::size_t       matches   = 0;

    for (std::size_t i = textRva; i + 7u <= textEnd; ++i) {
        const std::uint8_t b0 = mappedImage[i];
        if ((b0 != 0x48u && b0 != 0x4Cu) || mappedImage[i + 1u] != 0x8Du || (mappedImage[i + 2u] & 0xC7u) != 0x05u) {
            continue;
        }
        std::int32_t disp = 0;
        std::memcpy(&disp, mappedImage.data() + i + 3u, 4u);
        const auto resolved = static_cast<std::uint32_t>(static_cast<std::int64_t>(i + 7u) + disp);
        if (resolved != strRva) {
            continue;
        }
        const auto fnRange = findEnclosingPdata(static_cast<std::uint32_t>(i));
        if (!fnRange) {
            continue;
        }
        const auto [fnBegin, fnEnd] = *fnRange;
        const std::uint32_t fnSize  = fnEnd - fnBegin;
        if (fnSize < 0x80u || fnSize > 0x600u || !prologueUsesR8d(fnBegin, fnEnd)) {
            continue;
        }
        if (matchedFn != fnBegin) {
            matchedFn = fnBegin;
            ++matches;
        }
    }

    if (matches == 1u && matchedFn != 0) {
        out.resHubQueueCtor = baseAddress + static_cast<std::uintptr_t>(matchedFn);
    }
    return out;
}

auto ShiplyPollResolver::resolveShiplyThreadPoolLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<ShiplyThreadPoolTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid shiply.dll module range");
    }
    const auto view = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolveShiplyThreadPool(view, moduleBase);
}

}
