#include "CloverOptimize/Oilpan/OilpanResolver.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace CloverOptimize::Oilpan {
namespace {

    constexpr std::uint16_t kPeDosMagic    = 0x5A4Du;
    constexpr std::uint32_t kPeNtSignature = 0x00004550u;
    constexpr std::uint16_t kPeOptMagic64  = 0x020Bu;
    constexpr std::uint16_t kMachineAmd64  = 0x8664u;
    constexpr std::uint16_t kMachineArm64  = 0xAA64u;
    constexpr std::size_t   kDirException  = 3u;

    constexpr std::uint32_t kArm64NopInsn = 0xD503201Fu;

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

        [[nodiscard]] bool operator==(const FuncRange&) const noexcept = default;
    };

    struct FuncRangeHash {
        [[nodiscard]] auto operator()(const FuncRange& fn) const noexcept -> std::size_t {
            return (static_cast<std::size_t>(fn.begin) << 1u) ^ static_cast<std::size_t>(fn.end);
        }
    };

    struct SectionSpan {
        std::uint32_t rva{0};
        std::uint32_t size{0};

        [[nodiscard]] auto contains(const std::uint32_t addr) const noexcept -> bool {
            return size != 0 && addr >= rva && addr - rva < size;
        }

        [[nodiscard]] auto end() const noexcept -> std::uint32_t {
            return rva + size;
        }
    };

    struct ParsedPe {
        std::span<const std::uint8_t> image;
        std::uint16_t                 machine{0};
        std::uint32_t                 timeDateStamp{0};
        std::uint32_t                 sizeOfImage{0};
        std::uint64_t                 preferredImageBase{0};
        std::uint64_t                 runtimeBase{0};
        SectionSpan                   text;
        SectionSpan                   rdata;
        SectionSpan                   data;
        std::vector<FuncRange>        functions;

        template <class T>
        [[nodiscard]] auto readAt(const std::uint32_t rva) const noexcept -> std::optional<T> {
            if (static_cast<std::size_t>(rva) + sizeof(T) > image.size()) {
                return std::nullopt;
            }
            T val{};
            std::memcpy(&val, image.data() + rva, sizeof(T));
            return val;
        }

        [[nodiscard]] auto vaToRva(const std::uint64_t va) const noexcept -> std::optional<std::uint32_t> {
            if (runtimeBase != 0 && va >= runtimeBase && va - runtimeBase < image.size()) {
                return static_cast<std::uint32_t>(va - runtimeBase);
            }
            if (preferredImageBase != 0 && va >= preferredImageBase && va - preferredImageBase < image.size()) {
                return static_cast<std::uint32_t>(va - preferredImageBase);
            }
            return std::nullopt;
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

        [[nodiscard]] auto findAllExactCStringInRdata(const std::string_view needle) const -> std::vector<std::uint32_t> {
            std::vector<std::uint32_t> hits;
            if (rdata.size == 0 || needle.empty()) {
                return hits;
            }
            const auto secEnd = std::min<std::size_t>(image.size(), static_cast<std::size_t>(rdata.rva) + rdata.size);
            const auto hay    = std::string_view{reinterpret_cast<const char*>(image.data() + rdata.rva), secEnd - rdata.rva};

            std::string fullNeedle;
            fullNeedle.reserve(needle.size() + 1u);
            fullNeedle.append(needle);
            fullNeedle.push_back('\0');

            std::size_t pos = 0;
            while ((pos = hay.find(fullNeedle, pos)) != std::string_view::npos) {
                if (pos == 0 || hay[pos - 1] == '\0') {
                    hits.push_back(rdata.rva + static_cast<std::uint32_t>(pos));
                }
                ++pos;
            }
            return hits;
        }

        [[nodiscard]] auto findAlignedQwordInSection(const SectionSpan sec, const std::uint64_t targetVa) const
                -> std::vector<std::uint32_t> {
            std::vector<std::uint32_t> hits;
            if (sec.size < 8u || sec.rva >= image.size()) {
                return hits;
            }
            const std::size_t secEnd = std::min<std::size_t>(image.size(), static_cast<std::size_t>(sec.rva) + sec.size);
            const std::size_t start  = (static_cast<std::size_t>(sec.rva) + 7u) & ~std::size_t{7u};
            for (std::size_t p = start; p + 8u <= secEnd; p += 8u) {
                std::uint64_t val = 0;
                std::memcpy(&val, image.data() + p, sizeof(val));
                if (val == targetVa) {
                    hits.push_back(static_cast<std::uint32_t>(p));
                }
            }
            return hits;
        }

        [[nodiscard]] auto findPointerRvaInSection(const SectionSpan sec, const std::uint32_t targetRva) const
                -> std::vector<std::uint32_t> {
            auto hits = findAlignedQwordInSection(sec, runtimeBase + targetRva);
            if (hits.empty() && preferredImageBase != 0 && preferredImageBase != runtimeBase) {
                hits = findAlignedQwordInSection(sec, preferredImageBase + targetRva);
            }
            return hits;
        }
    };

    [[nodiscard]] auto signExtend(const std::uint64_t value, const unsigned bits) noexcept -> std::int64_t {
        const std::uint64_t mask = std::uint64_t{1} << (bits - 1u);
        return static_cast<std::int64_t>((value ^ mask) - mask);
    }

    [[nodiscard]] auto parsePe(const std::span<const std::uint8_t> image, const std::uintptr_t runtimeBase)
            -> std::expected<ParsedPe, std::string> {
        ParsedPe pe{};
        pe.image       = image;
        pe.runtimeBase = static_cast<std::uint64_t>(runtimeBase);

        const auto dos = pe.readAt<PeDosHeader>(0);
        if (!dos || dos->eMagic != kPeDosMagic || dos->eLfanew <= 0) {
            return std::unexpected("invalid PE DOS header");
        }
        const auto ntOff = static_cast<std::uint32_t>(dos->eLfanew);
        const auto sig   = pe.readAt<std::uint32_t>(ntOff);
        if (!sig || *sig != kPeNtSignature) {
            return std::unexpected("invalid PE NT signature");
        }
        const auto fileHdr = pe.readAt<PeFileHeader>(ntOff + 4u);
        if (!fileHdr) {
            return std::unexpected("truncated PE file header");
        }
        pe.machine       = fileHdr->machine;
        pe.timeDateStamp = fileHdr->timeDateStamp;
        if (pe.machine != kMachineAmd64 && pe.machine != kMachineArm64) {
            return std::unexpected(std::format("unsupported PE machine {:#06x}", pe.machine));
        }
        const auto optHdr = pe.readAt<PeOptionalHeader64>(ntOff + 4u + sizeof(PeFileHeader));
        if (!optHdr || optHdr->magic != kPeOptMagic64) {
            return std::unexpected("expected 64-bit PE32+ image");
        }
        pe.preferredImageBase = optHdr->imageBase;
        pe.sizeOfImage        = optHdr->sizeOfImage;

        const std::uint32_t secTableOff = ntOff + 4u + sizeof(PeFileHeader) + fileHdr->sizeOfOptionalHeader;
        for (std::uint16_t i = 0; i < fileHdr->numberOfSections; ++i) {
            const auto sec = pe.readAt<PeSectionHeader>(secTableOff + i * sizeof(PeSectionHeader));
            if (!sec) {
                break;
            }
            const auto secName  = std::string_view{sec->name, strnlen(sec->name, 8u)};
            const auto spanSize = sec->virtualSize != 0 ? sec->virtualSize : sec->sizeOfRawData;
            const auto clamped  = sec->virtualAddress < image.size()
                                          ? static_cast<std::uint32_t>(
                                                    std::min<std::size_t>(spanSize, image.size() - sec->virtualAddress))
                                          : 0u;
            if (secName == ".text") {
                pe.text = {sec->virtualAddress, clamped};
            } else if (secName == ".rdata") {
                pe.rdata = {sec->virtualAddress, clamped};
            } else if (secName == ".data") {
                pe.data = {sec->virtualAddress, clamped};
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
                                pe.readAt<RuntimeFunctionX64>(exc.virtualAddress + static_cast<std::uint32_t>(i * 12u));
                        if (!rf || rf->beginAddress == 0 || rf->endAddress <= rf->beginAddress) {
                            continue;
                        }
                        pe.functions.push_back({rf->beginAddress, rf->endAddress});
                    }
                } else {
                    const std::size_t count = exc.size / sizeof(RuntimeFunctionArm64);
                    pe.functions.reserve(count);
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto rf = pe.readAt<RuntimeFunctionArm64>(exc.virtualAddress +
                                                                        static_cast<std::uint32_t>(i * 8u));
                        if (!rf || rf->beginAddress == 0) {
                            continue;
                        }
                        std::uint32_t lengthBytes = 0;
                        if ((rf->unwindData & 3u) != 0u) {
                            lengthBytes = ((rf->unwindData >> 2u) & 0x7FFu) * 4u;
                        } else if (const auto xdata = pe.readAt<std::uint32_t>(rf->unwindData)) {
                            lengthBytes = (*xdata & 0x3FFFFu) * 4u;
                        }
                        if (lengthBytes != 0) {
                            pe.functions.push_back({rf->beginAddress, rf->beginAddress + lengthBytes});
                        }
                    }
                }
                if (!std::ranges::is_sorted(pe.functions, {}, &FuncRange::begin)) {
                    std::ranges::sort(pe.functions, {}, &FuncRange::begin);
                }
            }
        }
        if (pe.functions.empty()) {
            return std::unexpected("PE .pdata exception directory is empty");
        }
        return pe;
    }

    void verifyDecommitPooledPagesFlag(const ParsedPe& pe, OilpanPatchPlan& out) {
        const auto hits = pe.findAllExactCStringInRdata("decommit_pooled_pages");
        if (hits.empty()) {
            return;
        }
        std::vector<std::uint32_t> descHits = pe.findPointerRvaInSection(pe.rdata, hits[0]);
        if (descHits.empty() && pe.data.size != 0) {
            descHits = pe.findPointerRvaInSection(pe.data, hits[0]);
        }
        if (descHits.empty()) {
            return;
        }

        const auto defVa = pe.readAt<std::uint64_t>(descHits[0] + 16u);
        if (!defVa) {
            return;
        }
        const auto defRva = pe.vaToRva(*defVa);
        if (!defRva) {
            return;
        }
        if (const auto defByte = pe.readAt<std::uint8_t>(*defRva)) {
            out.decommitFlagVerified = true;
            out.decommitFlagDefault  = *defByte;
        }
    }

    struct X64Insn {
        std::uint32_t rva{0};
        std::uint8_t  len{0};
        std::uint8_t  rex{0};
        std::uint8_t  prefixCount{0};
        std::uint8_t  opcodeLen{0};
        std::uint8_t  op0{0};
        std::uint8_t  op1{0};
        std::uint8_t  modrm{0};
        std::uint8_t  sib{0};
        bool          hasModrm{false};
        bool          hasSib{false};
        bool          hasDisp{false};
        std::uint8_t  dispSize{0};
        std::int32_t  disp{0};
        std::uint8_t  immOffset{0};
        std::uint8_t  immSize{0};
        bool          isVexOrEvex{false};
    };

    namespace X64Flag {
        constexpr std::uint16_t kNone  = 0u;
        constexpr std::uint16_t kModrm = 1u << 0;
        constexpr std::uint16_t kImm8  = 1u << 1;
        constexpr std::uint16_t kImm16 = 1u << 2;
        constexpr std::uint16_t kImmZ  = 1u << 3;
        constexpr std::uint16_t kImmV  = 1u << 4;
        constexpr std::uint16_t kMoff  = 1u << 5;
        constexpr std::uint16_t kGrp3B = 1u << 6;
        constexpr std::uint16_t kGrp3V = 1u << 7;
        constexpr std::uint16_t kEnter = 1u << 8;
    }

    constexpr auto makeOp1Table() noexcept -> std::array<std::uint16_t, 256> {
        using namespace X64Flag;
        std::array<std::uint16_t, 256> t{};

        for (std::size_t row = 0; row < 8; ++row) {
            const std::size_t b = row * 8u;
            t[b + 0]            = kModrm;
            t[b + 1]            = kModrm;
            t[b + 2]            = kModrm;
            t[b + 3]            = kModrm;
            t[b + 4]            = kImm8;
            t[b + 5]            = kImmZ;
        }

        t[0x63] = kModrm;

        t[0x68] = kImmZ;
        t[0x69] = kModrm | kImmZ;
        t[0x6A] = kImm8;
        t[0x6B] = kModrm | kImm8;

        for (std::size_t i = 0x70; i <= 0x7F; ++i) {
            t[i] = kImm8;
        }

        t[0x80] = kModrm | kImm8;
        t[0x81] = kModrm | kImmZ;
        t[0x82] = kModrm | kImm8;
        t[0x83] = kModrm | kImm8;
        for (std::size_t i = 0x84; i <= 0x8F; ++i) {
            t[i] = kModrm;
        }

        t[0xA0] = kMoff;
        t[0xA1] = kMoff;
        t[0xA2] = kMoff;
        t[0xA3] = kMoff;

        t[0xA8] = kImm8;
        t[0xA9] = kImmZ;

        for (std::size_t i = 0xB0; i <= 0xB7; ++i) {
            t[i] = kImm8;
        }
        for (std::size_t i = 0xB8; i <= 0xBF; ++i) {
            t[i] = kImmV;
        }

        t[0xC0] = kModrm | kImm8;
        t[0xC1] = kModrm | kImm8;
        t[0xC2] = kImm16;
        t[0xC6] = kModrm | kImm8;
        t[0xC7] = kModrm | kImmZ;
        t[0xC8] = kEnter;
        t[0xCA] = kImm16;
        t[0xCD] = kImm8;

        for (std::size_t i = 0xD0; i <= 0xD3; ++i) {
            t[i] = kModrm;
        }
        for (std::size_t i = 0xD8; i <= 0xDF; ++i) {
            t[i] = kModrm;
        }

        for (std::size_t i = 0xE0; i <= 0xE7; ++i) {
            t[i] = kImm8;
        }
        t[0xE8] = kImmZ;
        t[0xE9] = kImmZ;
        t[0xEB] = kImm8;

        t[0xF6] = kModrm | kGrp3B;
        t[0xF7] = kModrm | kGrp3V;
        t[0xFE] = kModrm;
        t[0xFF] = kModrm;
        return t;
    }

    constexpr auto makeOp2Table() noexcept -> std::array<std::uint16_t, 256> {
        using namespace X64Flag;
        std::array<std::uint16_t, 256> t{};

        for (auto& e: t) {
            e = kModrm;
        }

        for (const std::size_t op: {0x05u, 0x06u, 0x07u, 0x08u, 0x09u, 0x0Bu, 0x30u, 0x31u, 0x32u, 0x33u, 0x34u, 0x35u,
                                    0x37u, 0x77u, 0xA0u, 0xA1u, 0xA2u, 0xA8u, 0xA9u, 0xAAu}) {
            t[op] = kNone;
        }
        for (std::size_t i = 0xC8; i <= 0xCF; ++i) {
            t[i] = kNone;
        }

        for (std::size_t i = 0x80; i <= 0x8F; ++i) {
            t[i] = kImmZ;
        }

        for (const std::size_t op: {0x70u, 0x71u, 0x72u, 0x73u, 0xA4u, 0xACu, 0xBAu, 0xC2u, 0xC4u, 0xC5u, 0xC6u}) {
            t[op] = kModrm | kImm8;
        }
        return t;
    }

    constexpr auto kOp1Table = makeOp1Table();
    constexpr auto kOp2Table = makeOp2Table();

    [[nodiscard]] auto parseModRmAndDisp(const std::uint8_t* const p,
                                         const std::size_t         maxLen,
                                         std::size_t&              pos,
                                         const bool                has67,
                                         X64Insn&                  out) noexcept -> bool {
        if (pos >= maxLen) {
            return false;
        }
        const std::uint8_t m = p[pos++];
        out.hasModrm         = true;
        out.modrm            = m;
        const std::uint8_t mod = (m >> 6u) & 3u;
        const std::uint8_t rm  = m & 7u;

        std::uint8_t dispBytes = 0;
        if (mod != 3u && !has67) {
            if (rm == 4u) {
                if (pos >= maxLen) {
                    return false;
                }
                out.hasSib = true;
                out.sib    = p[pos++];
                if (mod == 0u && (out.sib & 7u) == 5u) {
                    dispBytes = 4u;
                }
            } else if (mod == 0u && rm == 5u) {
                dispBytes = 4u;
            }
            if (mod == 1u) {
                dispBytes = 1u;
            } else if (mod == 2u) {
                dispBytes = 4u;
            }
        } else if (mod != 3u && has67) {
            if (mod == 0u && rm == 6u) {
                dispBytes = 2u;
            } else if (mod == 1u) {
                dispBytes = 1u;
            } else if (mod == 2u) {
                dispBytes = 2u;
            }
        }

        if (dispBytes != 0) {
            if (pos + dispBytes > maxLen) {
                return false;
            }
            out.hasDisp  = true;
            out.dispSize = dispBytes;
            if (dispBytes == 1u) {
                out.disp = static_cast<std::int8_t>(p[pos]);
            } else if (dispBytes == 2u) {
                std::int16_t d16 = 0;
                std::memcpy(&d16, p + pos, 2u);
                out.disp = d16;
            } else {
                std::int32_t d32 = 0;
                std::memcpy(&d32, p + pos, 4u);
                out.disp = d32;
            }
            pos += dispBytes;
        }
        return true;
    }

    [[nodiscard]] auto decodeX64Insn(const std::uint8_t* const p, const std::size_t maxLen, const std::uint32_t rva)
            noexcept -> std::optional<X64Insn> {
        if (maxLen == 0) {
            return std::nullopt;
        }
        X64Insn     out{};
        out.rva          = rva;
        std::size_t pos  = 0;
        bool        has66 = false;
        bool        has67 = false;

        while (pos < maxLen && pos < 8u) {
            const std::uint8_t b = p[pos];
            if (b == 0x66u) {
                has66 = true;
                ++pos;
            } else if (b == 0x67u) {
                has67 = true;
                ++pos;
            } else if (b == 0xF0u || b == 0xF2u || b == 0xF3u || b == 0x2Eu || b == 0x36u || b == 0x3Eu || b == 0x26u ||
                       b == 0x64u || b == 0x65u) {
                ++pos;
            } else {
                break;
            }
        }
        if (pos >= maxLen) {
            return std::nullopt;
        }

        const std::uint8_t first = p[pos];
        if (first == 0xC5u || first == 0xC4u || first == 0x62u) {
            out.isVexOrEvex = true;
            std::uint8_t map = 1u;
            if (first == 0xC5u) {
                if (pos + 3u > maxLen) {
                    return std::nullopt;
                }
                pos += 2u;
                map = 1u;
            } else if (first == 0xC4u) {
                if (pos + 4u > maxLen) {
                    return std::nullopt;
                }
                map = p[pos + 1u] & 0x1Fu;
                pos += 3u;
            } else {
                if (pos + 5u > maxLen) {
                    return std::nullopt;
                }
                map = p[pos + 1u] & 0x03u;
                pos += 4u;
            }
            const std::uint8_t op = p[pos++];
            out.op0               = op;
            out.opcodeLen         = 1u;

            if (!(map == 1u && op == 0x77u)) {
                if (!parseModRmAndDisp(p, maxLen, pos, has67, out)) {
                    return std::nullopt;
                }
            }
            bool needsImm8 = (map == 3u);
            if (map == 1u && (op == 0x70u || op == 0x71u || op == 0x72u || op == 0x73u || op == 0xC2u || op == 0xC4u ||
                              op == 0xC5u || op == 0xC6u)) {
                needsImm8 = true;
            }
            if (needsImm8) {
                if (pos + 1u > maxLen) {
                    return std::nullopt;
                }
                out.immOffset = static_cast<std::uint8_t>(pos);
                out.immSize   = 1u;
                pos += 1u;
            }
            if (pos > 15u) {
                return std::nullopt;
            }
            out.len = static_cast<std::uint8_t>(pos);
            return out;
        }

        if (first >= 0x40u && first <= 0x4Fu) {
            out.rex = first;
            ++pos;
            if (pos >= maxLen) {
                return std::nullopt;
            }
        }
        out.prefixCount = static_cast<std::uint8_t>(pos);

        const bool         rexW  = (out.rex & 0x08u) != 0u;
        const std::uint8_t op0   = p[pos++];
        out.op0                  = op0;
        std::uint16_t      flags = 0;

        if (op0 == 0x0Fu) {
            if (pos >= maxLen) {
                return std::nullopt;
            }
            const std::uint8_t op1 = p[pos++];
            out.op1                = op1;
            if (op1 == 0x38u || op1 == 0x3Au) {
                if (pos >= maxLen) {
                    return std::nullopt;
                }
                ++pos;
                out.opcodeLen = 3u;
                flags         = X64Flag::kModrm | (op1 == 0x3Au ? X64Flag::kImm8 : X64Flag::kNone);
            } else {
                out.opcodeLen = 2u;
                flags         = kOp2Table[op1];
            }
        } else {
            out.opcodeLen = 1u;
            flags         = kOp1Table[op0];
        }

        if ((flags & X64Flag::kModrm) != 0u) {
            if (!parseModRmAndDisp(p, maxLen, pos, has67, out)) {
                return std::nullopt;
            }
        }

        std::size_t immBytes = 0;
        if ((flags & X64Flag::kImm8) != 0u) {
            immBytes = 1u;
        } else if ((flags & X64Flag::kImm16) != 0u) {
            immBytes = 2u;
        } else if ((flags & X64Flag::kImmZ) != 0u) {
            immBytes = has66 ? 2u : 4u;
        } else if ((flags & X64Flag::kImmV) != 0u) {
            immBytes = rexW ? 8u : (has66 ? 2u : 4u);
        } else if ((flags & X64Flag::kMoff) != 0u) {
            immBytes = has67 ? 4u : 8u;
        } else if ((flags & X64Flag::kEnter) != 0u) {
            immBytes = 3u;
        } else if ((flags & X64Flag::kGrp3B) != 0u) {
            const std::uint8_t reg = (out.modrm >> 3u) & 7u;
            if (reg == 0u || reg == 1u) {
                immBytes = 1u;
            }
        } else if ((flags & X64Flag::kGrp3V) != 0u) {
            const std::uint8_t reg = (out.modrm >> 3u) & 7u;
            if (reg == 0u || reg == 1u) {
                immBytes = has66 ? 2u : 4u;
            }
        }

        if (immBytes != 0) {
            if (pos + immBytes > maxLen) {
                return std::nullopt;
            }
            out.immOffset = static_cast<std::uint8_t>(pos);
            out.immSize   = static_cast<std::uint8_t>(immBytes);
            pos += immBytes;
        }
        if (pos == 0 || pos > 15u) {
            return std::nullopt;
        }
        out.len = static_cast<std::uint8_t>(pos);
        return out;
    }

    [[nodiscard]] auto decodeFunctionX64(const ParsedPe& pe, const FuncRange fn) -> std::vector<X64Insn> {
        std::vector<X64Insn> insns;
        const std::size_t    end = std::min<std::size_t>(pe.image.size(), fn.end);
        if (fn.begin >= end) {
            return insns;
        }
        insns.reserve((end - fn.begin) / 3u + 8u);
        std::size_t p = fn.begin;
        while (p < end) {
            const auto decoded = decodeX64Insn(pe.image.data() + p, end - p, static_cast<std::uint32_t>(p));
            if (!decoded || decoded->len == 0) {

                ++p;
                continue;
            }
            insns.push_back(*decoded);
            p += decoded->len;
        }
        return insns;
    }

    [[nodiscard]] auto makeCanonicalNopX64(const std::size_t len) -> std::optional<std::vector<std::uint8_t>> {

        switch (len) {
        case 1:
            return std::vector<std::uint8_t>{0x90u};
        case 2:
            return std::vector<std::uint8_t>{0x66u, 0x90u};
        case 3:
            return std::vector<std::uint8_t>{0x0Fu, 0x1Fu, 0x00u};
        case 4:
            return std::vector<std::uint8_t>{0x0Fu, 0x1Fu, 0x40u, 0x00u};
        case 5:
            return std::vector<std::uint8_t>{0x0Fu, 0x1Fu, 0x44u, 0x00u, 0x00u};
        case 6:
            return std::vector<std::uint8_t>{0x66u, 0x0Fu, 0x1Fu, 0x44u, 0x00u, 0x00u};
        case 7:
            return std::vector<std::uint8_t>{0x0Fu, 0x1Fu, 0x80u, 0x00u, 0x00u, 0x00u, 0x00u};
        case 8:
            return std::vector<std::uint8_t>{0x0Fu, 0x1Fu, 0x84u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
        case 9:
            return std::vector<std::uint8_t>{0x66u, 0x0Fu, 0x1Fu, 0x84u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
        default:
            return std::nullopt;
        }
    }

    [[nodiscard]] auto extractBaseDisp32X64(const X64Insn& ins) noexcept -> std::optional<std::pair<std::uint8_t, std::int32_t>> {
        if (!ins.hasModrm || !ins.hasDisp || ins.dispSize != 4u) {
            return std::nullopt;
        }
        const std::uint8_t mod = (ins.modrm >> 6u) & 3u;
        const std::uint8_t rm  = ins.modrm & 7u;
        if (mod != 2u) {
            return std::nullopt;
        }
        const std::uint8_t rexB = (ins.rex & 1u) != 0u ? 8u : 0u;
        if (ins.hasSib) {
            const std::uint8_t idx = (ins.sib >> 3u) & 7u;
            const std::uint8_t bas = ins.sib & 7u;
            const std::uint8_t rexX = (ins.rex & 2u) != 0u ? 8u : 0u;
            if ((idx | rexX) != 4u) {
                return std::nullopt;
            }
            const std::uint8_t baseReg = bas | rexB;
            if (baseReg == 4u) {
                return std::nullopt;
            }
            return std::pair{baseReg, ins.disp};
        }
        const std::uint8_t baseReg = rm | rexB;
        if (baseReg == 4u) {
            return std::nullopt;
        }
        return std::pair{baseReg, ins.disp};
    }

    [[nodiscard]] auto decodeRipLeaTargetX64(const X64Insn& ins) noexcept -> std::optional<std::uint32_t> {
        if (ins.isVexOrEvex || ins.opcodeLen != 1u || ins.op0 != 0x8Du || !ins.hasModrm || !ins.hasDisp ||
            ins.dispSize != 4u) {
            return std::nullopt;
        }
        if ((ins.modrm & 0xC7u) != 0x05u) {
            return std::nullopt;
        }
        const auto tgt = static_cast<std::int64_t>(ins.rva) + ins.len + ins.disp;
        return tgt > 0 ? std::optional<std::uint32_t>{static_cast<std::uint32_t>(tgt)} : std::nullopt;
    }

    [[nodiscard]] auto decodeDirectCallTargetX64(const ParsedPe& pe, const X64Insn& ins) noexcept
            -> std::optional<std::uint32_t> {
        if (ins.isVexOrEvex || ins.opcodeLen != 1u || (ins.op0 != 0xE8u && ins.op0 != 0xE9u) || ins.immSize != 4u) {
            return std::nullopt;
        }
        std::int32_t rel = 0;
        std::memcpy(&rel, pe.image.data() + ins.rva + ins.immOffset, sizeof(rel));
        const auto tgt = static_cast<std::int64_t>(ins.rva) + ins.len + rel;
        if (tgt <= 0 || !pe.text.contains(static_cast<std::uint32_t>(tgt))) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(tgt);
    }

    [[nodiscard]] auto decodeJzTargetX64(const ParsedPe& pe, const X64Insn& ins) noexcept -> std::optional<std::uint32_t> {
        if (ins.isVexOrEvex) {
            return std::nullopt;
        }
        std::int64_t rel = 0;
        if (ins.opcodeLen == 1u && ins.op0 == 0x74u && ins.immSize == 1u) {
            rel = static_cast<std::int8_t>(pe.image[ins.rva + ins.immOffset]);
        } else if (ins.opcodeLen == 2u && ins.op0 == 0x0Fu && ins.op1 == 0x84u && ins.immSize == 4u) {
            std::int32_t d32 = 0;
            std::memcpy(&d32, pe.image.data() + ins.rva + ins.immOffset, sizeof(d32));
            rel = d32;
        } else {
            return std::nullopt;
        }
        const auto tgt = static_cast<std::int64_t>(ins.rva) + ins.len + rel;
        return tgt > 0 ? std::optional<std::uint32_t>{static_cast<std::uint32_t>(tgt)} : std::nullopt;
    }

    [[nodiscard]] auto isUnconditionalTerminatorX64(const X64Insn& ins) noexcept -> bool {
        if (ins.isVexOrEvex) {
            return false;
        }
        if (ins.opcodeLen == 1u) {
            if (ins.op0 == 0xE9u || ins.op0 == 0xEBu || ins.op0 == 0xC3u || ins.op0 == 0xC2u || ins.op0 == 0xCCu) {
                return true;
            }
            if (ins.op0 == 0xFFu && ins.hasModrm && ((ins.modrm >> 3u) & 7u) == 4u) {
                return true;
            }
        } else if (ins.opcodeLen == 2u && ins.op0 == 0x0Fu) {
            if (ins.op1 == 0x0Bu || ins.op1 == 0xB9u) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] auto findTextRipLeaRefsX64(const ParsedPe& pe, const std::unordered_set<std::uint32_t>& targets)
            -> std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> {
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> out;
        if (targets.empty()) {
            return out;
        }
        std::uint32_t minT = UINT32_MAX;
        std::uint32_t maxT = 0;
        for (const auto t: targets) {
            minT = std::min(minT, t);
            maxT = std::max(maxT, t);
            out.emplace(t, std::vector<std::uint32_t>{});
        }

        const std::size_t textEnd = std::min<std::size_t>(pe.image.size(), pe.text.end());
        const auto* const base    = pe.image.data();
        std::size_t       pos     = static_cast<std::size_t>(pe.text.rva) + 1u;
        while (pos + 6u <= textEnd) {
            const void* found = std::memchr(base + pos, 0x8D, textEnd - 5u - pos);
            if (found == nullptr) {
                break;
            }
            const auto         idx = static_cast<std::size_t>(static_cast<const std::uint8_t*>(found) - base);
            const std::uint8_t b0  = base[idx - 1u];
            if ((b0 == 0x48u || b0 == 0x4Cu) && (base[idx + 1u] & 0xC7u) == 0x05u) {
                std::int32_t disp = 0;
                std::memcpy(&disp, base + idx + 2u, sizeof(disp));
                const auto insnRva = static_cast<std::int64_t>(idx - 1u);
                const auto tgt     = insnRva + 7 + disp;
                if (tgt >= static_cast<std::int64_t>(minT) && tgt <= static_cast<std::int64_t>(maxT)) {
                    const auto u32 = static_cast<std::uint32_t>(tgt);
                    if (auto it = out.find(u32); it != out.end()) {
                        it->second.push_back(static_cast<std::uint32_t>(insnRva));
                    }
                }
            }
            pos = idx + 1u;
        }
        return out;
    }

    [[nodiscard]] auto findTextDirectCallsX64(const ParsedPe& pe, const std::unordered_set<std::uint32_t>& targets)
            -> std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> {
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> out;
        if (targets.empty()) {
            return out;
        }
        std::uint32_t minT = UINT32_MAX;
        std::uint32_t maxT = 0;
        for (const auto t: targets) {
            minT = std::min(minT, t);
            maxT = std::max(maxT, t);
            out.emplace(t, std::vector<std::uint32_t>{});
        }
        const std::size_t textEnd = std::min<std::size_t>(pe.image.size(), pe.text.end());
        const auto* const base    = pe.image.data();
        for (const std::uint8_t op: {std::uint8_t{0xE8u}, std::uint8_t{0xE9u}}) {
            std::size_t pos = pe.text.rva;
            while (pos + 5u <= textEnd) {
                const void* found = std::memchr(base + pos, op, textEnd - 4u - pos);
                if (found == nullptr) {
                    break;
                }
                const auto   idx  = static_cast<std::size_t>(static_cast<const std::uint8_t*>(found) - base);
                std::int32_t disp = 0;
                std::memcpy(&disp, base + idx + 1u, sizeof(disp));
                const auto tgt = static_cast<std::int64_t>(idx) + 5 + disp;
                if (tgt >= static_cast<std::int64_t>(minT) && tgt <= static_cast<std::int64_t>(maxT)) {
                    const auto u32 = static_cast<std::uint32_t>(tgt);
                    if (auto it = out.find(u32); it != out.end()) {
                        it->second.push_back(static_cast<std::uint32_t>(idx));
                    }
                }
                pos = idx + 1u;
            }
        }
        return out;
    }

    [[nodiscard]] auto looksLikeDiscardingFreeX64(const ParsedPe& pe, const FuncRange fn) -> bool {
        const auto insns = decodeFunctionX64(pe, fn);
        bool       has10 = false;
        bool       has60 = false;
        for (const auto& ins: insns) {
            if (!ins.isVexOrEvex && ins.opcodeLen == 1u && ins.op0 == 0x8Bu && ins.hasModrm && ins.hasDisp &&
                ins.dispSize == 1u && ((ins.modrm >> 6u) & 3u) == 1u) {
                if (ins.disp == 0x10) {
                    has10 = true;
                } else if (ins.disp == 0x60) {
                    has60 = true;
                }
            }
        }
        return has10 && has60;
    }

    [[nodiscard]] auto resolveX64(const ParsedPe& pe) -> std::expected<OilpanPatchPlan, std::string> {
        OilpanPatchPlan out{};
        out.machine       = pe.machine;
        out.timeDateStamp = pe.timeDateStamp;
        out.sizeOfImage   = pe.sizeOfImage;

        const auto atomicStrs = pe.findAllExactCStringInRdata("CppGC.AtomicSweep");
        const auto finishStrs = pe.findAllExactCStringInRdata("CppGC.SweepFinish");
        const auto concurStrs = pe.findAllExactCStringInRdata("CppGC.ConcurrentSweep");
        if (atomicStrs.empty() || finishStrs.empty() || concurStrs.empty()) {
            return std::unexpected("QQNT.dll missing expected Oilpan trace strings (not a Chromium/V8 Oilpan image)");
        }

        std::unordered_set<std::uint32_t> strTargets;
        strTargets.insert(atomicStrs.begin(), atomicStrs.end());
        strTargets.insert(finishStrs.begin(), finishStrs.end());
        strTargets.insert(concurStrs.begin(), concurStrs.end());
        const auto strRefs = findTextRipLeaRefsX64(pe, strTargets);

        std::unordered_set<FuncRange, FuncRangeHash> atomicFns;
        for (const auto s: atomicStrs) {
            for (const auto ref: strRefs.at(s)) {
                if (const auto fn = pe.findFunction(ref)) {
                    atomicFns.insert(*fn);
                }
            }
        }
        if (atomicFns.empty()) {
            return std::unexpected("no .pdata function references 'CppGC.AtomicSweep'");
        }

        struct ClobberMatch {
            FuncRange     fn;
            X64Insn       clobber;
            std::uint32_t disp{0};
        };
        std::vector<ClobberMatch> clobberMatches;

        for (const auto& fn: atomicFns) {
            const auto insns = decodeFunctionX64(pe, fn);

            bool verifiedRef = false;
            for (const auto& ins: insns) {
                if (const auto tgt = decodeRipLeaTargetX64(ins);
                    tgt && std::ranges::find(atomicStrs, *tgt) != atomicStrs.end()) {
                    verifiedRef = true;
                    break;
                }
            }
            if (!verifiedRef) {
                continue;
            }

            std::unordered_set<std::uint64_t> written32;
            for (const auto& ins: insns) {
                if (ins.isVexOrEvex || ins.opcodeLen != 1u) {
                    continue;
                }
                const auto bd = extractBaseDisp32X64(ins);
                if (!bd || bd->second < 0x40 || bd->second > 0x400) {
                    continue;
                }
                const std::uint64_t key =
                        (static_cast<std::uint64_t>(bd->first) << 32u) | static_cast<std::uint32_t>(bd->second);

                if (ins.op0 == 0x89u && (ins.rex & 0x08u) == 0u) {
                    written32.insert(key);
                }

                else if (ins.op0 == 0xC6u && ((ins.modrm >> 3u) & 7u) == 0u && ins.immSize == 1u &&
                         pe.image[ins.rva + ins.immOffset] == 0x00u && written32.contains(key)) {
                    clobberMatches.push_back(ClobberMatch{
                            .fn      = fn,
                            .clobber = ins,
                            .disp    = static_cast<std::uint32_t>(bd->second),
                    });
                }
            }
        }

        if (clobberMatches.empty()) {
            out.status = OilpanResolveStatus::NotAffected;
            out.note   = "SweeperImpl::Start has no free_memory_handling zero-clobber (not affected or already patched)";
            return out;
        }
        if (clobberMatches.size() != 1u) {
            return std::unexpected(
                    std::format("ambiguous SweeperImpl::Start zero-clobber matches ({})", clobberMatches.size()));
        }

        const auto& site0Match       = clobberMatches[0];
        out.freeMemoryHandlingOffset = site0Match.disp;
        const auto nopBytes          = makeCanonicalNopX64(site0Match.clobber.len);
        if (!nopBytes) {
            return std::unexpected(std::format("unsupported Site 0 instruction length {}", site0Match.clobber.len));
        }
        out.site0.rva         = site0Match.clobber.rva;
        out.site0.functionRva = site0Match.fn.begin;
        out.site0.expectedOriginal.assign(pe.image.data() + site0Match.clobber.rva,
                                          pe.image.data() + site0Match.clobber.rva + site0Match.clobber.len);
        out.site0.replacement = *nopBytes;

        std::unordered_set<FuncRange, FuncRangeHash> finishFns;
        for (const auto s: finishStrs) {
            for (const auto ref: strRefs.at(s)) {
                if (const auto fn = pe.findFunction(ref)) {
                    finishFns.insert(*fn);
                }
            }
        }
        if (finishFns.empty()) {
            return std::unexpected("no .pdata function references 'CppGC.SweepFinish'");
        }

        bool finishGatedByFreeHandling = false;
        for (const auto& fn: finishFns) {
            const auto insns = decodeFunctionX64(pe, fn);
            for (std::size_t i = 0; i < insns.size(); ++i) {
                const auto& ins = insns[i];
                if (ins.isVexOrEvex || ins.opcodeLen != 1u || ins.op0 != 0x80u || ((ins.modrm >> 3u) & 7u) != 7u ||
                    ins.immSize != 1u || pe.image[ins.rva + ins.immOffset] != 0x01u) {
                    continue;
                }
                const auto bd = extractBaseDisp32X64(ins);
                if (!bd || static_cast<std::uint32_t>(bd->second) != out.freeMemoryHandlingOffset) {
                    continue;
                }

                for (std::size_t k = i + 1u; k < std::min(insns.size(), i + 9u); ++k) {
                    if (decodeDirectCallTargetX64(pe, insns[k]).has_value()) {
                        finishGatedByFreeHandling = true;
                        out.finishIfRunningRva    = fn.begin;
                        break;
                    }
                }
                if (finishGatedByFreeHandling) {
                    break;
                }
            }
            if (finishGatedByFreeHandling) {
                break;
            }
        }

        if (!finishGatedByFreeHandling) {
            out.status = OilpanResolveStatus::NotAffected;
            out.note   = "FinishIfRunning is not gated by free_memory_handling (upstream Chrome 145+ fix present)";
            out.site0  = {};
            return out;
        }

        verifyDecommitPooledPagesFlag(pe, out);
        if (out.decommitFlagVerified && out.decommitFlagDefault == 0u) {
            return std::unexpected("v8_flags.decommit_pooled_pages default is 0; refusing to patch");
        }

        std::unordered_set<FuncRange, FuncRangeHash> visitCandidates;
        for (const auto s: concurStrs) {
            for (const auto ref: strRefs.at(s)) {
                const auto fn = pe.findFunction(ref);
                if (!fn) {
                    continue;
                }
                for (const auto& ins: decodeFunctionX64(pe, *fn)) {
                    if (const auto callee = decodeDirectCallTargetX64(pe, ins)) {
                        if (const auto cfn = pe.findFunction(*callee);
                            cfn && cfn->begin == *callee && (cfn->end - cfn->begin) >= 0x400u) {
                            visitCandidates.insert(*cfn);
                        }
                    }
                }
            }
        }

        std::uint32_t freeFreeListRva   = 0;
        std::uint32_t discardingFreeRva = 0;
        for (const auto& vfn: visitCandidates) {
            for (const auto& ins: decodeFunctionX64(pe, vfn)) {
                const auto tgt = decodeRipLeaTargetX64(ins);
                if (!tgt || !pe.rdata.contains(*tgt) || (*tgt & 7u) != 0u) {
                    continue;
                }
                const auto slot0Va = pe.readAt<std::uint64_t>(*tgt);
                const auto slot1Va = pe.readAt<std::uint64_t>(*tgt + 8u);
                if (!slot0Va || !slot1Va) {
                    continue;
                }
                const auto s0 = pe.vaToRva(*slot0Va);
                const auto s1 = pe.vaToRva(*slot1Va);
                if (!s0 || !s1 || !pe.text.contains(*s0) || !pe.text.contains(*s1)) {
                    continue;
                }
                const auto s1Fn = pe.findFunction(*s1);
                if (!s1Fn || s1Fn->begin != *s1 || (s1Fn->end - s1Fn->begin) >= 0x180u) {
                    continue;
                }
                for (const auto& s1i: decodeFunctionX64(pe, *s1Fn)) {
                    if (const auto sub = decodeDirectCallTargetX64(pe, s1i)) {
                        if (const auto subFn = pe.findFunction(*sub);
                            subFn && subFn->begin == *sub && looksLikeDiscardingFreeX64(pe, *subFn)) {
                            freeFreeListRva   = *s1;
                            discardingFreeRva = *sub;
                            break;
                        }
                    }
                }
                if (freeFreeListRva != 0) {
                    break;
                }
            }
            if (freeFreeListRva != 0) {
                break;
            }
        }

        if (freeFreeListRva == 0 || discardingFreeRva == 0) {
            return std::unexpected("failed to locate DiscardingFreeHandler::FreeFreeList / Free anchors");
        }
        out.freeFreeListRva   = freeFreeListRva;
        out.discardingFreeRva = discardingFreeRva;

        std::unordered_set<std::uint32_t> vtables;
        for (const auto hit: pe.findPointerRvaInSection(pe.rdata, freeFreeListRva)) {
            if (hit < pe.rdata.rva + 8u) {
                continue;
            }
            const std::uint32_t vt      = hit - 8u;
            const auto          slot0Va = pe.readAt<std::uint64_t>(vt);
            if (!slot0Va) {
                continue;
            }
            if (const auto s0 = pe.vaToRva(*slot0Va); s0 && pe.text.contains(*s0)) {
                vtables.insert(vt);
            }
        }
        if (vtables.empty()) {
            return std::unexpected("no DiscardingFreeHandler vtables found in .rdata");
        }
        out.engineBVtableCount = static_cast<std::uint32_t>(vtables.size());

        const auto vtRefs = findTextRipLeaRefsX64(pe, vtables);
        const auto dfRefs = findTextDirectCallsX64(pe, {discardingFreeRva});

        struct FnRefs {
            std::unordered_set<std::uint32_t> vtableRefInsns;
            std::size_t                       callCount{0};
        };
        std::unordered_map<FuncRange, FnRefs, FuncRangeHash> engineBFns;

        for (const auto& [vt, refs]: vtRefs) {
            for (const auto r: refs) {
                if (const auto fn = pe.findFunction(r)) {
                    engineBFns[*fn].vtableRefInsns.insert(r);
                }
            }
        }

        std::unordered_set<std::uint32_t> helperFns;
        if (auto it = dfRefs.find(discardingFreeRva); it != dfRefs.end()) {
            for (const auto c: it->second) {
                const auto fn = pe.findFunction(c);
                if (!fn || fn->begin == freeFreeListRva) {
                    continue;
                }
                if (engineBFns.contains(*fn)) {
                    ++engineBFns[*fn].callCount;
                } else if ((fn->end - fn->begin) < 0x100u) {
                    helperFns.insert(fn->begin);
                } else {
                    ++engineBFns[*fn].callCount;
                }
            }
        }
        if (!helperFns.empty()) {
            const auto helperCalls = findTextDirectCallsX64(pe, helperFns);
            for (const auto& [h, refs]: helperCalls) {
                for (const auto r: refs) {
                    if (const auto fn = pe.findFunction(r)) {
                        ++engineBFns[*fn].callCount;
                    }
                }
            }
        }

        if (engineBFns.empty()) {
            return std::unexpected("no functions reference DiscardingFreeHandler vtables");
        }

        std::vector<FuncRange> sortedFns;
        sortedFns.reserve(engineBFns.size());
        for (const auto& fn: engineBFns | std::views::keys) {
            sortedFns.push_back(fn);
        }
        std::ranges::sort(sortedFns, {}, &FuncRange::begin);

        for (const auto& fn: sortedFns) {
            const auto insns = decodeFunctionX64(pe, fn);
            std::unordered_map<std::uint32_t, std::size_t> idxByAddr;
            idxByAddr.reserve(insns.size());
            std::unordered_set<std::uint32_t> verifiedVtRefs;
            for (std::size_t i = 0; i < insns.size(); ++i) {
                idxByAddr.emplace(insns[i].rva, i);
                if (const auto tgt = decodeRipLeaTargetX64(insns[i]); tgt && vtables.contains(*tgt)) {
                    verifiedVtRefs.insert(insns[i].rva);
                }
            }
            if (verifiedVtRefs.empty()) {
                return std::unexpected(std::format(
                        "Engine B caller {:#x} invokes DiscardingFreeHandler without a verified vtable guard (fail-closed)",
                        fn.begin));
            }

            auto blockContainsVtRef = [&](const std::uint32_t startAddr) -> bool {
                const auto it = idxByAddr.find(startAddr);
                if (it == idxByAddr.end()) {
                    return false;
                }
                const std::size_t limit = std::min(insns.size(), it->second + 40u);
                for (std::size_t k = it->second; k < limit; ++k) {
                    if (verifiedVtRefs.contains(insns[k].rva)) {
                        return true;
                    }
                    if (isUnconditionalTerminatorX64(insns[k])) {
                        return false;
                    }
                }
                return false;
            };

            std::vector<X64Insn> guards;
            for (std::size_t i = 0; i < insns.size(); ++i) {
                const auto& ins = insns[i];

                if (ins.isVexOrEvex || ins.opcodeLen != 1u || ins.op0 != 0x80u || !ins.hasModrm ||
                    ((ins.modrm >> 6u) & 3u) == 3u || ((ins.modrm >> 3u) & 7u) != 7u || ins.immSize != 1u ||
                    pe.image[ins.rva + ins.immOffset] != 0x01u) {
                    continue;
                }
                const std::size_t lookEnd = std::min(insns.size(), i + 4u);
                for (std::size_t look = i + 1u; look < lookEnd; ++look) {
                    if (const auto jzTgt = decodeJzTargetX64(pe, insns[look])) {
                        if (blockContainsVtRef(*jzTgt)) {
                            guards.push_back(ins);
                        }
                        break;
                    }
                }
            }

            if (guards.size() != 1u) {
                return std::unexpected(std::format(
                        "Engine B function {:#x} matched {} guards (expected exactly 1; fail-closed)",
                        fn.begin,
                        guards.size()));
            }

            const auto& g      = guards[0];
            const auto  immRva = g.rva + g.immOffset;
            out.engineBGuards.push_back(OilpanPatchSite{
                    .rva              = immRva,
                    .functionRva      = fn.begin,
                    .expectedOriginal = {0x01u},
                    .replacement      = {0xFFu},
            });
        }

        out.status = OilpanResolveStatus::Vulnerable;
        out.note   = std::format("x64 Engine A restorable (Site0={:#x} [{}B], disp=+{:#x}, EngineB guards={})",
                                 out.site0.rva,
                                 out.site0.expectedOriginal.size(),
                                 out.freeMemoryHandlingOffset,
                                 out.engineBGuards.size());
        return out;
    }

    [[nodiscard]] auto readU32(const ParsedPe& pe, const std::uint32_t rva) noexcept -> std::uint32_t {
        std::uint32_t w = 0;
        if (static_cast<std::size_t>(rva) + 4u <= pe.image.size()) {
            std::memcpy(&w, pe.image.data() + rva, sizeof(w));
        }
        return w;
    }

    [[nodiscard]] auto decodeBranchArm64(const std::uint32_t rva, const std::uint32_t w, const bool link) noexcept
            -> std::optional<std::uint32_t> {
        const std::uint32_t expect = link ? 0x94000000u : 0x14000000u;
        if ((w & 0xFC000000u) != expect) {
            return std::nullopt;
        }
        const auto rel = signExtend(w & 0x3FFFFFFu, 26u) * 4;
        const auto tgt = static_cast<std::int64_t>(rva) + rel;
        return tgt > 0 ? std::optional<std::uint32_t>{static_cast<std::uint32_t>(tgt)} : std::nullopt;
    }

    [[nodiscard]] auto decodeBeqArm64(const std::uint32_t rva, const std::uint32_t w) noexcept
            -> std::optional<std::uint32_t> {

        if ((w & 0xFF00001Fu) != 0x54000000u) {
            return std::nullopt;
        }
        const auto rel = signExtend((w >> 5u) & 0x7FFFFu, 19u) * 4;
        const auto tgt = static_cast<std::int64_t>(rva) + rel;
        return tgt > 0 ? std::optional<std::uint32_t>{static_cast<std::uint32_t>(tgt)} : std::nullopt;
    }

    [[nodiscard]] auto isUnconditionalTerminatorArm64(const std::uint32_t w) noexcept -> bool {
        if ((w & 0xFC000000u) == 0x14000000u) {
            return true;
        }
        if ((w & 0xFFFFFC1Fu) == 0xD65F0000u) {
            return true;
        }
        if ((w & 0xFFE0001Fu) == 0xD4200000u) {
            return true;
        }
        if ((w & 0xFFFF0000u) == 0x00000000u) {
            return true;
        }
        return false;
    }

    [[nodiscard]] auto findTextAdrpRefsArm64(const ParsedPe& pe, const std::unordered_set<std::uint32_t>& targets)
            -> std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> {
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> out;
        if (targets.empty()) {
            return out;
        }
        std::unordered_set<std::uint32_t> targetPages;
        for (const auto t: targets) {
            targetPages.insert(t & ~0xFFFu);
            out.emplace(t, std::vector<std::uint32_t>{});
        }
        const std::uint32_t textEnd =
                static_cast<std::uint32_t>(std::min<std::size_t>(pe.image.size(), pe.text.end()));
        for (std::uint32_t p = pe.text.rva; p + 8u <= textEnd; p += 4u) {
            const std::uint32_t w = readU32(pe, p);
            if ((w & 0x9F000000u) != 0x90000000u) {
                continue;
            }
            const std::uint64_t imm = (((w >> 5u) & 0x7FFFFu) << 2u) | ((w >> 29u) & 3u);
            const auto          pg  = static_cast<std::int64_t>(p & ~0xFFFu) + (signExtend(imm, 21u) << 12u);
            if (pg < 0 || !targetPages.contains(static_cast<std::uint32_t>(pg))) {
                continue;
            }
            const std::uint32_t rd = w & 0x1Fu;
            for (std::uint32_t j = 1u; j <= 8u && p + j * 4u + 4u <= textEnd; ++j) {
                const std::uint32_t w2 = readU32(pe, p + j * 4u);
                if ((w2 & 0xFFC00000u) == 0x91000000u && ((w2 >> 5u) & 0x1Fu) == rd) {
                    const std::uint32_t lo  = (w2 >> 10u) & 0xFFFu;
                    const std::uint32_t tgt = static_cast<std::uint32_t>(pg) + lo;
                    if (auto it = out.find(tgt); it != out.end()) {
                        it->second.push_back(p + j * 4u);
                    }
                    if ((w2 & 0x1Fu) == rd) {
                        break;
                    }
                }
                if ((w2 & 0x9F000000u) == 0x90000000u && (w2 & 0x1Fu) == rd) {
                    break;
                }
            }
        }
        return out;
    }

    [[nodiscard]] auto findTextCallsArm64(const ParsedPe& pe, const std::unordered_set<std::uint32_t>& targets)
            -> std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> {
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> out;
        for (const auto t: targets) {
            out.emplace(t, std::vector<std::uint32_t>{});
        }
        const std::uint32_t textEnd =
                static_cast<std::uint32_t>(std::min<std::size_t>(pe.image.size(), pe.text.end()));
        for (std::uint32_t p = pe.text.rva; p + 4u <= textEnd; p += 4u) {
            const std::uint32_t w   = readU32(pe, p);
            const std::uint32_t top = w & 0xFC000000u;
            if (top != 0x94000000u && top != 0x14000000u) {
                continue;
            }
            const auto rel = signExtend(w & 0x3FFFFFFu, 26u) * 4;
            const auto tgt = static_cast<std::int64_t>(p) + rel;
            if (tgt > 0) {
                if (auto it = out.find(static_cast<std::uint32_t>(tgt)); it != out.end()) {
                    it->second.push_back(p);
                }
            }
        }
        return out;
    }

    [[nodiscard]] auto looksLikeDiscardingFreeArm64(const ParsedPe& pe, const FuncRange fn) noexcept -> bool {
        bool has10 = false;
        bool has60 = false;
        for (std::uint32_t p = fn.begin; p + 4u <= fn.end; p += 4u) {
            const std::uint32_t w = readU32(pe, p);

            if ((w & 0xFFC00000u) == 0xF9400000u) {
                const std::uint32_t off = ((w >> 10u) & 0xFFFu) * 8u;
                if (off == 0x10u) {
                    has10 = true;
                } else if (off == 0x60u) {
                    has60 = true;
                }
            }
        }
        return has10 && has60;
    }

    [[nodiscard]] auto resolveArm64(const ParsedPe& pe) -> std::expected<OilpanPatchPlan, std::string> {
        OilpanPatchPlan out{};
        out.machine       = pe.machine;
        out.timeDateStamp = pe.timeDateStamp;
        out.sizeOfImage   = pe.sizeOfImage;

        const auto atomicStrs = pe.findAllExactCStringInRdata("CppGC.AtomicSweep");
        const auto finishStrs = pe.findAllExactCStringInRdata("CppGC.SweepFinish");
        const auto concurStrs = pe.findAllExactCStringInRdata("CppGC.ConcurrentSweep");
        if (atomicStrs.empty() || finishStrs.empty() || concurStrs.empty()) {
            return std::unexpected("QQNT-arm64.dll missing expected Oilpan trace strings");
        }

        std::unordered_set<std::uint32_t> strTargets;
        strTargets.insert(atomicStrs.begin(), atomicStrs.end());
        strTargets.insert(finishStrs.begin(), finishStrs.end());
        strTargets.insert(concurStrs.begin(), concurStrs.end());
        const auto strRefs = findTextAdrpRefsArm64(pe, strTargets);

        std::unordered_set<FuncRange, FuncRangeHash> atomicFns;
        for (const auto s: atomicStrs) {
            for (const auto ref: strRefs.at(s)) {
                if (const auto fn = pe.findFunction(ref)) {
                    atomicFns.insert(*fn);
                }
            }
        }
        if (atomicFns.empty()) {
            return std::unexpected("no ARM64 .pdata function references 'CppGC.AtomicSweep'");
        }

        struct ClobberArm64 {
            FuncRange     fn;
            std::uint32_t rva{0};
            std::uint32_t insn{0};
            std::uint32_t disp{0};
        };
        std::vector<ClobberArm64> clobbers;

        for (const auto& fn: atomicFns) {
            std::unordered_set<std::uint64_t> written32;
            for (std::uint32_t p = fn.begin; p + 4u <= fn.end; p += 4u) {
                const std::uint32_t w = readU32(pe, p);

                if ((w & 0xFFC00000u) == 0xB9000000u) {
                    const std::uint32_t rn  = (w >> 5u) & 0x1Fu;
                    const std::uint32_t off = ((w >> 10u) & 0xFFFu) * 4u;
                    if (rn != 31u && off >= 0x40u && off <= 0x400u) {
                        written32.insert((static_cast<std::uint64_t>(rn) << 32u) | off);
                    }
                }

                else if ((w & 0xFFC0001Fu) == 0x3900001Fu) {
                    const std::uint32_t rn  = (w >> 5u) & 0x1Fu;
                    const std::uint32_t off = (w >> 10u) & 0xFFFu;
                    const std::uint64_t key = (static_cast<std::uint64_t>(rn) << 32u) | off;
                    if (rn != 31u && off >= 0x40u && off <= 0x400u && written32.contains(key)) {
                        clobbers.push_back({fn, p, w, off});
                    }
                }
            }
        }

        if (clobbers.empty()) {
            out.status = OilpanResolveStatus::NotAffected;
            out.note   = "ARM64 SweeperImpl::Start has no free_memory_handling zero-clobber (not affected)";
            return out;
        }
        if (clobbers.size() != 1u) {
            return std::unexpected(
                    std::format("ambiguous ARM64 SweeperImpl::Start zero-clobber matches ({})", clobbers.size()));
        }

        const auto& c                = clobbers[0];
        out.freeMemoryHandlingOffset = c.disp;
        out.site0.rva                = c.rva;
        out.site0.functionRva        = c.fn.begin;
        out.site0.expectedOriginal.resize(4u);
        std::memcpy(out.site0.expectedOriginal.data(), &c.insn, 4u);
        out.site0.replacement.resize(4u);
        std::memcpy(out.site0.replacement.data(), &kArm64NopInsn, 4u);

        std::unordered_set<FuncRange, FuncRangeHash> finishFns;
        for (const auto s: finishStrs) {
            for (const auto ref: strRefs.at(s)) {
                if (const auto fn = pe.findFunction(ref)) {
                    finishFns.insert(*fn);
                }
            }
        }
        bool finishGated = false;
        for (const auto& fn: finishFns) {
            for (std::uint32_t p = fn.begin; p + 12u <= fn.end; p += 4u) {
                const std::uint32_t w = readU32(pe, p);

                if ((w & 0xFFC00000u) == 0x39400000u && ((w >> 10u) & 0xFFFu) == out.freeMemoryHandlingOffset) {
                    const std::uint32_t rt = w & 0x1Fu;
                    for (std::uint32_t j = 1u; j <= 4u && p + j * 4u + 4u <= fn.end; ++j) {
                        const std::uint32_t w2 = readU32(pe, p + j * 4u);

                        if ((w2 & 0xFFFFFC1Fu) == 0x7100041Fu && ((w2 >> 5u) & 0x1Fu) == rt) {
                            finishGated            = true;
                            out.finishIfRunningRva = fn.begin;
                            break;
                        }
                    }
                    if (finishGated) {
                        break;
                    }
                }
            }
            if (finishGated) {
                break;
            }
        }
        if (!finishGated) {
            out.status = OilpanResolveStatus::NotAffected;
            out.note   = "ARM64 FinishIfRunning is not gated by free_memory_handling (upstream Chrome 145+ fix present)";
            out.site0  = {};
            return out;
        }

        verifyDecommitPooledPagesFlag(pe, out);
        if (out.decommitFlagVerified && out.decommitFlagDefault == 0u) {
            return std::unexpected("ARM64 v8_flags.decommit_pooled_pages default is 0; refusing to patch");
        }

        std::unordered_set<FuncRange, FuncRangeHash> visitCandidates;
        for (const auto s: concurStrs) {
            for (const auto ref: strRefs.at(s)) {
                const auto fn = pe.findFunction(ref);
                if (!fn) {
                    continue;
                }
                for (std::uint32_t p = fn->begin; p + 4u <= fn->end; p += 4u) {
                    if (const auto callee = decodeBranchArm64(p, readU32(pe, p), true)) {
                        if (const auto cfn = pe.findFunction(*callee);
                            cfn && cfn->begin == *callee && (cfn->end - cfn->begin) >= 0x400u) {
                            visitCandidates.insert(*cfn);
                        }
                    }
                }
            }
        }

        std::uint32_t freeFreeListRva   = 0;
        std::uint32_t discardingFreeRva = 0;
        for (const auto& vfn: visitCandidates) {
            std::array<std::uint32_t, 32> regPage{};
            std::array<bool, 32>          regValid{};
            for (std::uint32_t p = vfn.begin; p + 4u <= vfn.end; p += 4u) {
                const std::uint32_t w = readU32(pe, p);
                if ((w & 0x9F000000u) == 0x90000000u) {
                    const std::uint32_t rd  = w & 0x1Fu;
                    const std::uint64_t imm = (((w >> 5u) & 0x7FFFFu) << 2u) | ((w >> 29u) & 3u);
                    const auto          pg  = static_cast<std::int64_t>(p & ~0xFFFu) + (signExtend(imm, 21u) << 12u);
                    if (pg >= 0) {
                        regPage[rd]  = static_cast<std::uint32_t>(pg);
                        regValid[rd] = true;
                    }
                } else if ((w & 0xFFC00000u) == 0x91000000u) {
                    const std::uint32_t rd = w & 0x1Fu;
                    const std::uint32_t rn = (w >> 5u) & 0x1Fu;
                    const std::uint32_t lo = (w >> 10u) & 0xFFFu;
                    if (regValid[rn]) {
                        const std::uint32_t tgt = regPage[rn] + lo;
                        if (pe.rdata.contains(tgt) && (tgt & 7u) == 0u) {
                            const auto slot0Va = pe.readAt<std::uint64_t>(tgt);
                            const auto slot1Va = pe.readAt<std::uint64_t>(tgt + 8u);
                            if (slot0Va && slot1Va) {
                                const auto s0 = pe.vaToRva(*slot0Va);
                                const auto s1 = pe.vaToRva(*slot1Va);
                                if (s0 && s1 && pe.text.contains(*s0) && pe.text.contains(*s1)) {
                                    const auto s1Fn = pe.findFunction(*s1);
                                    if (s1Fn && s1Fn->begin == *s1 && (s1Fn->end - s1Fn->begin) < 0x180u) {
                                        for (std::uint32_t q = s1Fn->begin; q + 4u <= s1Fn->end; q += 4u) {
                                            if (const auto sub = decodeBranchArm64(q, readU32(pe, q), true)) {
                                                if (const auto subFn = pe.findFunction(*sub);
                                                    subFn && subFn->begin == *sub &&
                                                    looksLikeDiscardingFreeArm64(pe, *subFn)) {
                                                    freeFreeListRva   = *s1;
                                                    discardingFreeRva = *sub;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    regValid[rd] = false;
                    if (freeFreeListRva != 0) {
                        break;
                    }
                }
            }
            if (freeFreeListRva != 0) {
                break;
            }
        }

        if (freeFreeListRva == 0 || discardingFreeRva == 0) {
            return std::unexpected("failed to locate ARM64 DiscardingFreeHandler::FreeFreeList / Free anchors");
        }
        out.freeFreeListRva   = freeFreeListRva;
        out.discardingFreeRva = discardingFreeRva;

        std::unordered_set<std::uint32_t> vtables;
        for (const auto hit: pe.findPointerRvaInSection(pe.rdata, freeFreeListRva)) {
            if (hit < pe.rdata.rva + 8u) {
                continue;
            }
            const std::uint32_t vt      = hit - 8u;
            const auto          slot0Va = pe.readAt<std::uint64_t>(vt);
            if (!slot0Va) {
                continue;
            }
            if (const auto s0 = pe.vaToRva(*slot0Va); s0 && pe.text.contains(*s0)) {
                vtables.insert(vt);
            }
        }
        if (vtables.empty()) {
            return std::unexpected("no ARM64 DiscardingFreeHandler vtables found");
        }
        out.engineBVtableCount = static_cast<std::uint32_t>(vtables.size());

        const auto vtRefs = findTextAdrpRefsArm64(pe, vtables);
        const auto dfRefs = findTextCallsArm64(pe, {discardingFreeRva});

        struct FnRefs {
            std::unordered_set<std::uint32_t> vtableRefInsns;
            std::size_t                       callCount{0};
        };
        std::unordered_map<FuncRange, FnRefs, FuncRangeHash> engineBFns;

        for (const auto& [vt, refs]: vtRefs) {
            for (const auto r: refs) {
                if (const auto fn = pe.findFunction(r)) {
                    engineBFns[*fn].vtableRefInsns.insert(r);
                }
            }
        }

        std::unordered_set<std::uint32_t> helperFns;
        if (auto it = dfRefs.find(discardingFreeRva); it != dfRefs.end()) {
            for (const auto r: it->second) {
                const auto fn = pe.findFunction(r);
                if (!fn || fn->begin == freeFreeListRva) {
                    continue;
                }
                if (engineBFns.contains(*fn)) {
                    ++engineBFns[*fn].callCount;
                } else if ((fn->end - fn->begin) < 0x100u) {
                    helperFns.insert(fn->begin);
                } else {
                    ++engineBFns[*fn].callCount;
                }
            }
        }
        if (!helperFns.empty()) {
            const auto helperCalls = findTextCallsArm64(pe, helperFns);
            for (const auto& [h, refs]: helperCalls) {
                for (const auto r: refs) {
                    if (const auto fn = pe.findFunction(r)) {
                        ++engineBFns[*fn].callCount;
                    }
                }
            }
        }

        std::vector<FuncRange> sortedFns;
        sortedFns.reserve(engineBFns.size());
        for (const auto& fn: engineBFns | std::views::keys) {
            sortedFns.push_back(fn);
        }
        std::ranges::sort(sortedFns, {}, &FuncRange::begin);

        for (const auto& fn: sortedFns) {
            const auto& vrset = engineBFns.at(fn).vtableRefInsns;
            if (vrset.empty()) {
                return std::unexpected(std::format(
                        "ARM64 Engine B caller {:#x} invokes DiscardingFreeHandler without a vtable guard (fail-closed)",
                        fn.begin));
            }

            auto blockContainsVtRef = [&](const std::uint32_t startAddr) -> bool {
                if (startAddr < fn.begin || startAddr >= fn.end || ((startAddr - fn.begin) & 3u) != 0u) {
                    return false;
                }
                for (std::uint32_t step = 0; step < 40u; ++step) {
                    const std::uint32_t cur = startAddr + step * 4u;
                    if (cur + 4u > fn.end) {
                        return false;
                    }
                    if (vrset.contains(cur)) {
                        return true;
                    }
                    if (isUnconditionalTerminatorArm64(readU32(pe, cur))) {
                        return false;
                    }
                }
                return false;
            };

            std::vector<std::pair<std::uint32_t, std::uint32_t>> guards;
            for (std::uint32_t p = fn.begin; p + 8u <= fn.end; p += 4u) {
                const std::uint32_t w = readU32(pe, p);

                if ((w & 0xFFFFFC1Fu) != 0x7100041Fu) {
                    continue;
                }
                for (std::uint32_t look = 1u; look <= 3u && p + look * 4u + 4u <= fn.end; ++look) {
                    const std::uint32_t brRva  = p + look * 4u;
                    const std::uint32_t brInsn = readU32(pe, brRva);
                    if (const auto beqTgt = decodeBeqArm64(brRva, brInsn)) {
                        if (blockContainsVtRef(*beqTgt)) {
                            guards.emplace_back(brRva, brInsn);
                        }
                        break;
                    }
                }
            }

            if (guards.size() != 1u) {
                return std::unexpected(std::format(
                        "ARM64 Engine B function {:#x} matched {} guards (expected exactly 1; fail-closed)",
                        fn.begin,
                        guards.size()));
            }

            OilpanPatchSite site{};
            site.rva         = guards[0].first;
            site.functionRva = fn.begin;
            site.expectedOriginal.resize(4u);
            std::memcpy(site.expectedOriginal.data(), &guards[0].second, 4u);
            site.replacement.resize(4u);
            std::memcpy(site.replacement.data(), &kArm64NopInsn, 4u);
            out.engineBGuards.push_back(std::move(site));
        }

        out.status = OilpanResolveStatus::Vulnerable;
        out.note   = std::format("ARM64 Engine A restorable (Site0={:#x} [4B], disp=+{:#x}, EngineB guards={})",
                                 out.site0.rva,
                                 out.freeMemoryHandlingOffset,
                                 out.engineBGuards.size());
        return out;
    }

}

auto OilpanResolver::resolve(const std::span<const std::uint8_t> mappedImage, const std::uintptr_t runtimeBase)
        -> std::expected<OilpanPatchPlan, std::string> {
    auto pe = parsePe(mappedImage, runtimeBase);
    if (!pe) {
        return std::unexpected(std::move(pe.error()));
    }
    if (pe->machine == kMachineAmd64) {
        return resolveX64(*pe);
    }
    if (pe->machine == kMachineArm64) {
        return resolveArm64(*pe);
    }
    return std::unexpected(std::format("unsupported machine architecture {:#06x}", pe->machine));
}

auto OilpanResolver::resolveLive(const std::uintptr_t moduleBase, const std::size_t moduleSize)
        -> std::expected<OilpanPatchPlan, std::string> {
    if (moduleBase == 0 || moduleSize < sizeof(PeDosHeader)) {
        return std::unexpected("invalid live QQNT.dll module bounds");
    }
    const auto* ptr = reinterpret_cast<const std::uint8_t*>(moduleBase);
    return resolve(std::span<const std::uint8_t>{ptr, moduleSize}, moduleBase);
}

}
