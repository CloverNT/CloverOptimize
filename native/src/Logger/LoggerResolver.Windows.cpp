#include "CloverOptimize/Logger/LoggerResolver.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <string_view>

namespace CloverOptimize::Logger {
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

    struct PeDataDirectory {
        std::uint32_t virtualAddress;
        std::uint32_t size;
    };

    struct PeImportDescriptor {
        std::uint32_t originalFirstThunk;
        std::uint32_t timeDateStamp;
        std::uint32_t forwarderChain;
        std::uint32_t name;
        std::uint32_t firstThunk;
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

    [[nodiscard]] auto findFunctionStartFromPdata(const std::span<const std::uint8_t> image,
                                                  const std::uint32_t                 pdataRva,
                                                  const std::uint32_t                 pdataSize,
                                                  const std::uint32_t                 targetRva) noexcept -> std::uint32_t {
        if (pdataRva == 0 || pdataSize < sizeof(PeRuntimeFunction)) {
            return 0;
        }
        const std::size_t count = pdataSize / sizeof(PeRuntimeFunction);
        std::size_t       lo    = 0;
        std::size_t       hi    = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2u;
            const auto        rf  = readPod<PeRuntimeFunction>(
                    image, static_cast<std::size_t>(pdataRva) + mid * sizeof(PeRuntimeFunction));
            if (!rf) {
                return 0;
            }
            if (targetRva < rf->beginAddress) {
                hi = mid;
            } else if (targetRva >= rf->endAddress) {
                lo = mid + 1u;
            } else {
                return rf->beginAddress;
            }
        }
        return 0;
    }

    void resolveNapiIatSlots(const std::span<const std::uint8_t> image,
                             const std::size_t                   ntOff,
                             const std::uintptr_t                baseAddress,
                             LoggerTargets&                      out) noexcept {

        const auto impDir = readPod<PeDataDirectory>(image, ntOff + 24u + 120u);
        if (!impDir || impDir->virtualAddress == 0 || impDir->size < sizeof(PeImportDescriptor)) {
            return;
        }

        for (std::size_t off = impDir->virtualAddress;
             off + sizeof(PeImportDescriptor) <= image.size() &&
             off < static_cast<std::size_t>(impDir->virtualAddress) + impDir->size;
             off += sizeof(PeImportDescriptor)) {
            const auto desc = readPod<PeImportDescriptor>(image, off);
            if (!desc || (desc->originalFirstThunk == 0 && desc->firstThunk == 0)) {
                break;
            }
            const std::uint32_t lookupRva = desc->originalFirstThunk != 0 ? desc->originalFirstThunk : desc->firstThunk;
            const std::uint32_t iatRva    = desc->firstThunk;
            if (lookupRva == 0 || iatRva == 0) {
                continue;
            }

            for (std::size_t idx = 0;; ++idx) {
                const auto thunk = readPod<std::uint64_t>(image, static_cast<std::size_t>(lookupRva) + idx * 8u);
                if (!thunk || *thunk == 0) {
                    break;
                }
                if ((*thunk & (std::uint64_t{1} << 63)) != 0) {
                    continue;
                }
                const auto nameRva = static_cast<std::size_t>(static_cast<std::uint32_t>(*thunk)) + 2u;
                if (nameRva + 16u >= image.size()) {
                    continue;
                }
                const char* const symName = reinterpret_cast<const char*>(image.data() + nameRva);
                const std::size_t maxLen  = std::min<std::size_t>(64u, image.size() - nameRva);
                const std::string_view sv(symName, strnlen(symName, maxLen));
                const std::uintptr_t   slotVa = baseAddress + static_cast<std::uintptr_t>(iatRva) + idx * 8u;
                if (sv == "napi_get_cb_info") {
                    out.napiGetCbInfoSlot = slotVa;
                } else if (sv == "napi_get_value_int32") {
                    out.napiGetValueInt32Slot = slotVa;
                }
                if (out.napiGetCbInfoSlot != 0 && out.napiGetValueInt32Slot != 0) {
                    return;
                }
            }
        }
    }

}

auto LoggerResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t baseAddress)
        -> std::expected<LoggerTargets, std::string> {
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

    LoggerTargets out{};
    out.machine = fh->machine;
    if (fh->machine != kMachineAmd64) {
        return out;
    }

    std::uint32_t     textRva   = 0;
    std::uint32_t     textSize  = 0;
    std::uint32_t     rdataRva  = 0;
    std::uint32_t     rdataSize = 0;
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
        } else if (secName == ".rdata") {
            rdataRva  = sec->virtualAddress;
            rdataSize = clampedSz;
        } else if (secName == ".pdata") {
            pdataRva  = sec->virtualAddress;
            pdataSize = clampedSz;
        }
    }

    if (textRva == 0 || textSize < 32u) {
        return std::unexpected("missing .text section");
    }

    static constexpr std::array<std::uint8_t, 8>  kPrefix{0x56u, 0x48u, 0x83u, 0xECu, 0x20u, 0x89u, 0xCEu, 0xE8u};
    static constexpr std::array<std::uint8_t, 11> kSuffix{
            0x39u, 0xF0u, 0x0Fu, 0x9Eu, 0xC0u, 0x48u, 0x83u, 0xC4u, 0x20u, 0x5Eu, 0xC3u};

    const std::size_t textEnd = static_cast<std::size_t>(textRva) + textSize;
    std::uint32_t     hitIsEn = 0;
    std::uint32_t     hitLvl  = 0;
    std::size_t       matches = 0;

    auto       it    = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
    const auto endIt = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd - 23u);
    while (it < endIt) {
        it = std::search(it, endIt, kPrefix.begin(), kPrefix.end());
        if (it == endIt) {
            break;
        }
        const auto pos = static_cast<std::size_t>(it - mappedImage.begin());
        if (std::equal(kSuffix.begin(), kSuffix.end(), mappedImage.begin() + static_cast<std::ptrdiff_t>(pos + 12u))) {
            std::int32_t disp = 0;
            std::memcpy(&disp, mappedImage.data() + pos + 8u, sizeof(disp));
            const auto targetRva = static_cast<std::uint32_t>(static_cast<std::int64_t>(pos + 12u) + disp);
            if (targetRva >= textRva && static_cast<std::size_t>(targetRva) + 8u <= textEnd) {
                hitIsEn = static_cast<std::uint32_t>(pos);
                hitLvl  = targetRva;
                ++matches;
            }
        }
        ++it;
    }

    if (matches == 1u) {
        out.isEnabledFor = baseAddress + static_cast<std::uintptr_t>(hitIsEn);
        out.xloggerLevel = baseAddress + static_cast<std::uintptr_t>(hitLvl);
    }

    if (rdataRva != 0 && rdataSize >= 64u && pdataRva != 0) {
        static constexpr char kSendLogAssert[] =
                "assertion (argc == 3) failed: NodeIKernelNodeMiscService::sendLog needs 3 arguments";
        const auto rBegin  = mappedImage.begin() + static_cast<std::ptrdiff_t>(rdataRva);
        const auto rEnd    = rBegin + static_cast<std::ptrdiff_t>(rdataSize);
        const auto patSpan = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(kSendLogAssert), sizeof(kSendLogAssert));
        if (const auto sIt = std::search(rBegin, rEnd, patSpan.begin(), patSpan.end()); sIt != rEnd) {
            const auto                    strRva   = static_cast<std::uint32_t>(sIt - mappedImage.begin());
            std::uint32_t                 sendFn   = 0;
            std::size_t                   sendHits = 0;
            static constexpr std::uint8_t kLeaR8[3]{0x4Cu, 0x8Du, 0x05u};
            auto                          tIt  = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
            const auto                    tEnd = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd - 7u);
            while (tIt < tEnd) {
                tIt = std::search(tIt, tEnd, std::begin(kLeaR8), std::end(kLeaR8));
                if (tIt == tEnd) {
                    break;
                }
                const auto   pos  = static_cast<std::size_t>(tIt - mappedImage.begin());
                std::int32_t disp = 0;
                std::memcpy(&disp, mappedImage.data() + pos + 3u, sizeof(disp));
                if (static_cast<std::int64_t>(pos + 7u) + disp == static_cast<std::int64_t>(strRva)) {
                    const std::uint32_t fnStart =
                            findFunctionStartFromPdata(mappedImage, pdataRva, pdataSize, static_cast<std::uint32_t>(pos));
                    if (fnStart != 0 && mappedImage[fnStart] == 0x55u) {
                        sendFn = fnStart;
                        ++sendHits;
                    }
                }
                ++tIt;
            }
            if (sendHits == 1u && sendFn != 0) {
                out.sendLog = baseAddress + static_cast<std::uintptr_t>(sendFn);
                resolveNapiIatSlots(mappedImage, ntOff, baseAddress, out);
            }
        }

        static constexpr char kNotifyMemberFmt[] =
                "GroupMemberNewExtInfoManager::NotifyMemberInfo member detail info:\n{}";
        const auto fmtSpan = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(kNotifyMemberFmt), sizeof(kNotifyMemberFmt));
        if (const auto fmtIt = std::search(rBegin, rEnd, fmtSpan.begin(), fmtSpan.end()); fmtIt != rEnd) {
            const auto                    fmtRva    = static_cast<std::uint32_t>(fmtIt - mappedImage.begin());
            static constexpr std::uint8_t kLeaRax[3]{0x48u, 0x8Du, 0x05u};
            std::size_t                   leaPos    = 0;
            std::size_t                   leaHits   = 0;
            auto                          tIt       = mappedImage.begin() + static_cast<std::ptrdiff_t>(textRva);
            const auto                    tEnd      = mappedImage.begin() + static_cast<std::ptrdiff_t>(textEnd - 7u);
            while (tIt < tEnd) {
                tIt = std::search(tIt, tEnd, std::begin(kLeaRax), std::end(kLeaRax));
                if (tIt == tEnd) {
                    break;
                }
                const auto   pos  = static_cast<std::size_t>(tIt - mappedImage.begin());
                std::int32_t disp = 0;
                std::memcpy(&disp, mappedImage.data() + pos + 3u, sizeof(disp));
                if (static_cast<std::int64_t>(pos + 7u) + disp == static_cast<std::int64_t>(fmtRva)) {
                    leaPos = pos;
                    ++leaHits;
                }
                ++tIt;
            }

            if (leaHits == 1u && leaPos > textRva + 0x40u && leaPos + 0x28u <= textEnd) {

                static constexpr std::array<std::uint8_t, 5> kMovEcx1{0xB9u, 0x01u, 0x00u, 0x00u, 0x00u};
                const auto afterBegin = mappedImage.begin() + static_cast<std::ptrdiff_t>(leaPos);
                const auto afterEnd   = afterBegin + 0x28;
                const bool hasLevel1  = std::search(afterBegin, afterEnd, kMovEcx1.begin(), kMovEcx1.end()) != afterEnd;

                static constexpr std::array<std::uint8_t, 12> kCallToString{
                        0x48u, 0x8Du, 0x7Cu, 0x24u, 0x30u, 0x48u, 0x89u, 0xF9u, 0x48u, 0x89u, 0xF2u, 0xE8u};
                const auto beforeBegin = mappedImage.begin() + static_cast<std::ptrdiff_t>(leaPos - 0x40u);
                const auto beforeEnd   = mappedImage.begin() + static_cast<std::ptrdiff_t>(leaPos);
                const auto callSeqIt   = std::search(beforeBegin, beforeEnd, kCallToString.begin(), kCallToString.end());

                if (hasLevel1 && callSeqIt != beforeEnd) {
                    const auto   callOff = static_cast<std::size_t>(callSeqIt - mappedImage.begin()) + 11u;
                    std::int32_t disp    = 0;
                    std::memcpy(&disp, mappedImage.data() + callOff + 1u, sizeof(disp));
                    const auto tgt64 = static_cast<std::int64_t>(callOff + 5u) + disp;
                    if (tgt64 >= static_cast<std::int64_t>(textRva) &&
                        tgt64 + 16 <= static_cast<std::int64_t>(textEnd)) {
                        const auto tgtRva = static_cast<std::uint32_t>(tgt64);
                        const auto fnStart =
                                findFunctionStartFromPdata(mappedImage, pdataRva, pdataSize, tgtRva);
                        if (fnStart == tgtRva && mappedImage[tgtRva] == 0x55u) {

                            std::size_t callerCount = 0;
                            const auto* textPtr     = mappedImage.data() + textRva;
                            const auto  scanLen     = static_cast<std::size_t>(textSize) - 5u;
                            for (std::size_t i = 0; i < scanLen; ++i) {
                                if (textPtr[i] == 0xE8u) {
                                    std::int32_t d = 0;
                                    std::memcpy(&d, textPtr + i + 1u, sizeof(d));
                                    if (static_cast<std::int64_t>(textRva + i + 5u) + d == tgt64) {
                                        ++callerCount;
                                        if (callerCount > 1u) {
                                            break;
                                        }
                                    }
                                }
                            }
                            if (callerCount == 1u) {
                                out.notifyMemberInfoToString = baseAddress + static_cast<std::uintptr_t>(tgtRva);
                            }
                        }
                    }
                }
            }
        }
    }

    return out;
}

auto LoggerResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<LoggerTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid wrapper module range");
    }
    const auto view = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolve(view, moduleBase);
}

}
