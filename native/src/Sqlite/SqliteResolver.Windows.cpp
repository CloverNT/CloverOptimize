#include "CloverOptimize/Sqlite/SqliteResolver.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>
#include <string_view>
#include <vector>

namespace CloverOptimize::Sqlite {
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

    struct SectionSpan {
        std::uint32_t rva{0};
        std::uint32_t size{0};

        [[nodiscard]] auto valid() const noexcept -> bool {
            return rva != 0 && size != 0;
        }

        [[nodiscard]] auto contains(const std::uint32_t addr) const noexcept -> bool {
            return addr >= rva && addr < rva + size;
        }
    };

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

    [[nodiscard]] auto findBytes(const std::span<const std::uint8_t> haystack,
                                 const std::size_t                   start,
                                 const std::size_t                   end,
                                 const std::span<const std::uint8_t> needle) noexcept -> std::optional<std::size_t> {
        if (needle.empty() || start >= end || end > haystack.size() || needle.size() > end - start) {
            return std::nullopt;
        }
        const auto beginIt = haystack.begin() + static_cast<std::ptrdiff_t>(start);
        const auto endIt   = haystack.begin() + static_cast<std::ptrdiff_t>(end);
        const auto it      = std::search(beginIt, endIt, needle.begin(), needle.end());
        if (it == endIt) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(it - haystack.begin());
    }

    [[nodiscard]] auto findNullTerminatedString(const std::span<const std::uint8_t> image,
                                                const SectionSpan                   sec,
                                                const std::string_view              str) noexcept
            -> std::optional<std::uint32_t> {
        std::vector<std::uint8_t> needle(str.size() + 1u);
        std::memcpy(needle.data(), str.data(), str.size());
        needle[str.size()] = 0u;
        const std::size_t end = std::min<std::size_t>(image.size(), static_cast<std::size_t>(sec.rva) + sec.size);
        const auto        pos = findBytes(image, sec.rva, end, needle);
        if (!pos) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(*pos);
    }

    [[nodiscard]] auto findRipLeaRefs(const std::span<const std::uint8_t> image,
                                      const SectionSpan                   text,
                                      const std::uint32_t                 targetRva) -> std::vector<std::uint32_t> {
        std::vector<std::uint32_t> refs;
        const std::size_t          end = std::min<std::size_t>(image.size(), static_cast<std::size_t>(text.rva) + text.size);
        if (end < static_cast<std::size_t>(text.rva) + 7u) {
            return refs;
        }
        for (std::size_t i = text.rva; i + 7u <= end; ++i) {
            const std::uint8_t b0 = image[i];
            if ((b0 != 0x48u && b0 != 0x4Cu) || image[i + 1u] != 0x8Du) {
                continue;
            }
            if ((image[i + 2u] & 0xC7u) != 0x05u) {
                continue;
            }
            std::int32_t disp = 0;
            std::memcpy(&disp, image.data() + i + 3u, sizeof(disp));
            const auto resolved = static_cast<std::uint32_t>(static_cast<std::int64_t>(i + 7u) + disp);
            if (resolved == targetRva) {
                refs.push_back(static_cast<std::uint32_t>(i));
            }
        }
        return refs;
    }

    [[nodiscard]] auto decodeCallTarget(const std::span<const std::uint8_t> image,
                                        const SectionSpan                   text,
                                        const std::uint32_t                 callRva) noexcept
            -> std::optional<std::uint32_t> {
        if (static_cast<std::size_t>(callRva) + 5u > image.size() || image[callRva] != 0xE8u) {
            return std::nullopt;
        }
        std::int32_t disp = 0;
        std::memcpy(&disp, image.data() + callRva + 1u, sizeof(disp));
        const auto tgt = static_cast<std::uint32_t>(static_cast<std::int64_t>(callRva + 5u) + disp);
        if (!text.contains(tgt)) {
            return std::nullopt;
        }
        return tgt;
    }

    [[nodiscard]] auto followJmpStub(const std::span<const std::uint8_t> image,
                                     const SectionSpan                   text,
                                     const std::uint32_t                 rva) noexcept -> std::uint32_t {
        if (static_cast<std::size_t>(rva) + 5u <= image.size() && image[rva] == 0xE9u) {
            std::int32_t disp = 0;
            std::memcpy(&disp, image.data() + rva + 1u, sizeof(disp));
            const auto tgt = static_cast<std::uint32_t>(static_cast<std::int64_t>(rva + 5u) + disp);
            if (text.contains(tgt)) {
                return tgt;
            }
        }
        return rva;
    }

    [[nodiscard]] auto hasValidPrologue(const std::span<const std::uint8_t> image, const std::uint32_t rva) noexcept
            -> bool {
        if (static_cast<std::size_t>(rva) + 8u > image.size()) {
            return false;
        }
        const std::uint8_t b0 = image[rva];

        return b0 == 0x40u || b0 == 0x41u || b0 == 0x48u || b0 == 0x53u || b0 == 0x55u || b0 == 0x56u || b0 == 0x57u;
    }

}

auto SqliteResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t baseAddress)
        -> std::expected<SqliteTargets, std::string> {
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

    SqliteTargets out{};
    out.machine = fh->machine;

    if (fh->machine != kMachineAmd64) {
        return out;
    }

    SectionSpan       text{};
    SectionSpan       rdata{};
    const std::size_t secOff = ntOff + 24u + fh->sizeOfOptionalHeader;
    for (std::uint16_t i = 0; i < fh->numberOfSections; ++i) {
        const auto sec = readPod<PeSectionHeader>(mappedImage, secOff + static_cast<std::size_t>(i) * sizeof(PeSectionHeader));
        if (!sec) {
            break;
        }
        const std::size_t rawLen = strnlen(sec->name, 8u);
        const std::string_view name(sec->name, rawLen);
        const std::uint32_t clampedSize = static_cast<std::uint32_t>(
                std::min<std::size_t>(sec->virtualSize,
                                      sec->virtualAddress < mappedImage.size() ? mappedImage.size() - sec->virtualAddress : 0u));
        if (name == ".text") {
            text = {.rva = sec->virtualAddress, .size = clampedSize};
        } else if (name == ".rdata") {
            rdata = {.rva = sec->virtualAddress, .size = clampedSize};
        }
    }

    if (!text.valid() || !rdata.valid()) {
        return std::unexpected("missing .text or .rdata section");
    }

    auto toVa = [baseAddress](const std::uint32_t rva) noexcept -> std::uintptr_t {
        return rva == 0 ? 0u : (baseAddress + static_cast<std::uintptr_t>(rva));
    };

    if (const auto sOpen = findNullTerminatedString(mappedImage, rdata, "open database {} failed[{}]:{}")) {
        static constexpr std::array<std::uint8_t, 8> kOpenCallPat{
                0x6Au, 0x06u, 0x41u, 0x58u, 0x45u, 0x31u, 0xC9u, 0xE8u};
        for (const auto ref: findRipLeaRefs(mappedImage, text, *sOpen)) {
            if (ref < text.rva + 0x100u) {
                continue;
            }
            if (const auto pos = findBytes(mappedImage, ref - 0x100u, ref, kOpenCallPat)) {
                const auto callRva = static_cast<std::uint32_t>(*pos + 7u);
                if (const auto stub = decodeCallTarget(mappedImage, text, callRva)) {
                    const auto body = followJmpStub(mappedImage, text, *stub);
                    if (hasValidPrologue(mappedImage, body)) {
                        out.ntSqlite.openDatabase = toVa(body);
                        break;
                    }
                }
            }
        }
    }

    if (const auto sWal = findNullTerminatedString(mappedImage, rdata, "PRAGMA journal_mode=WAL")) {
        static constexpr std::array<std::uint8_t, 5> kWalPrepPat{0x6Au, 0x17u, 0x41u, 0x58u, 0xE8u};
        static constexpr std::array<std::uint8_t, 6> kBusyPat{0xBAu, 0x10u, 0x27u, 0x00u, 0x00u, 0xE8u};
        for (const auto ref: findRipLeaRefs(mappedImage, text, *sWal)) {
            if (out.ntSqlite.prepareV2 == 0) {
                const std::size_t end = std::min<std::size_t>(mappedImage.size(), static_cast<std::size_t>(ref) + 0x24u);
                if (const auto pos = findBytes(mappedImage, ref, end, kWalPrepPat)) {
                    if (const auto tgt = decodeCallTarget(mappedImage, text, static_cast<std::uint32_t>(*pos + 4u));
                        tgt && hasValidPrologue(mappedImage, *tgt)) {
                        out.ntSqlite.prepareV2 = toVa(*tgt);
                    }
                }
            }
            if (out.ntSqlite.busyTimeout == 0) {
                const std::size_t end = std::min<std::size_t>(mappedImage.size(), static_cast<std::size_t>(ref) + 0x700u);
                if (const auto pos = findBytes(mappedImage, ref, end, kBusyPat)) {
                    if (const auto tgt = decodeCallTarget(mappedImage, text, static_cast<std::uint32_t>(*pos + 5u));
                        tgt && hasValidPrologue(mappedImage, *tgt)) {
                        out.ntSqlite.busyTimeout = toVa(*tgt);
                    }
                }
            }
        }
    }

    if (const auto sCfs = findNullTerminatedString(mappedImage, rdata, "PRAGMA checkpoint_fullfsync=ON;")) {
        static constexpr std::array<std::uint8_t, 7> kExecCallPat{0x45u, 0x31u, 0xC0u, 0x45u, 0x31u, 0xC9u, 0xE8u};
        for (const auto ref: findRipLeaRefs(mappedImage, text, *sCfs)) {
            const std::size_t end = std::min<std::size_t>(mappedImage.size(), static_cast<std::size_t>(ref) + 0x1A0u);
            if (const auto pos = findBytes(mappedImage, ref, end, kExecCallPat)) {
                const auto execCallRva = static_cast<std::uint32_t>(*pos + 6u);
                if (const auto tgt = decodeCallTarget(mappedImage, text, execCallRva);
                    tgt && hasValidPrologue(mappedImage, *tgt)) {
                    out.ntSqlite.exec = toVa(*tgt);

                    std::size_t       foundCalls = 0;
                    const std::size_t postEnd    = std::min<std::size_t>(mappedImage.size(), execCallRva + 0x40u);
                    for (std::size_t k = execCallRva + 5u; k + 5u <= postEnd; ++k) {
                        if (mappedImage[k] == 0xE8u) {
                            if (const auto subTgt = decodeCallTarget(mappedImage, text, static_cast<std::uint32_t>(k))) {
                                ++foundCalls;
                                if (foundCalls == 2u && hasValidPrologue(mappedImage, *subTgt)) {
                                    out.ntSqlite.freeFn = toVa(*subTgt);
                                    break;
                                }
                            }
                        }
                    }
                    break;
                }
            }
        }
    }

    if (const auto sSync = findNullTerminatedString(mappedImage, rdata, "PRAGMA synchronous=FULL;")) {
        static constexpr std::array<std::uint8_t, 7> kExecCallPat{0x45u, 0x31u, 0xC0u, 0x45u, 0x31u, 0xC9u, 0xE8u};
        for (const auto ref: findRipLeaRefs(mappedImage, text, *sSync)) {
            const std::size_t end = std::min<std::size_t>(mappedImage.size(), static_cast<std::size_t>(ref) + 0x28u);
            if (const auto pos = findBytes(mappedImage, ref, end, kExecCallPat)) {
                if (const auto tgt = decodeCallTarget(mappedImage, text, static_cast<std::uint32_t>(*pos + 6u));
                    tgt && hasValidPrologue(mappedImage, *tgt)) {
                    const auto va = toVa(*tgt);
                    if (va != out.ntSqlite.exec) {
                        out.stdSqlite.exec = va;
                        break;
                    }
                }
            }
        }
    }

    if (const auto sOpenB = findNullTerminatedString(mappedImage, rdata, "OpenDB sqlite3_open_v2 failed:{}")) {
        for (const auto ref: findRipLeaRefs(mappedImage, text, *sOpenB)) {
            if (ref < text.rva + 0x60u) {
                continue;
            }
            for (std::uint32_t k = ref - 0x60u; k + 5u <= ref - 0x18u; ++k) {
                if (mappedImage[k] != 0xE8u) {
                    continue;
                }
                const auto stub = decodeCallTarget(mappedImage, text, k);
                if (!stub || static_cast<std::size_t>(*stub) + 5u > mappedImage.size() || mappedImage[*stub] != 0xE9u) {
                    continue;
                }
                const auto body = followJmpStub(mappedImage, text, *stub);
                if (body != *stub && hasValidPrologue(mappedImage, body) && toVa(body) != out.ntSqlite.openDatabase) {
                    out.stdSqlite.openDatabase = toVa(body);
                    break;
                }
            }
            if (out.stdSqlite.openDatabase != 0) {
                break;
            }
        }
    }

    {
        static constexpr std::array<std::uint8_t, 8> kCloseStub{0x31u, 0xD2u, 0xE9u, 0x09u, 0x00u, 0x00u, 0x00u, 0xCCu};
        static constexpr std::array<std::uint8_t, 6> kCloseV2Stub{0xBAu, 0x01u, 0x00u, 0x00u, 0x00u, 0xE9u};

        std::vector<std::pair<std::uint32_t, std::uint32_t>> closePairs;
        const std::size_t                                    textEnd =
                std::min<std::size_t>(mappedImage.size(), static_cast<std::size_t>(text.rva) + text.size);
        std::size_t pos = text.rva;
        while (pos + 0x120u <= textEnd) {
            const auto hit = findBytes(mappedImage, pos, textEnd - 0x100u, kCloseStub);
            if (!hit) {
                break;
            }
            pos = *hit + 1u;
            const auto closeRva      = static_cast<std::uint32_t>(*hit);
            const auto closeImplRva  = closeRva + 16u;
            const auto v2SearchEnd   = std::min<std::size_t>(textEnd, closeRva + 0x120u);
            if (const auto v2Pos = findBytes(mappedImage, closeImplRva, v2SearchEnd, kCloseV2Stub)) {
                if (*v2Pos + 10u <= mappedImage.size()) {
                    std::int32_t disp = 0;
                    std::memcpy(&disp, mappedImage.data() + *v2Pos + 6u, sizeof(disp));
                    const auto target = static_cast<std::uint32_t>(static_cast<std::int64_t>(*v2Pos + 10u) + disp);
                    if (target == closeImplRva) {
                        closePairs.emplace_back(closeRva, static_cast<std::uint32_t>(*v2Pos));
                    }
                }
            }
        }

        auto assignNearestClose = [&](SqliteEngineTargets& eng) {
            const std::uintptr_t anchorVa = eng.openDatabase != 0 ? eng.openDatabase : eng.exec;
            if (anchorVa == 0 || closePairs.empty()) {
                return;
            }
            const auto anchorRva = static_cast<std::uint32_t>(anchorVa - baseAddress);
            std::size_t bestIdx  = closePairs.size();
            std::uint32_t bestDist = 0x10000u;
            for (std::size_t i = 0; i < closePairs.size(); ++i) {
                const std::uint32_t cRva = closePairs[i].first;
                const std::uint32_t dist = cRva > anchorRva ? (cRva - anchorRva) : (anchorRva - cRva);
                if (dist < bestDist) {
                    bestDist = dist;
                    bestIdx  = i;
                }
            }
            if (bestIdx < closePairs.size()) {
                const std::uint32_t closeRva     = closePairs[bestIdx].first;
                const std::uint32_t closeImplRva = closeRva + 16u;
                if (hasValidPrologue(mappedImage, closeImplRva)) {
                    eng.closeImpl = toVa(closeImplRva);
                }
                eng.close   = toVa(closeRva);
                eng.closeV2 = toVa(closePairs[bestIdx].second);
            }
        };

        assignNearestClose(out.ntSqlite);
        assignNearestClose(out.stdSqlite);
    }

    return out;
}

auto SqliteResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<SqliteTargets, std::string> {
    if (moduleBase == 0 || moduleSize < 0x1000u) {
        return std::unexpected("invalid live wrapper.node module span");
    }
    const auto span = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(moduleBase), moduleSize);
    return resolve(span, moduleBase);
}

}
