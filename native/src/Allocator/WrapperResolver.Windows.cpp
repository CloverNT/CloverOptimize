#include "CloverOptimize/Allocator/WrapperResolver.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverOptimize::Allocator {
namespace {

    constexpr std::uint16_t kPeDosMagic    = 0x5A4Du;
    constexpr std::uint32_t kPeNtSignature = 0x00004550u;
    constexpr std::uint16_t kPeOptMagic64  = 0x020Bu;
    constexpr std::uint16_t kMachineAmd64  = 0x8664u;
    constexpr std::uint16_t kMachineArm64  = 0xAA64u;
    constexpr std::size_t   kDirImport     = 1;
    constexpr std::size_t   kDirException  = 3;
    constexpr std::size_t   kDirTls        = 9;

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

    struct PeOptionalHeader64 {
        std::uint16_t   magic;
        std::uint8_t    majorLinkerVersion;
        std::uint8_t    minorLinkerVersion;
        std::uint32_t   sizeOfCode;
        std::uint32_t   sizeOfInitializedData;
        std::uint32_t   sizeOfUninitializedData;
        std::uint32_t   addressOfEntryPoint;
        std::uint32_t   baseOfCode;
        std::uint64_t   imageBase;
        std::uint32_t   sectionAlignment;
        std::uint32_t   fileAlignment;
        std::uint16_t   majorOsVersion;
        std::uint16_t   minorOsVersion;
        std::uint16_t   majorImageVersion;
        std::uint16_t   minorImageVersion;
        std::uint16_t   majorSubsystemVersion;
        std::uint16_t   minorSubsystemVersion;
        std::uint32_t   win32VersionValue;
        std::uint32_t   sizeOfImage;
        std::uint32_t   sizeOfHeaders;
        std::uint32_t   checkSum;
        std::uint16_t   subsystem;
        std::uint16_t   dllCharacteristics;
        std::uint64_t   sizeOfStackReserve;
        std::uint64_t   sizeOfStackCommit;
        std::uint64_t   sizeOfHeapReserve;
        std::uint64_t   sizeOfHeapCommit;
        std::uint32_t   loaderFlags;
        std::uint32_t   numberOfRvaAndSizes;
        PeDataDirectory dataDirectory[16];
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

    struct PeImportDescriptor {
        std::uint32_t originalFirstThunk;
        std::uint32_t timeDateStamp;
        std::uint32_t forwarderChain;
        std::uint32_t name;
        std::uint32_t firstThunk;
    };

    struct PeTlsDirectory64 {
        std::uint64_t startAddressOfRawData;
        std::uint64_t endAddressOfRawData;
        std::uint64_t addressOfIndex;
        std::uint64_t addressOfCallBacks;
        std::uint32_t sizeOfZeroFill;
        std::uint32_t characteristics;
    };

    struct RuntimeFunctionX64 {
        std::uint32_t beginAddress;
        std::uint32_t endAddress;
        std::uint32_t unwindData;
    };

    struct RuntimeFunctionArm64 {
        std::uint32_t beginAddress;
        std::uint32_t unwindData;
    };
#pragma pack(pop)

    struct FuncRange {
        std::uint32_t begin{0};
        std::uint32_t end{0};
    };

    struct SectionSpan {
        std::uint32_t rva{0};
        std::uint32_t size{0};

        [[nodiscard]] auto contains(const std::uint32_t addr) const noexcept -> bool {
            return addr >= rva && addr < rva + size;
        }
    };

    struct KernelHeapIat {
        std::uint32_t heapAlloc{0};
        std::uint32_t heapFree{0};
        std::uint32_t heapReAlloc{0};
        std::uint32_t heapSize{0};
    };

    struct ParsedPe {
        std::span<const std::uint8_t> image;
        std::uint16_t                 machine{0};
        std::uint64_t                 preferredImageBase{0};
        SectionSpan                   text;
        SectionSpan                   rdata;
        SectionSpan                   data;
        std::vector<FuncRange>        functions;
        KernelHeapIat                 iat;
        std::size_t                   tlsCallbackCount{0};

        template <class T>
        [[nodiscard]] auto readAt(const std::uint32_t rva) const noexcept -> std::optional<T> {
            if (static_cast<std::size_t>(rva) + sizeof(T) > image.size()) {
                return std::nullopt;
            }
            T val{};
            std::memcpy(&val, image.data() + rva, sizeof(T));
            return val;
        }

        [[nodiscard]] auto readCString(const std::uint32_t rva, const std::size_t maxLen = 256) const noexcept
                -> std::string_view {
            if (rva >= image.size()) {
                return {};
            }
            const auto* start = reinterpret_cast<const char*>(image.data() + rva);
            const auto  limit = std::min<std::size_t>(maxLen, image.size() - rva);
            const auto* end   = static_cast<const char*>(std::memchr(start, '\0', limit));
            if (end == nullptr) {
                return {};
            }
            return std::string_view{start, static_cast<std::size_t>(end - start)};
        }

        [[nodiscard]] auto findFunction(const std::uint32_t rva) const noexcept -> std::optional<FuncRange> {
            const auto it = std::ranges::upper_bound(functions, rva, {}, &FuncRange::begin);
            if (it == functions.begin()) {
                return std::nullopt;
            }
            const auto& fn = *std::prev(it);
            if (rva >= fn.begin && rva < fn.end) {
                return fn;
            }
            return std::nullopt;
        }

        [[nodiscard]] auto findAsciiStringInRdata(const std::string_view needle) const noexcept
                -> std::optional<std::uint32_t> {
            if (rdata.size == 0 || needle.empty()) {
                return std::nullopt;
            }
            const auto secEnd = std::min<std::size_t>(image.size(), static_cast<std::size_t>(rdata.rva) + rdata.size);
            const auto hay =
                    std::string_view{reinterpret_cast<const char*>(image.data() + rdata.rva), secEnd - rdata.rva};

            std::string fullNeedle;
            fullNeedle.reserve(needle.size() + 1);
            fullNeedle.append(needle);
            fullNeedle.push_back('\0');

            std::size_t pos = 0;
            while ((pos = hay.find(fullNeedle, pos)) != std::string_view::npos) {
                if (pos == 0 || hay[pos - 1] == '\0') {
                    return rdata.rva + static_cast<std::uint32_t>(pos);
                }
                ++pos;
            }
            return std::nullopt;
        }
    };

    [[nodiscard]] auto equalsIgnoreCase(std::string_view a, std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) {
            return false;
        }
        return std::ranges::equal(a, b, [](const char lhs, const char rhs) noexcept {
            return std::tolower(static_cast<unsigned char>(lhs)) == std::tolower(static_cast<unsigned char>(rhs));
        });
    }

    [[nodiscard]] auto signExtend(const std::uint64_t value, const unsigned bits) noexcept -> std::int64_t {
        const std::uint64_t mask = std::uint64_t{1} << (bits - 1);
        return static_cast<std::int64_t>((value ^ mask) - mask);
    }

    [[nodiscard]] auto parsePe(std::span<const std::uint8_t> image, const std::uintptr_t runtimeBase)
            -> std::expected<ParsedPe, std::string> {
        ParsedPe pe{};
        pe.image = image;

        const auto dos = pe.readAt<PeDosHeader>(0);
        if (!dos || dos->eMagic != kPeDosMagic || dos->eLfanew <= 0) {
            return std::unexpected("invalid PE DOS header");
        }

        const auto ntOff = static_cast<std::uint32_t>(dos->eLfanew);
        const auto sig   = pe.readAt<std::uint32_t>(ntOff);
        if (!sig || *sig != kPeNtSignature) {
            return std::unexpected("invalid PE NT signature");
        }

        const auto fileHdr = pe.readAt<PeFileHeader>(ntOff + 4);
        if (!fileHdr) {
            return std::unexpected("truncated PE file header");
        }
        pe.machine = fileHdr->machine;
        if (pe.machine != kMachineAmd64 && pe.machine != kMachineArm64) {
            return std::unexpected(std::format("unsupported PE machine {:#06x}", pe.machine));
        }

        const auto optHdr = pe.readAt<PeOptionalHeader64>(ntOff + 4 + sizeof(PeFileHeader));
        if (!optHdr || optHdr->magic != kPeOptMagic64) {
            return std::unexpected("expected 64-bit PE32+ image");
        }
        pe.preferredImageBase = optHdr->imageBase;

        const std::uint32_t secTableOff = ntOff + 4 + sizeof(PeFileHeader) + fileHdr->sizeOfOptionalHeader;
        for (std::uint16_t i = 0; i < fileHdr->numberOfSections; ++i) {
            const auto sec = pe.readAt<PeSectionHeader>(secTableOff + i * sizeof(PeSectionHeader));
            if (!sec) {
                break;
            }
            const auto secName  = std::string_view{sec->name, strnlen(sec->name, 8)};
            const auto spanSize = sec->virtualSize != 0 ? sec->virtualSize : sec->sizeOfRawData;
            if (secName == ".text") {
                pe.text = {sec->virtualAddress, spanSize};
            } else if (secName == ".rdata") {
                pe.rdata = {sec->virtualAddress, spanSize};
            } else if (secName == ".data") {
                pe.data = {sec->virtualAddress, spanSize};
            }
        }
        if (pe.text.size == 0 || pe.rdata.size == 0) {
            return std::unexpected("PE missing .text or .rdata section");
        }

        if (optHdr->numberOfRvaAndSizes > kDirException) {
            const auto& exc = optHdr->dataDirectory[kDirException];
            if (exc.virtualAddress != 0 && exc.size != 0) {
                if (pe.machine == kMachineAmd64) {
                    const std::size_t count = exc.size / sizeof(RuntimeFunctionX64);
                    pe.functions.reserve(count);
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto rf =
                                pe.readAt<RuntimeFunctionX64>(exc.virtualAddress + static_cast<std::uint32_t>(i * 12));
                        if (!rf || rf->beginAddress == 0 || rf->endAddress <= rf->beginAddress) {
                            continue;
                        }
                        pe.functions.push_back({rf->beginAddress, rf->endAddress});
                    }
                } else {
                    const std::size_t count = exc.size / sizeof(RuntimeFunctionArm64);
                    pe.functions.reserve(count);
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto rf =
                                pe.readAt<RuntimeFunctionArm64>(exc.virtualAddress + static_cast<std::uint32_t>(i * 8));
                        if (!rf || rf->beginAddress == 0) {
                            continue;
                        }
                        std::uint32_t lengthBytes = 0;
                        if ((rf->unwindData & 3u) != 0u) {
                            lengthBytes = ((rf->unwindData >> 2) & 0x7FFu) * 4u;
                        } else if (const auto xdata = pe.readAt<std::uint32_t>(rf->unwindData)) {
                            lengthBytes = (*xdata & 0x3FFFFu) * 4u;
                        }
                        if (lengthBytes != 0) {
                            pe.functions.push_back({rf->beginAddress, rf->beginAddress + lengthBytes});
                        }
                    }
                }
                std::ranges::sort(pe.functions, {}, &FuncRange::begin);
            }
        }
        if (pe.functions.empty()) {
            return std::unexpected("PE .pdata exception directory is empty");
        }

        if (optHdr->numberOfRvaAndSizes > kDirImport) {
            const auto& impDir = optHdr->dataDirectory[kDirImport];
            if (impDir.virtualAddress != 0) {
                for (std::uint32_t off = impDir.virtualAddress;; off += sizeof(PeImportDescriptor)) {
                    const auto desc = pe.readAt<PeImportDescriptor>(off);
                    if (!desc || (desc->name == 0 && desc->firstThunk == 0)) {
                        break;
                    }
                    const auto dllName = pe.readCString(desc->name);
                    if (!equalsIgnoreCase(dllName, "KERNEL32.dll")) {
                        continue;
                    }
                    const std::uint32_t lookupRva =
                            desc->originalFirstThunk != 0 ? desc->originalFirstThunk : desc->firstThunk;
                    for (std::uint32_t idx = 0;; ++idx) {
                        const auto thunk = pe.readAt<std::uint64_t>(lookupRva + idx * 8u);
                        if (!thunk || *thunk == 0) {
                            break;
                        }
                        if ((*thunk & (std::uint64_t{1} << 63)) != 0) {
                            continue;
                        }
                        const auto nameRva  = static_cast<std::uint32_t>(*thunk & 0x7FFFFFFFu) + 2u;
                        const auto funcName = pe.readCString(nameRva);
                        const auto iatSlot  = desc->firstThunk + idx * 8u;
                        if (funcName == "HeapAlloc") {
                            pe.iat.heapAlloc = iatSlot;
                        } else if (funcName == "HeapFree") {
                            pe.iat.heapFree = iatSlot;
                        } else if (funcName == "HeapReAlloc") {
                            pe.iat.heapReAlloc = iatSlot;
                        } else if (funcName == "HeapSize") {
                            pe.iat.heapSize = iatSlot;
                        }
                    }
                }
            }
        }

        if (optHdr->numberOfRvaAndSizes > kDirTls) {
            const auto& tlsDir = optHdr->dataDirectory[kDirTls];
            if (tlsDir.virtualAddress != 0) {
                if (const auto tls = pe.readAt<PeTlsDirectory64>(tlsDir.virtualAddress)) {
                    const std::uint64_t cbVa  = tls->addressOfCallBacks;
                    std::uint64_t       cbRva = 0;
                    if (cbVa >= runtimeBase && cbVa < runtimeBase + image.size()) {
                        cbRva = cbVa - runtimeBase;
                    } else if (cbVa >= pe.preferredImageBase && cbVa < pe.preferredImageBase + image.size()) {
                        cbRva = cbVa - pe.preferredImageBase;
                    }
                    if (cbRva != 0) {
                        for (std::size_t i = 0; i < 64; ++i) {
                            const auto entry = pe.readAt<std::uint64_t>(static_cast<std::uint32_t>(cbRva + i * 8));
                            if (!entry || *entry == 0) {
                                break;
                            }
                            ++pe.tlsCallbackCount;
                        }
                    }
                }
            }
        }

        return pe;
    }

    [[nodiscard]] auto followJmpThunksX64(const ParsedPe& pe, std::uint32_t rva, const int maxHops = 6) noexcept
            -> std::uint32_t {
        for (int hop = 0; hop < maxHops; ++hop) {
            if (!pe.text.contains(rva) || static_cast<std::size_t>(rva) + 5 > pe.image.size()) {
                break;
            }
            if (pe.image[rva] != 0xE9u) {
                break;
            }
            std::int32_t disp = 0;
            std::memcpy(&disp, pe.image.data() + rva + 1, sizeof(disp));
            const auto next = static_cast<std::int64_t>(rva) + 5 + disp;
            if (next <= 0 || static_cast<std::size_t>(next) >= pe.image.size()) {
                break;
            }
            rva = static_cast<std::uint32_t>(next);
        }
        return rva;
    }

    [[nodiscard]] auto funcReferencesRipTargetX64(const ParsedPe&     pe,
                                                  const FuncRange     fn,
                                                  const std::uint32_t targetRva,
                                                  const std::uint8_t  opcode) noexcept -> std::optional<std::uint32_t> {
        const auto end = std::min<std::size_t>(pe.image.size(), fn.end);
        for (std::size_t p = fn.begin; p + 7 <= end; ++p) {
            const std::uint8_t b0 = pe.image[p];
            if ((b0 == 0x48u || b0 == 0x4Cu) && pe.image[p + 1] == opcode && (pe.image[p + 2] & 0xC7u) == 0x05u) {
                std::int32_t disp = 0;
                std::memcpy(&disp, pe.image.data() + p + 3, sizeof(disp));
                const auto resolved = static_cast<std::int64_t>(p) + 7 + disp;
                if (resolved == static_cast<std::int64_t>(targetRva)) {
                    return static_cast<std::uint32_t>(p);
                }
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto funcCallsIatSlotX64(const ParsedPe& pe, const FuncRange fn, const std::uint32_t iatRva) noexcept
            -> std::optional<std::uint32_t> {
        if (iatRva == 0) {
            return std::nullopt;
        }
        const auto end = std::min<std::size_t>(pe.image.size(), fn.end);
        for (std::size_t p = fn.begin; p + 6 <= end; ++p) {
            if (pe.image[p] == 0xFFu && (pe.image[p + 1] == 0x15u || pe.image[p + 1] == 0x25u)) {
                std::int32_t disp = 0;
                std::memcpy(&disp, pe.image.data() + p + 2, sizeof(disp));
                const auto resolved = static_cast<std::int64_t>(p) + 6 + disp;
                if (resolved == static_cast<std::int64_t>(iatRva)) {
                    return static_cast<std::uint32_t>(p);
                }
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto
    funcCallsDirectX64(const ParsedPe& pe, const FuncRange fn, const std::uint32_t targetRva) noexcept -> bool {
        const auto end = std::min<std::size_t>(pe.image.size(), fn.end);
        for (std::size_t p = fn.begin; p + 5 <= end; ++p) {
            if (pe.image[p] == 0xE8u || pe.image[p] == 0xE9u) {
                std::int32_t disp = 0;
                std::memcpy(&disp, pe.image.data() + p + 1, sizeof(disp));
                const auto resolved = static_cast<std::int64_t>(p) + 5 + disp;
                if (resolved == static_cast<std::int64_t>(targetRva)) {
                    return true;
                }
            }
        }
        return false;
    }

    struct DispatcherCandidate {
        std::uint32_t fnBegin{0};
        std::uint32_t fallbackTarget{0};
        std::uint32_t tcmallocTarget{0};
    };

    [[nodiscard]] auto resolveX64(const ParsedPe& pe, const std::uintptr_t runtimeBase)
            -> std::expected<WrapperTargets, std::string> {
        WrapperTargets out{};
        out.machine          = pe.machine;
        out.imageBase        = runtimeBase;
        out.tlsCallbackCount = pe.tlsCallbackCount;

        const auto noTcStr = pe.findAsciiStringInRdata("--notcmalloc");
        if (!noTcStr) {
            return std::unexpected("wrapper.node does not contain '--notcmalloc' string (not TCMalloc build)");
        }
        const auto badAllocStr = pe.findAsciiStringInRdata("bad allocation");

        std::optional<FuncRange> isNoTcFn;
        const std::size_t        textEnd =
                std::min<std::size_t>(pe.image.size(), static_cast<std::size_t>(pe.text.rva) + pe.text.size);
        for (std::size_t p = pe.text.rva; p + 7 <= textEnd; ++p) {
            const std::uint8_t b0 = pe.image[p];
            if ((b0 == 0x48u || b0 == 0x4Cu) && pe.image[p + 1] == 0x8Du && (pe.image[p + 2] & 0xC7u) == 0x05u) {
                std::int32_t disp = 0;
                std::memcpy(&disp, pe.image.data() + p + 3, sizeof(disp));
                if (static_cast<std::int64_t>(p) + 7 + disp == static_cast<std::int64_t>(*noTcStr)) {
                    isNoTcFn = pe.findFunction(static_cast<std::uint32_t>(p));
                    if (isNoTcFn) {
                        break;
                    }
                }
            }
        }
        if (!isNoTcFn) {
            return std::unexpected("failed to locate is_notcmalloc function via '--notcmalloc' xref");
        }
        out.isNoTcmalloc = runtimeBase + isNoTcFn->begin;

        std::vector<DispatcherCandidate> candidates;
        for (std::size_t p = pe.text.rva; p + 5 <= textEnd; ++p) {
            if (pe.image[p] != 0xE8u) {
                continue;
            }
            std::int32_t disp = 0;
            std::memcpy(&disp, pe.image.data() + p + 1, sizeof(disp));
            if (static_cast<std::int64_t>(p) + 5 + disp != static_cast<std::int64_t>(isNoTcFn->begin)) {
                continue;
            }

            const auto fn = pe.findFunction(static_cast<std::uint32_t>(p));
            if (!fn || (fn->end - fn->begin) > 0x90u) {
                continue;
            }

            std::uint32_t                                        branchTarget = 0;
            bool                                                 branchOnZero = true;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> tailJmps;

            for (std::size_t q = p + 5; q < fn->end; ++q) {
                const std::uint8_t op = pe.image[q];
                if (branchTarget == 0 && (op == 0x74u || op == 0x75u) && q + 2 <= fn->end) {
                    const auto rel = static_cast<std::int8_t>(pe.image[q + 1]);
                    branchTarget   = static_cast<std::uint32_t>(static_cast<std::int64_t>(q) + 2 + rel);
                    branchOnZero   = (op == 0x74u);
                } else if (op == 0xE9u && q + 5 <= fn->end) {
                    std::int32_t jdisp = 0;
                    std::memcpy(&jdisp, pe.image.data() + q + 1, sizeof(jdisp));
                    const auto tgt = static_cast<std::int64_t>(q) + 5 + jdisp;
                    if (tgt > 0 && pe.text.contains(static_cast<std::uint32_t>(tgt))) {
                        tailJmps.emplace_back(static_cast<std::uint32_t>(q), static_cast<std::uint32_t>(tgt));
                    }
                    q += 4;
                }
            }

            if (tailJmps.size() != 2 || branchTarget == 0) {
                continue;
            }

            std::uint32_t fallbackRva = 0;
            std::uint32_t tcmallocRva = 0;
            const bool    firstBefore = tailJmps[0].first < branchTarget && tailJmps[1].first >= branchTarget;
            if (!firstBefore) {
                continue;
            }
            if (branchOnZero) {

                fallbackRva = tailJmps[0].second;
                tcmallocRva = tailJmps[1].second;
            } else {

                tcmallocRva = tailJmps[0].second;
                fallbackRva = tailJmps[1].second;
            }

            candidates.push_back(DispatcherCandidate{
                    .fnBegin        = fn->begin,
                    .fallbackTarget = followJmpThunksX64(pe, fallbackRva),
                    .tcmallocTarget = followJmpThunksX64(pe, tcmallocRva),
            });
        }

        if (candidates.empty()) {
            return std::unexpected("no TCMalloc operator dispatchers found");
        }

        struct Group {
            std::uint32_t                    tcTarget{0};
            std::vector<DispatcherCandidate> members;
        };
        std::vector<Group> groups;
        for (const auto& c: candidates) {
            auto it = std::ranges::find_if(groups, [&](const Group& g) { return g.tcTarget == c.tcmallocTarget; });
            if (it == groups.end()) {
                groups.push_back(Group{.tcTarget = c.tcmallocTarget, .members = {c}});
            } else {
                it->members.push_back(c);
            }
        }

        std::uint32_t opNewFallbackRva = 0;
        std::uint32_t hHeapRva         = 0;

        enum class Kind : std::uint8_t { Unknown, New, Delete, NewNothrow };
        std::vector<Kind> groupKinds(groups.size(), Kind::Unknown);

        for (std::size_t i = 0; i < groups.size(); ++i) {
            for (const auto& m: groups[i].members) {
                const auto fbFn = pe.findFunction(m.fallbackTarget);
                if (!fbFn) {
                    continue;
                }
                if (const auto hfCall = funcCallsIatSlotX64(pe, *fbFn, pe.iat.heapFree)) {
                    groupKinds[i] = Kind::Delete;
                    out.freeBase  = runtimeBase + fbFn->begin;

                    const std::size_t scanStart = *hfCall > fbFn->begin + 32 ? *hfCall - 32 : fbFn->begin;
                    for (std::size_t p = scanStart; p + 7 <= *hfCall; ++p) {
                        const std::uint8_t b0 = pe.image[p];
                        if ((b0 == 0x48u || b0 == 0x4Cu) && pe.image[p + 1] == 0x8Bu &&
                            (pe.image[p + 2] & 0xC7u) == 0x05u) {
                            std::int32_t disp = 0;
                            std::memcpy(&disp, pe.image.data() + p + 3, sizeof(disp));
                            const auto target = static_cast<std::int64_t>(p) + 7 + disp;
                            if (target > 0 && pe.data.contains(static_cast<std::uint32_t>(target))) {
                                hHeapRva          = static_cast<std::uint32_t>(target);
                                out.crtHeapHandle = runtimeBase + hHeapRva;
                                break;
                            }
                        }
                    }
                    break;
                }
                if (badAllocStr && funcReferencesRipTargetX64(pe, *fbFn, *badAllocStr, 0x8Du)) {
                    groupKinds[i]    = Kind::New;
                    opNewFallbackRva = fbFn->begin;
                    break;
                }
            }
        }

        for (std::size_t i = 0; i < groups.size(); ++i) {
            if (groupKinds[i] != Kind::Unknown || opNewFallbackRva == 0) {
                continue;
            }
            for (const auto& m: groups[i].members) {
                if (const auto fbFn = pe.findFunction(m.fallbackTarget)) {
                    if (funcCallsDirectX64(pe, *fbFn, opNewFallbackRva)) {
                        groupKinds[i] = Kind::NewNothrow;
                        break;
                    }
                }
            }
        }

        for (std::size_t i = 0; i < groups.size(); ++i) {
            const auto& g = groups[i];
            switch (groupKinds[i]) {
            case Kind::New:
                out.tcNew = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opNew.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::Delete:
                out.tcDelete = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opDelete.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::NewNothrow:
                out.tcNewNothrow = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opNewNothrow.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::Unknown:
                break;
            }
        }

        std::ranges::sort(out.opNew);
        std::ranges::sort(out.opDelete);
        std::ranges::sort(out.opNewNothrow);

        if (hHeapRva != 0) {
            for (std::size_t p = pe.text.rva; p + 6 <= textEnd; ++p) {
                if (pe.image[p] != 0xFFu || (pe.image[p + 1] != 0x15u && pe.image[p + 1] != 0x25u)) {
                    continue;
                }
                std::int32_t disp = 0;
                std::memcpy(&disp, pe.image.data() + p + 2, sizeof(disp));
                const auto resolved = static_cast<std::int64_t>(p) + 6 + disp;
                if (resolved <= 0) {
                    continue;
                }
                const auto targetSlot = static_cast<std::uint32_t>(resolved);
                const bool isAlloc    = targetSlot == pe.iat.heapAlloc;
                const bool isReAlloc  = targetSlot == pe.iat.heapReAlloc;
                const bool isSize     = targetSlot == pe.iat.heapSize;
                if (!isAlloc && !isReAlloc && !isSize) {
                    continue;
                }

                const auto fn = pe.findFunction(static_cast<std::uint32_t>(p));
                if (!fn) {
                    continue;
                }
                if (!funcReferencesRipTargetX64(pe, *fn, hHeapRva, 0x8Bu)) {
                    continue;
                }

                if (isAlloc) {
                    const std::size_t scanFrom = p > fn->begin + 24 ? p - 24 : fn->begin;
                    bool              isZeroed = false;
                    for (std::size_t q = scanFrom; q + 5 <= p; ++q) {

                        if (pe.image[q] == 0xBAu && pe.image[q + 1] == 0x08u && pe.image[q + 2] == 0x00u &&
                            pe.image[q + 3] == 0x00u && pe.image[q + 4] == 0x00u) {
                            isZeroed = true;
                            break;
                        }
                    }
                    if (isZeroed) {
                        out.callocBase = runtimeBase + fn->begin;
                    } else {
                        out.mallocBase = runtimeBase + fn->begin;
                    }
                } else if (isReAlloc) {
                    if (funcCallsIatSlotX64(pe, *fn, pe.iat.heapSize)) {
                        out.expandBase = runtimeBase + fn->begin;
                    } else {
                        out.reallocBase = runtimeBase + fn->begin;
                    }
                } else if (isSize) {
                    if (!funcCallsIatSlotX64(pe, *fn, pe.iat.heapReAlloc)) {
                        out.msizeBase = runtimeBase + fn->begin;
                    }
                }
            }
        }

        if (!out.hasCompleteCppTargets()) {
            return std::unexpected("failed to resolve complete C++ TCMalloc operator set on x64");
        }
        return out;
    }

    [[nodiscard]] auto readU32(const ParsedPe& pe, const std::uint32_t rva) noexcept -> std::uint32_t {
        std::uint32_t w = 0;
        if (static_cast<std::size_t>(rva) + 4 <= pe.image.size()) {
            std::memcpy(&w, pe.image.data() + rva, sizeof(w));
        }
        return w;
    }

    [[nodiscard]] auto decodeBranchArm64(const std::uint32_t rva, const std::uint32_t insn, const bool link) noexcept
            -> std::optional<std::uint32_t> {
        const std::uint32_t expect = link ? 0x94000000u : 0x14000000u;
        if ((insn & 0xFC000000u) != expect) {
            return std::nullopt;
        }
        const auto rel = signExtend(insn & 0x3FFFFFFu, 26) * 4;
        const auto tgt = static_cast<std::int64_t>(rva) + rel;
        return tgt > 0 ? std::optional<std::uint32_t>{static_cast<std::uint32_t>(tgt)} : std::nullopt;
    }

    [[nodiscard]] auto followBranchThunksArm64(const ParsedPe& pe, std::uint32_t rva, const int maxHops = 6) noexcept
            -> std::uint32_t {
        for (int hop = 0; hop < maxHops; ++hop) {
            if (!pe.text.contains(rva)) {
                break;
            }

            if (const auto tgt = decodeBranchArm64(rva, readU32(pe, rva), false)) {
                rva = *tgt;
                continue;
            }

            const auto fn = pe.findFunction(rva);
            if (fn && fn->begin == rva && (fn->end - fn->begin) <= 0x20u && (fn->end - fn->begin) >= 8u) {
                const auto lastInsnRva = fn->end - 4u;
                if (const auto tgt = decodeBranchArm64(lastInsnRva, readU32(pe, lastInsnRva), false)) {
                    rva = *tgt;
                    continue;
                }
            }
            break;
        }
        return rva;
    }

    struct Arm64Ref {
        std::uint32_t insnRva{0};
        std::uint32_t targetRva{0};
        bool          isLoad{false};
    };

    [[nodiscard]] auto collectAdrpRefsArm64(const ParsedPe& pe, const FuncRange fn) -> std::vector<Arm64Ref> {
        std::vector<Arm64Ref>         refs;
        std::array<std::uint32_t, 32> regPage{};
        std::array<bool, 32>          regValid{};

        const auto end = std::min<std::uint32_t>(static_cast<std::uint32_t>(pe.image.size()), fn.end);
        for (std::uint32_t p = fn.begin; p + 4 <= end; p += 4) {
            const std::uint32_t w = readU32(pe, p);
            if ((w & 0x9F000000u) == 0x90000000u) {

                const std::uint32_t rd  = w & 0x1Fu;
                const std::uint64_t imm = (((w >> 5) & 0x7FFFFu) << 2) | ((w >> 29) & 3u);
                const auto          pg  = static_cast<std::int64_t>(p & ~0xFFFu) + (signExtend(imm, 21) << 12);
                if (pg >= 0) {
                    regPage[rd]  = static_cast<std::uint32_t>(pg);
                    regValid[rd] = true;
                }
            } else if ((w & 0xFFC00000u) == 0x91000000u) {

                const std::uint32_t rd  = w & 0x1Fu;
                const std::uint32_t rn  = (w >> 5) & 0x1Fu;
                const std::uint32_t imm = (w >> 10) & 0xFFFu;
                if (regValid[rn]) {
                    refs.push_back({p, regPage[rn] + imm, false});
                }
                regValid[rd] = false;
            } else if ((w & 0xFFC00000u) == 0xF9400000u) {

                const std::uint32_t rt  = w & 0x1Fu;
                const std::uint32_t rn  = (w >> 5) & 0x1Fu;
                const std::uint32_t imm = ((w >> 10) & 0xFFFu) * 8u;
                if (regValid[rn]) {
                    refs.push_back({p, regPage[rn] + imm, true});
                }
                regValid[rt] = false;
            } else if ((w & 0xFC000000u) == 0x94000000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u) {

                for (std::size_t r = 0; r <= 18; ++r) {
                    regValid[r] = false;
                }
            }
        }
        return refs;
    }

    [[nodiscard]] auto hasRefTo(const std::vector<Arm64Ref>& refs, const std::uint32_t targetRva) noexcept -> bool {
        if (targetRva == 0) {
            return false;
        }
        return std::ranges::any_of(refs, [targetRva](const Arm64Ref& r) { return r.targetRva == targetRva; });
    }

    [[nodiscard]] auto
    funcCallsDirectArm64(const ParsedPe& pe, const FuncRange fn, const std::uint32_t targetRva) noexcept -> bool {
        for (std::uint32_t p = fn.begin; p + 4 <= fn.end; p += 4) {
            const std::uint32_t w = readU32(pe, p);
            if (const auto t = decodeBranchArm64(p, w, true); t && *t == targetRva) {
                return true;
            }
            if (const auto t = decodeBranchArm64(p, w, false); t && *t == targetRva) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] auto resolveArm64(const ParsedPe& pe, const std::uintptr_t runtimeBase)
            -> std::expected<WrapperTargets, std::string> {
        WrapperTargets out{};
        out.machine          = pe.machine;
        out.imageBase        = runtimeBase;
        out.tlsCallbackCount = pe.tlsCallbackCount;

        const auto noTcStr = pe.findAsciiStringInRdata("--notcmalloc");
        if (!noTcStr) {
            return std::unexpected("wrapper-arm64.node does not contain '--notcmalloc' string");
        }
        const auto badAllocStr = pe.findAsciiStringInRdata("bad allocation");

        std::optional<FuncRange> isNoTcFn;
        const std::uint32_t      strPage = *noTcStr & ~0xFFFu;
        const std::uint32_t      strLo   = *noTcStr & 0xFFFu;
        const std::uint32_t      textEnd =
                std::min<std::uint32_t>(static_cast<std::uint32_t>(pe.image.size()), pe.text.rva + pe.text.size);

        for (std::uint32_t p = pe.text.rva; p + 8 <= textEnd; p += 4) {
            const std::uint32_t w = readU32(pe, p);
            if ((w & 0x9F000000u) != 0x90000000u) {
                continue;
            }
            const std::uint64_t imm = (((w >> 5) & 0x7FFFFu) << 2) | ((w >> 29) & 3u);
            const auto          pg  = static_cast<std::int64_t>(p & ~0xFFFu) + (signExtend(imm, 21) << 12);
            if (pg != static_cast<std::int64_t>(strPage)) {
                continue;
            }
            const std::uint32_t rd = w & 0x1Fu;
            for (std::uint32_t j = 1; j <= 4 && p + j * 4 + 4 <= textEnd; ++j) {
                const std::uint32_t w2 = readU32(pe, p + j * 4);
                if ((w2 & 0xFFC00000u) == 0x91000000u && ((w2 >> 5) & 0x1Fu) == rd && ((w2 >> 10) & 0xFFFu) == strLo) {
                    isNoTcFn = pe.findFunction(p);
                    break;
                }
            }
            if (isNoTcFn) {
                break;
            }
        }
        if (!isNoTcFn) {
            return std::unexpected("failed to locate ARM64 is_notcmalloc function");
        }
        out.isNoTcmalloc = runtimeBase + isNoTcFn->begin;

        std::vector<DispatcherCandidate> candidates;
        for (std::uint32_t p = pe.text.rva; p + 4 <= textEnd; p += 4) {
            const auto tgt = decodeBranchArm64(p, readU32(pe, p), true);
            if (!tgt || *tgt != isNoTcFn->begin) {
                continue;
            }
            const auto fn = pe.findFunction(p);
            if (!fn || (fn->end - fn->begin) > 0x90u) {
                continue;
            }

            std::uint32_t                                        branchTarget = 0;
            bool                                                 branchOnZero = true;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> tailBs;

            for (std::uint32_t q = p + 4; q + 4 <= fn->end; q += 4) {
                const std::uint32_t w = readU32(pe, q);
                if (branchTarget == 0) {
                    const std::uint32_t top = w & 0x7F000000u;
                    if (top == 0x36000000u || top == 0x37000000u) {

                        const auto rel = signExtend((w >> 5) & 0x3FFFu, 14) * 4;
                        branchTarget   = static_cast<std::uint32_t>(static_cast<std::int64_t>(q) + rel);
                        branchOnZero   = (top == 0x36000000u);
                    } else if (top == 0x34000000u || top == 0x35000000u) {

                        const auto rel = signExtend((w >> 5) & 0x7FFFFu, 19) * 4;
                        branchTarget   = static_cast<std::uint32_t>(static_cast<std::int64_t>(q) + rel);
                        branchOnZero   = (top == 0x34000000u);
                    }
                }
                if (const auto bTgt = decodeBranchArm64(q, w, false)) {
                    if (pe.text.contains(*bTgt)) {
                        tailBs.emplace_back(q, *bTgt);
                    }
                }
            }

            if (tailBs.size() != 2 || branchTarget == 0) {
                continue;
            }
            if (!(tailBs[0].first < branchTarget && tailBs[1].first >= branchTarget)) {
                continue;
            }

            const std::uint32_t fallbackRva = branchOnZero ? tailBs[0].second : tailBs[1].second;
            const std::uint32_t tcmallocRva = branchOnZero ? tailBs[1].second : tailBs[0].second;
            candidates.push_back(DispatcherCandidate{
                    .fnBegin        = fn->begin,
                    .fallbackTarget = followBranchThunksArm64(pe, fallbackRva),
                    .tcmallocTarget = followBranchThunksArm64(pe, tcmallocRva),
            });
        }

        if (candidates.empty()) {
            return std::unexpected("no ARM64 TCMalloc operator dispatchers found");
        }

        struct Group {
            std::uint32_t                    tcTarget{0};
            std::vector<DispatcherCandidate> members;
        };
        std::vector<Group> groups;
        for (const auto& c: candidates) {
            auto it = std::ranges::find_if(groups, [&](const Group& g) { return g.tcTarget == c.tcmallocTarget; });
            if (it == groups.end()) {
                groups.push_back(Group{.tcTarget = c.tcmallocTarget, .members = {c}});
            } else {
                it->members.push_back(c);
            }
        }

        std::uint32_t opNewFallbackRva = 0;
        std::uint32_t hHeapRva         = 0;

        enum class Kind : std::uint8_t { Unknown, New, Delete, NewNothrow };
        std::vector<Kind> groupKinds(groups.size(), Kind::Unknown);

        for (std::size_t i = 0; i < groups.size(); ++i) {
            for (const auto& m: groups[i].members) {
                const auto fbFn = pe.findFunction(m.fallbackTarget);
                if (!fbFn) {
                    continue;
                }
                const auto refs = collectAdrpRefsArm64(pe, *fbFn);
                if (hasRefTo(refs, pe.iat.heapFree)) {
                    groupKinds[i] = Kind::Delete;
                    out.freeBase  = runtimeBase + fbFn->begin;
                    for (const auto& r: refs) {
                        if (r.isLoad && pe.data.contains(r.targetRva)) {
                            hHeapRva          = r.targetRva;
                            out.crtHeapHandle = runtimeBase + hHeapRva;
                            break;
                        }
                    }
                    break;
                }
                if (badAllocStr && hasRefTo(refs, *badAllocStr)) {
                    groupKinds[i]    = Kind::New;
                    opNewFallbackRva = fbFn->begin;
                    break;
                }
            }
        }

        for (std::size_t i = 0; i < groups.size(); ++i) {
            if (groupKinds[i] != Kind::Unknown || opNewFallbackRva == 0) {
                continue;
            }
            for (const auto& m: groups[i].members) {
                if (const auto fbFn = pe.findFunction(m.fallbackTarget)) {
                    if (funcCallsDirectArm64(pe, *fbFn, opNewFallbackRva)) {
                        groupKinds[i] = Kind::NewNothrow;
                        break;
                    }
                }
            }
        }

        for (std::size_t i = 0; i < groups.size(); ++i) {
            const auto& g = groups[i];
            switch (groupKinds[i]) {
            case Kind::New:
                out.tcNew = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opNew.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::Delete:
                out.tcDelete = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opDelete.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::NewNothrow:
                out.tcNewNothrow = runtimeBase + g.tcTarget;
                for (const auto& m: g.members) {
                    out.opNewNothrow.push_back(runtimeBase + m.fnBegin);
                }
                break;
            case Kind::Unknown:
                break;
            }
        }

        std::ranges::sort(out.opNew);
        std::ranges::sort(out.opDelete);
        std::ranges::sort(out.opNewNothrow);

        if (hHeapRva != 0) {
            const std::uint32_t heapPage = hHeapRva & ~0xFFFu;
            const std::uint32_t heapLo   = hHeapRva & 0xFFFu;

            std::vector<FuncRange> hHeapFuncs;
            for (std::uint32_t p = pe.text.rva; p + 8 <= textEnd; p += 4) {
                const std::uint32_t w = readU32(pe, p);
                if ((w & 0x9F000000u) != 0x90000000u) {
                    continue;
                }
                const std::uint64_t imm = (((w >> 5) & 0x7FFFFu) << 2) | ((w >> 29) & 3u);
                const auto          pg  = static_cast<std::int64_t>(p & ~0xFFFu) + (signExtend(imm, 21) << 12);
                if (pg != static_cast<std::int64_t>(heapPage)) {
                    continue;
                }
                const std::uint32_t rd = w & 0x1Fu;
                for (std::uint32_t j = 1; j <= 4 && p + j * 4 + 4 <= textEnd; ++j) {
                    const std::uint32_t w2 = readU32(pe, p + j * 4);
                    if ((w2 & 0xFFC00000u) == 0xF9400000u && ((w2 >> 5) & 0x1Fu) == rd &&
                        (((w2 >> 10) & 0xFFFu) * 8u) == heapLo) {
                        if (const auto fn = pe.findFunction(p)) {
                            if (hHeapFuncs.empty() || hHeapFuncs.back().begin != fn->begin) {
                                hHeapFuncs.push_back(*fn);
                            }
                        }
                        break;
                    }
                }
            }

            for (const auto& fn: hHeapFuncs) {
                const auto refs     = collectAdrpRefsArm64(pe, fn);
                const bool hasAlloc = hasRefTo(refs, pe.iat.heapAlloc);
                const bool hasReAlc = hasRefTo(refs, pe.iat.heapReAlloc);
                const bool hasSize  = hasRefTo(refs, pe.iat.heapSize);

                if (hasAlloc) {
                    bool isZeroed = false;
                    for (std::uint32_t q = fn.begin; q + 4 <= fn.end; q += 4) {

                        if (readU32(pe, q) == 0x52800101u) {
                            isZeroed = true;
                            break;
                        }
                    }
                    if (isZeroed) {
                        out.callocBase = runtimeBase + fn.begin;
                    } else {
                        out.mallocBase = runtimeBase + fn.begin;
                    }
                } else if (hasReAlc) {
                    if (hasSize) {
                        out.expandBase = runtimeBase + fn.begin;
                    } else {
                        out.reallocBase = runtimeBase + fn.begin;
                    }
                } else if (hasSize) {
                    out.msizeBase = runtimeBase + fn.begin;
                }
            }
        }

        if (!out.hasCompleteCppTargets()) {
            return std::unexpected("failed to resolve complete C++ TCMalloc operator set on ARM64");
        }
        return out;
    }

}

auto WrapperResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t runtimeBase)
        -> std::expected<WrapperTargets, std::string> {
    auto pe = parsePe(mappedImage, runtimeBase);
    if (!pe) {
        return std::unexpected(std::move(pe.error()));
    }
    if (pe->machine == kMachineAmd64) {
        return resolveX64(*pe, runtimeBase);
    }
    if (pe->machine == kMachineArm64) {
        return resolveArm64(*pe, runtimeBase);
    }
    return std::unexpected(std::format("unsupported machine architecture {:#06x}", pe->machine));
}

auto WrapperResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<WrapperTargets, std::string> {
    if (moduleBase == 0 || moduleSize < sizeof(PeDosHeader)) {
        return std::unexpected("invalid live module bounds");
    }
    const auto* ptr = reinterpret_cast<const std::uint8_t*>(moduleBase);
    return resolve(std::span<const std::uint8_t>{ptr, moduleSize}, moduleBase);
}

}
