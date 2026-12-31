#include "CloverOptimize/Host/QqntEnvResolver.hpp"

#include <algorithm>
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

    [[nodiscard]] auto isExpectedGetenvPrologue(const std::span<const std::uint8_t> image, const std::size_t rva) noexcept
            -> bool {
        if (rva + 16u > image.size()) {
            return false;
        }

        const std::uint8_t* p = image.data() + rva;
        if (p[0] == 0x40u && p[1] == 0x53u && p[2] == 0x48u && p[3] == 0x83u && p[4] == 0xECu && p[5] == 0x20u &&
            p[6] == 0x48u && p[7] == 0x8Bu && p[8] == 0xD9u && p[9] == 0x48u && p[10] == 0x85u && p[11] == 0xC9u) {
            return true;
        }
        return false;
    }

}

auto QqntEnvResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t baseAddress)
        -> std::expected<QqntEnvTargets, std::string> {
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

    QqntEnvTargets out{};
    out.machine = fh->machine;
    if (fh->machine != kMachineAmd64) {
        return out;
    }

    std::uint32_t     textRva  = 0;
    std::uint32_t     textSize = 0;
    std::uint32_t     rdataRva = 0;
    std::uint32_t     rdataSz  = 0;
    const std::size_t secOff   = ntOff + 24u + fh->sizeOfOptionalHeader;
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
        } else if (secName == ".rdata") {
            rdataRva = sec->virtualAddress;
            rdataSz  = clampedSz;
        }
    }

    if (textRva == 0 || textSize < 32u || rdataRva == 0 || rdataSz < 16u) {
        return std::unexpected("missing .text or .rdata section");
    }

    static constexpr char kEnvNeedle[] = "V8_THREAD_CHECK";
    const auto            rBegin       = mappedImage.begin() + static_cast<std::ptrdiff_t>(rdataRva);
    const auto            rEnd         = rBegin + static_cast<std::ptrdiff_t>(rdataSz);
    const auto            needleSpan   = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(kEnvNeedle), sizeof(kEnvNeedle));
    const auto foundStr = std::search(rBegin, rEnd, needleSpan.begin(), needleSpan.end());
    if (foundStr == rEnd) {
        return out;
    }
    const auto strRva = static_cast<std::uint32_t>(foundStr - mappedImage.begin());

    const std::size_t textEnd      = static_cast<std::size_t>(textRva) + textSize;
    std::uint32_t     uniqueTarget = 0;
    std::uint32_t     callsites    = 0;
    bool              ambiguous    = false;

    static constexpr std::uint8_t kLeaRcx[3]{0x48u, 0x8Du, 0x0Du};
    auto                          it    = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
    const auto                    endIt = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd - 12u);
    while (it < endIt) {
        it = std::search(it, endIt, std::begin(kLeaRcx), std::end(kLeaRcx));
        if (it == endIt) {
            break;
        }
        const auto   pos  = static_cast<std::size_t>(it - mappedImage.begin());
        std::int32_t disp = 0;
        std::memcpy(&disp, mappedImage.data() + pos + 3u, sizeof(disp));
        const auto leaTarget = static_cast<std::int64_t>(pos + 7u) + disp;
        if (leaTarget == static_cast<std::int64_t>(strRva) && mappedImage[pos + 7u] == 0xE8u) {
            std::int32_t cdisp = 0;
            std::memcpy(&cdisp, mappedImage.data() + pos + 8u, sizeof(cdisp));
            const auto callTarget = static_cast<std::int64_t>(pos + 12u) + cdisp;
            if (callTarget >= static_cast<std::int64_t>(textRva) && callTarget + 16 < static_cast<std::int64_t>(textEnd)) {
                const auto tgtU32 = static_cast<std::uint32_t>(callTarget);
                if (uniqueTarget == 0) {
                    uniqueTarget = tgtU32;
                } else if (uniqueTarget != tgtU32) {
                    ambiguous = true;
                    break;
                }
                ++callsites;
            }
        }
        ++it;
    }

    if (ambiguous || uniqueTarget == 0 || callsites == 0) {
        return out;
    }

    std::uint32_t bodyRva = uniqueTarget;
    if (mappedImage[bodyRva] == 0xE9u && bodyRva + 5u <= textEnd) {
        std::int32_t jdisp = 0;
        std::memcpy(&jdisp, mappedImage.data() + bodyRva + 1u, sizeof(jdisp));
        const auto jumped = static_cast<std::int64_t>(bodyRva + 5u) + jdisp;
        if (jumped >= static_cast<std::int64_t>(textRva) && jumped + 16 < static_cast<std::int64_t>(textEnd)) {
            bodyRva = static_cast<std::uint32_t>(jumped);
        }
    }

    if (!isExpectedGetenvPrologue(mappedImage, bodyRva)) {
        return out;
    }

    out.getenvStub             = baseAddress + static_cast<std::uintptr_t>(uniqueTarget);
    out.getenvBody             = baseAddress + static_cast<std::uintptr_t>(bodyRva);
    out.v8ThreadCheckCallsites = callsites;
    return out;
}

auto QqntEnvResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<QqntEnvTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid QQNT module range");
    }
    const auto view = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolve(view, moduleBase);
}

}
