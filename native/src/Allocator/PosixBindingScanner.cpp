#include "CloverOptimize/Allocator/PosixBindingScanner.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(__linux__)
    #include <dlfcn.h>
    #include <elf.h>
    #include <link.h>
#elif defined(__APPLE__)
    #include <mach-o/dyld.h>
    #include <mach-o/loader.h>
    #include <mach-o/nlist.h>
#endif

namespace CloverOptimize::Allocator {
namespace {

    constexpr std::array<std::string_view, 32> kTrackedSymbols = {

            "free",
            "realloc",
            "malloc",
            "calloc",
            "posix_memalign",
            "aligned_alloc",
            "memalign",
            "valloc",
            "reallocarray",
            "malloc_usable_size",
            "malloc_size",
            "free_definite_size",

            "_ZdlPv",
            "_ZdaPv",
            "_ZdlPvm",
            "_ZdaPvm",
            "_ZdlPvSt11align_val_t",
            "_ZdaPvSt11align_val_t",
            "_ZdlPvmSt11align_val_t",
            "_ZdaPvmSt11align_val_t",
            "_ZdlPvRKSt9nothrow_t",
            "_ZdaPvRKSt9nothrow_t",
            "_ZdlPvSt11align_val_tRKSt9nothrow_t",
            "_ZdaPvSt11align_val_tRKSt9nothrow_t",
            "_Znwm",
            "_Znam",
            "_ZnwmRKSt9nothrow_t",
            "_ZnamRKSt9nothrow_t",
            "_ZnwmSt11align_val_t",
            "_ZnamSt11align_val_t",
            "_ZnwmSt11align_val_tRKSt9nothrow_t",
            "_ZnamSt11align_val_tRKSt9nothrow_t",
    };

    [[nodiscard]] auto isTrackedSymbol(const std::string_view name) noexcept -> bool {
        return std::ranges::find(kTrackedSymbols, name) != kTrackedSymbols.end();
    }

    [[nodiscard]] auto isCppOperatorSymbol(const std::string_view name) noexcept -> bool {
        return name.starts_with("_Zn") || name.starts_with("_Zd");
    }

    [[nodiscard]] auto stripLeadingUnderscore(const std::string_view raw) noexcept -> std::string_view {
        if (!raw.empty() && raw.front() == '_') {
            return raw.substr(1);
        }
        return raw;
    }

    [[nodiscard]] auto getOrCreateEntry(PosixBindingTable& table, const std::string_view symbol)
            -> SymbolBindingSlots& {
        for (auto& entry: table.symbols) {
            if (entry.symbol == symbol) {
                return entry;
            }
        }
        table.symbols.push_back(SymbolBindingSlots{
                .symbol         = std::string(symbol),
                .primarySlots   = {},
                .secondarySlots = {},
        });
        return table.symbols.back();
    }

    void appendUnique(std::vector<std::uintptr_t>& list, const std::uintptr_t addr) {
        if (addr == 0) {
            return;
        }
        if (std::ranges::find(list, addr) == list.end()) {
            list.push_back(addr);
        }
    }

    template <typename T>
    [[nodiscard]] auto readPod(const std::span<const std::uint8_t> buf, const std::size_t offset, T& out) noexcept
            -> bool {
        if (offset > buf.size() || sizeof(T) > buf.size() - offset) {
            return false;
        }
        std::memcpy(&out, buf.data() + offset, sizeof(T));
        return true;
    }

    [[nodiscard]] auto
    readBe32(const std::span<const std::uint8_t> buf, const std::size_t offset, std::uint32_t& out) noexcept -> bool {
        if (offset > buf.size() || 4u > buf.size() - offset) {
            return false;
        }
        out = (static_cast<std::uint32_t>(buf[offset]) << 24) | (static_cast<std::uint32_t>(buf[offset + 1]) << 16) |
              (static_cast<std::uint32_t>(buf[offset + 2]) << 8) | static_cast<std::uint32_t>(buf[offset + 3]);
        return true;
    }

    [[nodiscard]] auto readUleb128(const std::uint8_t*& p, const std::uint8_t* const end) noexcept
            -> std::optional<std::uint64_t> {
        std::uint64_t result = 0;
        int           shift  = 0;
        while (p < end) {
            const std::uint8_t byte = *p++;
            if (shift >= 64 || (shift == 63 && (byte & 0x7Fu) > 1u)) {
                return std::nullopt;
            }
            result |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0u) {
                return result;
            }
            shift += 7;
        }
        return std::nullopt;
    }

    [[nodiscard]] auto readSleb128(const std::uint8_t*& p, const std::uint8_t* const end) noexcept
            -> std::optional<std::int64_t> {
        std::uint64_t result = 0;
        int           shift  = 0;
        std::uint8_t  byte   = 0;
        while (p < end) {
            byte = *p++;
            if (shift < 64) {
                result |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
            }
            shift += 7;
            if ((byte & 0x80u) == 0u) {
                if (shift < 64 && (byte & 0x40u) != 0u) {
                    result |= (~std::uint64_t{0}) << shift;
                }
                return static_cast<std::int64_t>(result);
            }
            if (shift > 70) {
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    constexpr std::uint32_t kPtLoad    = 1;
    constexpr std::uint32_t kPtDynamic = 2;

    constexpr std::int64_t kDtNull     = 0;
    constexpr std::int64_t kDtPltRelSz = 2;
    constexpr std::int64_t kDtStrTab   = 5;
    constexpr std::int64_t kDtSymTab   = 6;
    constexpr std::int64_t kDtRela     = 7;
    constexpr std::int64_t kDtRelaSz   = 8;
    constexpr std::int64_t kDtRelaEnt  = 9;
    constexpr std::int64_t kDtStrSz    = 10;
    constexpr std::int64_t kDtSymEnt   = 11;
    constexpr std::int64_t kDtJmpRel   = 23;

    constexpr std::uint16_t kEmX86_64  = 62;
    constexpr std::uint16_t kEmAArch64 = 183;

    constexpr std::uint32_t kRX86_64_64       = 1;
    constexpr std::uint32_t kRX86_64_GlobDat  = 6;
    constexpr std::uint32_t kRX86_64_JumpSlot = 7;

    constexpr std::uint32_t kRAArch64_Abs64    = 257;
    constexpr std::uint32_t kRAArch64_GlobDat  = 1025;
    constexpr std::uint32_t kRAArch64_JumpSlot = 1026;

    struct RawElf64Ehdr {
        std::uint8_t  ident[16];
        std::uint16_t type;
        std::uint16_t machine;
        std::uint32_t version;
        std::uint64_t entry;
        std::uint64_t phoff;
        std::uint64_t shoff;
        std::uint32_t flags;
        std::uint16_t ehsize;
        std::uint16_t phentsize;
        std::uint16_t phnum;
        std::uint16_t shentsize;
        std::uint16_t shnum;
        std::uint16_t shstrndx;
    };

    struct RawElf64Phdr {
        std::uint32_t type;
        std::uint32_t flags;
        std::uint64_t offset;
        std::uint64_t vaddr;
        std::uint64_t paddr;
        std::uint64_t filesz;
        std::uint64_t memsz;
        std::uint64_t align;
    };

    struct RawElf64Dyn {
        std::int64_t  tag;
        std::uint64_t val;
    };

    struct RawElf64Sym {
        std::uint32_t name;
        std::uint8_t  info;
        std::uint8_t  other;
        std::uint16_t shndx;
        std::uint64_t value;
        std::uint64_t size;
    };

    struct RawElf64Rela {
        std::uint64_t offset;
        std::uint64_t info;
        std::int64_t  addend;
    };

    [[nodiscard]] auto isElfDirectPointerReloc(const std::uint16_t machine, const std::uint32_t type) noexcept -> bool {
        if (machine == kEmX86_64) {
            return type == kRX86_64_GlobDat || type == kRX86_64_64;
        }
        if (machine == kEmAArch64) {
            return type == kRAArch64_GlobDat || type == kRAArch64_Abs64;
        }

        return type == kRX86_64_GlobDat || type == kRX86_64_64 || type == kRAArch64_GlobDat || type == kRAArch64_Abs64;
    }

    [[nodiscard]] auto isElfJumpSlotReloc(const std::uint16_t machine, const std::uint32_t type) noexcept -> bool {
        if (machine == kEmX86_64) {
            return type == kRX86_64_JumpSlot;
        }
        if (machine == kEmAArch64) {
            return type == kRAArch64_JumpSlot;
        }
        return type == kRX86_64_JumpSlot || type == kRAArch64_JumpSlot;
    }

    void parseElfRelaTables(const std::uint16_t  machine,
                            const std::uintptr_t loadBias,
                            const RawElf64Sym*   symtab,
                            const std::size_t    symEntSize,
                            const char*          strtab,
                            const std::size_t    strtabSize,
                            const std::uint8_t*  jmprelPtr,
                            const std::size_t    jmprelSize,
                            const std::uint8_t*  relaPtr,
                            const std::size_t    relaSize,
                            const std::size_t    relaEntSize,
                            PosixBindingTable&   out) {
        if (symtab == nullptr || strtab == nullptr || symEntSize < sizeof(RawElf64Sym) ||
            relaEntSize < sizeof(RawElf64Rela)) {
            return;
        }

        const auto symBytes = reinterpret_cast<const std::uint8_t*>(symtab);

        auto lookupSymName = [&](const std::uint64_t symIdx) -> std::string_view {
            RawElf64Sym sym{};
            std::memcpy(&sym, symBytes + symIdx * symEntSize, sizeof(sym));
            if (sym.name == 0 || (strtabSize != 0 && sym.name >= strtabSize)) {
                return {};
            }
            const char* raw = strtab + sym.name;
            if (strtabSize != 0) {
                const std::size_t maxLen = strtabSize - sym.name;
                const std::size_t len    = ::strnlen(raw, maxLen);
                if (len == 0 || len >= maxLen) {
                    return {};
                }
                return std::string_view(raw, len);
            }
            return std::string_view(raw);
        };

        if (jmprelPtr != nullptr && jmprelSize >= relaEntSize) {
            const std::size_t count = jmprelSize / relaEntSize;
            for (std::size_t i = 0; i < count; ++i) {
                RawElf64Rela r{};
                std::memcpy(&r, jmprelPtr + i * relaEntSize, sizeof(r));
                const auto type   = static_cast<std::uint32_t>(r.info & 0xFFFFFFFFu);
                const auto symIdx = r.info >> 32;
                if (!isElfJumpSlotReloc(machine, type) && !isElfDirectPointerReloc(machine, type)) {
                    continue;
                }
                const auto name = lookupSymName(symIdx);
                if (!isTrackedSymbol(name)) {
                    continue;
                }
                auto& entry = getOrCreateEntry(out, name);
                appendUnique(entry.primarySlots, loadBias + static_cast<std::uintptr_t>(r.offset));
            }
        }

        if (relaPtr != nullptr && relaSize >= relaEntSize) {
            const std::size_t count = relaSize / relaEntSize;
            for (std::size_t i = 0; i < count; ++i) {
                RawElf64Rela r{};
                std::memcpy(&r, relaPtr + i * relaEntSize, sizeof(r));
                const auto type   = static_cast<std::uint32_t>(r.info & 0xFFFFFFFFu);
                const auto symIdx = r.info >> 32;
                if (r.addend != 0 || !isElfDirectPointerReloc(machine, type)) {
                    continue;
                }
                const auto name = lookupSymName(symIdx);
                if (!isTrackedSymbol(name)) {
                    continue;
                }
                const auto slotAddr = loadBias + static_cast<std::uintptr_t>(r.offset);
                auto&      entry    = getOrCreateEntry(out, name);
                if (std::ranges::find(entry.primarySlots, slotAddr) != entry.primarySlots.end()) {
                    continue;
                }
                if (entry.primarySlots.empty()) {

                    appendUnique(entry.primarySlots, slotAddr);
                } else {
                    appendUnique(entry.secondarySlots, slotAddr);
                }
            }
        }
    }

    constexpr std::uint32_t kMachMagic64 = 0xFEEDFACFu;
    constexpr std::uint32_t kFatMagicBe  = 0xCAFEBABEu;
    constexpr std::uint32_t kFatCigamLe  = 0xBEBAFECAu;

    constexpr std::uint32_t kLcSymtab          = 0x02u;
    constexpr std::uint32_t kLcDysymtab        = 0x0Bu;
    constexpr std::uint32_t kLcLoadDylib       = 0x0Cu;
    constexpr std::uint32_t kLcSegment64       = 0x19u;
    constexpr std::uint32_t kLcDyldInfo        = 0x22u;
    constexpr std::uint32_t kLcLoadWeakDylib   = 0x80000018u;
    constexpr std::uint32_t kLcReexportDylib   = 0x8000001Fu;
    constexpr std::uint32_t kLcDyldInfoOnly    = 0x80000022u;
    constexpr std::uint32_t kLcLoadUpwardDylib = 0x80000023u;

    constexpr std::uint32_t kSectionTypeMask        = 0x000000FFu;
    constexpr std::uint32_t kSNonLazySymbolPointers = 0x06u;
    constexpr std::uint32_t kSLazySymbolPointers    = 0x07u;
    constexpr std::uint32_t kIndirectSymbolLocal    = 0x80000000u;
    constexpr std::uint32_t kIndirectSymbolAbs      = 0x40000000u;

    constexpr std::uint8_t kBindOpcodeMask                      = 0xF0u;
    constexpr std::uint8_t kBindImmediateMask                   = 0x0Fu;
    constexpr std::uint8_t kBindTypePointer                     = 1u;
    constexpr std::uint8_t kBindOpcodeDone                      = 0x00u;
    constexpr std::uint8_t kBindOpcodeSetDylibOrdinalImm        = 0x10u;
    constexpr std::uint8_t kBindOpcodeSetDylibOrdinalUleb       = 0x20u;
    constexpr std::uint8_t kBindOpcodeSetDylibSpecialImm        = 0x30u;
    constexpr std::uint8_t kBindOpcodeSetSymbolTrailingFlagsImm = 0x40u;
    constexpr std::uint8_t kBindOpcodeSetTypeImm                = 0x50u;
    constexpr std::uint8_t kBindOpcodeSetAddendSleb             = 0x60u;
    constexpr std::uint8_t kBindOpcodeSetSegmentAndOffsetUleb   = 0x70u;
    constexpr std::uint8_t kBindOpcodeAddAddrUleb               = 0x80u;
    constexpr std::uint8_t kBindOpcodeDoBind                    = 0x90u;
    constexpr std::uint8_t kBindOpcodeDoBindAddAddrUleb         = 0xA0u;
    constexpr std::uint8_t kBindOpcodeDoBindAddAddrImmScaled    = 0xB0u;
    constexpr std::uint8_t kBindOpcodeDoBindUlebTimesSkipping   = 0xC0u;

    struct RawMachHeader64 {
        std::uint32_t magic;
        std::uint32_t cputype;
        std::uint32_t cpusubtype;
        std::uint32_t filetype;
        std::uint32_t ncmds;
        std::uint32_t sizeofcmds;
        std::uint32_t flags;
        std::uint32_t reserved;
    };

    struct RawLoadCommand {
        std::uint32_t cmd;
        std::uint32_t cmdsize;
    };

    struct RawSegmentCommand64 {
        std::uint32_t cmd;
        std::uint32_t cmdsize;
        char          segname[16];
        std::uint64_t vmaddr;
        std::uint64_t vmsize;
        std::uint64_t fileoff;
        std::uint64_t filesize;
        std::uint32_t maxprot;
        std::uint32_t initprot;
        std::uint32_t nsects;
        std::uint32_t flags;
    };

    struct RawSection64 {
        char          sectname[16];
        char          segname[16];
        std::uint64_t addr;
        std::uint64_t size;
        std::uint32_t offset;
        std::uint32_t align;
        std::uint32_t reloff;
        std::uint32_t nreloc;
        std::uint32_t flags;
        std::uint32_t reserved1;
        std::uint32_t reserved2;
        std::uint32_t reserved3;
    };

    struct RawSymtabCommand {
        std::uint32_t cmd;
        std::uint32_t cmdsize;
        std::uint32_t symoff;
        std::uint32_t nsyms;
        std::uint32_t stroff;
        std::uint32_t strsize;
    };

    struct RawDysymtabCommand {
        std::uint32_t cmd;
        std::uint32_t cmdsize;
        std::uint32_t ilocalsym;
        std::uint32_t nlocalsym;
        std::uint32_t iextdefsym;
        std::uint32_t nextdefsym;
        std::uint32_t iundefsym;
        std::uint32_t nundefsym;
        std::uint32_t tocoff;
        std::uint32_t ntoc;
        std::uint32_t modtaboff;
        std::uint32_t nmodtab;
        std::uint32_t extrefsymoff;
        std::uint32_t nextrefsyms;
        std::uint32_t indirectsymoff;
        std::uint32_t nindirectsyms;
        std::uint32_t extreloff;
        std::uint32_t nextrel;
        std::uint32_t locreloff;
        std::uint32_t nlocrel;
    };

    struct RawDyldInfoCommand {
        std::uint32_t cmd;
        std::uint32_t cmdsize;
        std::uint32_t rebase_off;
        std::uint32_t rebase_size;
        std::uint32_t bind_off;
        std::uint32_t bind_size;
        std::uint32_t weak_bind_off;
        std::uint32_t weak_bind_size;
        std::uint32_t lazy_bind_off;
        std::uint32_t lazy_bind_size;
        std::uint32_t export_off;
        std::uint32_t export_size;
    };

    struct RawNlist64 {
        std::uint32_t strx;
        std::uint8_t  type;
        std::uint8_t  sect;
        std::uint16_t desc;
        std::uint64_t value;
    };

    struct MachOSegmentEntry {
        std::uint64_t vmaddr{0};
        std::uint64_t vmsize{0};
    };

    struct MachOPtrSection {
        std::uint64_t addr{0};
        std::uint64_t size{0};
        std::uint32_t indirectBase{0};
    };

    [[nodiscard]] auto machoDylibMatchesSymbol(const std::string_view dylibPath,
                                               const std::string_view cleanSym) noexcept -> bool {
        if (dylibPath.empty()) {
            return true;
        }
        if (isCppOperatorSymbol(cleanSym)) {
            return dylibPath.find("libc++") != std::string_view::npos;
        }
        return dylibPath.find("libSystem") != std::string_view::npos ||
               dylibPath.find("libsystem_malloc") != std::string_view::npos;
    }

    auto parseMachOBuffer(const std::uint8_t* const headerPtr,
                          const std::size_t         headerAvailSize,
                          const std::intptr_t       slide,
                          const bool                isLiveMemory) -> std::expected<PosixBindingTable, std::string> {
        if (headerPtr == nullptr || headerAvailSize < sizeof(RawMachHeader64)) {
            return std::unexpected("Mach-O header truncated");
        }

        RawMachHeader64 mh{};
        std::memcpy(&mh, headerPtr, sizeof(mh));
        if (mh.magic != kMachMagic64) {
            return std::unexpected("Not a 64-bit little-endian Mach-O image");
        }
        if (sizeof(RawMachHeader64) + mh.sizeofcmds > headerAvailSize) {
            return std::unexpected("Mach-O load commands exceed available bounds");
        }

        std::vector<MachOSegmentEntry> segments;
        std::vector<MachOPtrSection>   ptrSections;
        std::vector<std::string_view>  dylibPaths;

        bool                hasLinkedit = false;
        RawSegmentCommand64 linkeditSeg{};
        bool                hasSymtab = false;
        RawSymtabCommand    symtabCmd{};
        bool                hasDysymtab = false;
        RawDysymtabCommand  dysymtabCmd{};
        bool                hasDyldInfo = false;
        RawDyldInfoCommand  dyldInfoCmd{};

        std::size_t cursor = sizeof(RawMachHeader64);
        const auto  cmdEnd = sizeof(RawMachHeader64) + static_cast<std::size_t>(mh.sizeofcmds);

        for (std::uint32_t i = 0; i < mh.ncmds; ++i) {
            if (cursor + sizeof(RawLoadCommand) > cmdEnd) {
                break;
            }
            RawLoadCommand lc{};
            std::memcpy(&lc, headerPtr + cursor, sizeof(lc));
            if (lc.cmdsize < sizeof(RawLoadCommand) || cursor + lc.cmdsize > cmdEnd) {
                break;
            }

            if (lc.cmd == kLcSegment64 && lc.cmdsize >= sizeof(RawSegmentCommand64)) {
                RawSegmentCommand64 seg{};
                std::memcpy(&seg, headerPtr + cursor, sizeof(seg));
                segments.push_back(MachOSegmentEntry{.vmaddr = seg.vmaddr, .vmsize = seg.vmsize});

                const std::string_view segName(seg.segname, ::strnlen(seg.segname, 16));
                if (segName == "__LINKEDIT") {
                    hasLinkedit = true;
                    linkeditSeg = seg;
                }

                const std::size_t secStart = cursor + sizeof(RawSegmentCommand64);
                for (std::uint32_t k = 0; k < seg.nsects; ++k) {
                    const std::size_t secOff = secStart + static_cast<std::size_t>(k) * sizeof(RawSection64);
                    if (secOff + sizeof(RawSection64) > cursor + lc.cmdsize) {
                        break;
                    }
                    RawSection64 sec{};
                    std::memcpy(&sec, headerPtr + secOff, sizeof(sec));
                    const std::uint32_t secType = sec.flags & kSectionTypeMask;
                    if (secType == kSNonLazySymbolPointers || secType == kSLazySymbolPointers) {
                        ptrSections.push_back(MachOPtrSection{
                                .addr         = sec.addr,
                                .size         = sec.size,
                                .indirectBase = sec.reserved1,
                        });
                    }
                }
            } else if (lc.cmd == kLcSymtab && lc.cmdsize >= sizeof(RawSymtabCommand)) {
                std::memcpy(&symtabCmd, headerPtr + cursor, sizeof(symtabCmd));
                hasSymtab = true;
            } else if (lc.cmd == kLcDysymtab && lc.cmdsize >= sizeof(RawDysymtabCommand)) {
                std::memcpy(&dysymtabCmd, headerPtr + cursor, sizeof(dysymtabCmd));
                hasDysymtab = true;
            } else if ((lc.cmd == kLcDyldInfo || lc.cmd == kLcDyldInfoOnly) &&
                       lc.cmdsize >= sizeof(RawDyldInfoCommand)) {
                std::memcpy(&dyldInfoCmd, headerPtr + cursor, sizeof(dyldInfoCmd));
                hasDyldInfo = true;
            } else if (lc.cmd == kLcLoadDylib || lc.cmd == kLcLoadWeakDylib || lc.cmd == kLcReexportDylib ||
                       lc.cmd == kLcLoadUpwardDylib) {
                if (lc.cmdsize >= 24u) {
                    std::uint32_t nameOffset = 0;
                    std::memcpy(&nameOffset, headerPtr + cursor + 8u, sizeof(nameOffset));
                    if (nameOffset < lc.cmdsize) {
                        const char*       rawStr = reinterpret_cast<const char*>(headerPtr + cursor + nameOffset);
                        const std::size_t maxLen = lc.cmdsize - nameOffset;
                        const std::size_t len    = ::strnlen(rawStr, maxLen);
                        dylibPaths.emplace_back(rawStr, len);
                    } else {
                        dylibPaths.emplace_back();
                    }
                }
            }

            cursor += lc.cmdsize;
        }

        auto resolveLinkedit = [&](const std::uint64_t fileoff, const std::uint64_t size) -> const std::uint8_t* {
            if (size == 0) {
                return nullptr;
            }
            if (!isLiveMemory) {
                if (fileoff > headerAvailSize || size > headerAvailSize - fileoff) {
                    return nullptr;
                }
                return headerPtr + fileoff;
            }
            if (!hasLinkedit || fileoff < linkeditSeg.fileoff ||
                fileoff + size > linkeditSeg.fileoff + linkeditSeg.filesize) {
                return nullptr;
            }
            const auto linkeditBase =
                    static_cast<std::uintptr_t>(static_cast<std::intptr_t>(linkeditSeg.vmaddr) + slide);
            return reinterpret_cast<const std::uint8_t*>(linkeditBase + (fileoff - linkeditSeg.fileoff));
        };

        PosixBindingTable out;

        if (hasSymtab && hasDysymtab && dysymtabCmd.nindirectsyms > 0) {
            const auto  symBytes = static_cast<std::uint64_t>(symtabCmd.nsyms) * sizeof(RawNlist64);
            const auto  indBytes = static_cast<std::uint64_t>(dysymtabCmd.nindirectsyms) * sizeof(std::uint32_t);
            const auto* symPtr   = resolveLinkedit(symtabCmd.symoff, symBytes);
            const auto* strPtr   = resolveLinkedit(symtabCmd.stroff, symtabCmd.strsize);
            const auto* indPtr   = resolveLinkedit(dysymtabCmd.indirectsymoff, indBytes);

            if (symPtr != nullptr && strPtr != nullptr && indPtr != nullptr) {
                const auto* strtab   = reinterpret_cast<const char*>(strPtr);
                const auto* indirect = reinterpret_cast<const std::uint32_t*>(indPtr);

                for (const auto& sec: ptrSections) {
                    const std::size_t slotCount = static_cast<std::size_t>(sec.size) / sizeof(std::uintptr_t);
                    const auto secAddr = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(sec.addr) + slide);

                    for (std::size_t j = 0; j < slotCount; ++j) {
                        if (sec.indirectBase + j >= dysymtabCmd.nindirectsyms) {
                            break;
                        }
                        const std::uint32_t symIdx = indirect[sec.indirectBase + j];
                        if (symIdx == kIndirectSymbolAbs || symIdx == kIndirectSymbolLocal ||
                            symIdx == (kIndirectSymbolLocal | kIndirectSymbolAbs) || symIdx >= symtabCmd.nsyms) {
                            continue;
                        }
                        RawNlist64 sym{};
                        std::memcpy(&sym, symPtr + static_cast<std::size_t>(symIdx) * sizeof(RawNlist64), sizeof(sym));
                        if (sym.strx == 0 || sym.strx >= symtabCmd.strsize) {
                            continue;
                        }
                        const char*       rawName = strtab + sym.strx;
                        const std::size_t maxLen  = symtabCmd.strsize - sym.strx;
                        const std::size_t rawLen  = ::strnlen(rawName, maxLen);
                        if (rawLen == 0 || rawLen >= maxLen) {
                            continue;
                        }
                        const auto cleanName = stripLeadingUnderscore(std::string_view(rawName, rawLen));
                        if (!isTrackedSymbol(cleanName)) {
                            continue;
                        }

                        const int              ord   = static_cast<int>((sym.desc >> 8) & 0xFFu);
                        const std::string_view dylib = (ord > 0 && static_cast<std::size_t>(ord) <= dylibPaths.size())
                                                               ? dylibPaths[static_cast<std::size_t>(ord - 1)]
                                                               : std::string_view{};
                        if (ord != 0xFE && !machoDylibMatchesSymbol(dylib, cleanName)) {
                            continue;
                        }

                        auto& entry = getOrCreateEntry(out, cleanName);
                        appendUnique(entry.primarySlots, secAddr + j * sizeof(std::uintptr_t));
                    }
                }
            }
        }

        if (hasDyldInfo && dyldInfoCmd.bind_off != 0 && dyldInfoCmd.bind_size != 0) {
            const auto* bindStart = resolveLinkedit(dyldInfoCmd.bind_off, dyldInfoCmd.bind_size);
            if (bindStart != nullptr) {
                const auto* p   = bindStart;
                const auto* end = bindStart + dyldInfoCmd.bind_size;

                int              dylibOrdinal = 0;
                std::string_view curSymbol;
                std::uint8_t     bindType = kBindTypePointer;
                std::int64_t     addend   = 0;
                std::uint8_t     segIdx   = 0;
                std::uint64_t    segOff   = 0;

                auto recordBind = [&]() {
                    if (bindType != kBindTypePointer || addend != 0 || curSymbol.empty() || segIdx >= segments.size()) {
                        return;
                    }
                    const auto cleanName = stripLeadingUnderscore(curSymbol);
                    if (!isTrackedSymbol(cleanName)) {
                        return;
                    }
                    if (dylibOrdinal > 0 && static_cast<std::size_t>(dylibOrdinal) <= dylibPaths.size()) {
                        if (!machoDylibMatchesSymbol(dylibPaths[static_cast<std::size_t>(dylibOrdinal - 1)],
                                                     cleanName)) {
                            return;
                        }
                    }
                    const auto& seg = segments[segIdx];
                    if (segOff + sizeof(std::uintptr_t) > seg.vmsize) {
                        return;
                    }
                    const auto slotAddr = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(seg.vmaddr) + slide +
                                                                      static_cast<std::intptr_t>(segOff));

                    auto& entry = getOrCreateEntry(out, cleanName);
                    if (std::ranges::find(entry.primarySlots, slotAddr) == entry.primarySlots.end()) {
                        appendUnique(entry.secondarySlots, slotAddr);
                    }
                };

                while (p < end) {
                    const std::uint8_t byte   = *p++;
                    const std::uint8_t opcode = byte & kBindOpcodeMask;
                    const std::uint8_t imm    = byte & kBindImmediateMask;

                    switch (opcode) {
                    case kBindOpcodeDone:
                        break;
                    case kBindOpcodeSetDylibOrdinalImm:
                        dylibOrdinal = static_cast<int>(imm);
                        break;
                    case kBindOpcodeSetDylibOrdinalUleb: {
                        const auto v = readUleb128(p, end);
                        if (!v) {
                            return out;
                        }
                        dylibOrdinal = static_cast<int>(*v);
                        break;
                    }
                    case kBindOpcodeSetDylibSpecialImm:
                        dylibOrdinal = imm == 0 ? 0 : static_cast<int>(static_cast<std::int8_t>(0xF0u | imm));
                        break;
                    case kBindOpcodeSetSymbolTrailingFlagsImm: {
                        const auto* symStart = reinterpret_cast<const char*>(p);
                        const auto  rem      = static_cast<std::size_t>(end - p);
                        const auto  len      = ::strnlen(symStart, rem);
                        if (len >= rem) {
                            return out;
                        }
                        curSymbol = std::string_view(symStart, len);
                        p += len + 1;
                        break;
                    }
                    case kBindOpcodeSetTypeImm:
                        bindType = imm;
                        break;
                    case kBindOpcodeSetAddendSleb: {
                        const auto v = readSleb128(p, end);
                        if (!v) {
                            return out;
                        }
                        addend = *v;
                        break;
                    }
                    case kBindOpcodeSetSegmentAndOffsetUleb: {
                        segIdx       = imm;
                        const auto v = readUleb128(p, end);
                        if (!v) {
                            return out;
                        }
                        segOff = *v;
                        break;
                    }
                    case kBindOpcodeAddAddrUleb: {
                        const auto v = readUleb128(p, end);
                        if (!v) {
                            return out;
                        }
                        segOff += *v;
                        break;
                    }
                    case kBindOpcodeDoBind:
                        recordBind();
                        segOff += sizeof(std::uintptr_t);
                        break;
                    case kBindOpcodeDoBindAddAddrUleb: {
                        recordBind();
                        const auto v = readUleb128(p, end);
                        if (!v) {
                            return out;
                        }
                        segOff += sizeof(std::uintptr_t) + *v;
                        break;
                    }
                    case kBindOpcodeDoBindAddAddrImmScaled:
                        recordBind();
                        segOff += sizeof(std::uintptr_t) + static_cast<std::uint64_t>(imm) * sizeof(std::uintptr_t);
                        break;
                    case kBindOpcodeDoBindUlebTimesSkipping: {
                        const auto count = readUleb128(p, end);
                        const auto skip  = readUleb128(p, end);
                        if (!count || !skip) {
                            return out;
                        }
                        for (std::uint64_t n = 0; n < *count; ++n) {
                            recordBind();
                            segOff += sizeof(std::uintptr_t) + *skip;
                        }
                        break;
                    }
                    default:
                        return out;
                    }
                }
            }
        }

        return out;
    }

}

auto PosixBindingTable::find(const std::string_view symbol) const noexcept -> const SymbolBindingSlots* {
    for (const auto& entry: symbols) {
        if (entry.symbol == symbol) {
            return &entry;
        }
    }
    return nullptr;
}

auto PosixBindingScanner::scanElfImage(const std::span<const std::uint8_t> elfBytes)
        -> std::expected<PosixBindingTable, std::string> {
    RawElf64Ehdr ehdr{};
    if (!readPod(elfBytes, 0, ehdr)) {
        return std::unexpected("ELF image truncated");
    }
    if (ehdr.ident[0] != 0x7Fu || ehdr.ident[1] != 'E' || ehdr.ident[2] != 'L' || ehdr.ident[3] != 'F') {
        return std::unexpected("Not an ELF image");
    }
    if (ehdr.ident[4] != 2u || ehdr.ident[5] != 1u) {
        return std::unexpected("Only 64-bit little-endian ELF images are supported");
    }
    if (ehdr.phentsize < sizeof(RawElf64Phdr) || ehdr.phnum == 0) {
        return std::unexpected("ELF program headers unavailable");
    }

    std::vector<RawElf64Phdr>   loads;
    std::optional<RawElf64Phdr> dynPhdr;

    for (std::uint16_t i = 0; i < ehdr.phnum; ++i) {
        const auto   off = static_cast<std::size_t>(ehdr.phoff) + static_cast<std::size_t>(i) * ehdr.phentsize;
        RawElf64Phdr ph{};
        if (!readPod(elfBytes, off, ph)) {
            return std::unexpected("ELF program header table truncated");
        }
        if (ph.type == kPtLoad) {
            loads.push_back(ph);
        } else if (ph.type == kPtDynamic) {
            dynPhdr = ph;
        }
    }

    if (!dynPhdr) {
        return std::unexpected("ELF PT_DYNAMIC segment missing");
    }

    auto vaddrToPtr = [&](const std::uint64_t va, const std::size_t minSize) -> const std::uint8_t* {
        for (const auto& seg: loads) {
            if (va >= seg.vaddr && va < seg.vaddr + seg.filesz) {
                const auto fileOff = seg.offset + (va - seg.vaddr);
                if (fileOff <= elfBytes.size() && minSize <= elfBytes.size() - fileOff) {
                    return elfBytes.data() + fileOff;
                }
            }
        }
        return nullptr;
    };

    std::uint64_t dtSymtab   = 0;
    std::uint64_t dtStrtab   = 0;
    std::uint64_t dtStrsz    = 0;
    std::uint64_t dtSyment   = sizeof(RawElf64Sym);
    std::uint64_t dtJmprel   = 0;
    std::uint64_t dtPltrelsz = 0;
    std::uint64_t dtRela     = 0;
    std::uint64_t dtRelasz   = 0;
    std::uint64_t dtRelaent  = sizeof(RawElf64Rela);

    const std::size_t dynCount = static_cast<std::size_t>(dynPhdr->filesz) / sizeof(RawElf64Dyn);
    for (std::size_t i = 0; i < dynCount; ++i) {
        RawElf64Dyn d{};
        if (!readPod(elfBytes, static_cast<std::size_t>(dynPhdr->offset) + i * sizeof(RawElf64Dyn), d)) {
            break;
        }
        if (d.tag == kDtNull) {
            break;
        }
        switch (d.tag) {
        case kDtSymTab:
            dtSymtab = d.val;
            break;
        case kDtStrTab:
            dtStrtab = d.val;
            break;
        case kDtStrSz:
            dtStrsz = d.val;
            break;
        case kDtSymEnt:
            dtSyment = d.val;
            break;
        case kDtJmpRel:
            dtJmprel = d.val;
            break;
        case kDtPltRelSz:
            dtPltrelsz = d.val;
            break;
        case kDtRela:
            dtRela = d.val;
            break;
        case kDtRelaSz:
            dtRelasz = d.val;
            break;
        case kDtRelaEnt:
            dtRelaent = d.val;
            break;
        default:
            break;
        }
    }

    const auto* symtab = reinterpret_cast<const RawElf64Sym*>(vaddrToPtr(dtSymtab, sizeof(RawElf64Sym)));
    const auto* strtab = reinterpret_cast<const char*>(vaddrToPtr(dtStrtab, static_cast<std::size_t>(dtStrsz)));
    if (symtab == nullptr || strtab == nullptr) {
        return std::unexpected("ELF dynamic symbol/string table unresolvable");
    }

    const auto* jmprel = dtJmprel != 0 ? vaddrToPtr(dtJmprel, static_cast<std::size_t>(dtPltrelsz)) : nullptr;
    const auto* rela   = dtRela != 0 ? vaddrToPtr(dtRela, static_cast<std::size_t>(dtRelasz)) : nullptr;

    PosixBindingTable out;
    parseElfRelaTables(ehdr.machine,
                        0,
                       symtab,
                       static_cast<std::size_t>(dtSyment),
                       strtab,
                       static_cast<std::size_t>(dtStrsz),
                       jmprel,
                       static_cast<std::size_t>(dtPltrelsz),
                       rela,
                       static_cast<std::size_t>(dtRelasz),
                       static_cast<std::size_t>(dtRelaent),
                       out);
    return out;
}

auto PosixBindingScanner::listFatMachOSlices(const std::span<const std::uint8_t> fileBytes)
        -> std::vector<FatMachOSlice> {
    std::vector<FatMachOSlice> slices;
    std::uint32_t              magicRaw = 0;
    if (!readPod(fileBytes, 0, magicRaw)) {
        return slices;
    }

    if (magicRaw == kMachMagic64) {
        RawMachHeader64 mh{};
        if (readPod(fileBytes, 0, mh)) {
            slices.push_back(FatMachOSlice{
                    .cpuType    = mh.cputype,
                    .cpuSubtype = mh.cpusubtype,
                    .offset     = 0,
                    .size       = fileBytes.size(),
            });
        }
        return slices;
    }

    std::uint32_t magicBe = 0;
    std::uint32_t nfat    = 0;
    if (!readBe32(fileBytes, 0, magicBe) || (magicBe != kFatMagicBe && magicRaw != kFatCigamLe) ||
        !readBe32(fileBytes, 4, nfat)) {
        return slices;
    }

    for (std::uint32_t i = 0; i < nfat && i < 16u; ++i) {
        const std::size_t base       = 8u + static_cast<std::size_t>(i) * 20u;
        std::uint32_t     cputype    = 0;
        std::uint32_t     cpusubtype = 0;
        std::uint32_t     offset     = 0;
        std::uint32_t     size       = 0;
        if (!readBe32(fileBytes, base + 0, cputype) || !readBe32(fileBytes, base + 4, cpusubtype) ||
            !readBe32(fileBytes, base + 8, offset) || !readBe32(fileBytes, base + 12, size)) {
            break;
        }
        if (static_cast<std::size_t>(offset) + size <= fileBytes.size()) {
            slices.push_back(FatMachOSlice{
                    .cpuType    = cputype,
                    .cpuSubtype = cpusubtype,
                    .offset     = offset,
                    .size       = size,
            });
        }
    }
    return slices;
}

auto PosixBindingScanner::scanMachOSlice(const std::span<const std::uint8_t> sliceBytes)
        -> std::expected<PosixBindingTable, std::string> {
    return parseMachOBuffer(sliceBytes.data(), sliceBytes.size(),  0,  false);
}

#if defined(__linux__)
auto PosixBindingScanner::scanLiveLinux(const std::string_view modulePath)
        -> std::expected<PosixBindingTable, std::string> {
    if (modulePath.empty()) {
        return std::unexpected("modulePath is empty");
    }

    void* handle = ::dlopen(std::string(modulePath).c_str(), RTLD_NOLOAD | RTLD_NOW);
    if (handle == nullptr) {
        return std::unexpected("dlopen(RTLD_NOLOAD) failed for " + std::string(modulePath));
    }

    link_map* lm = nullptr;
    if (::dlinfo(handle, RTLD_DI_LINKMAP, &lm) != 0 || lm == nullptr || lm->l_ld == nullptr) {
        ::dlclose(handle);
        return std::unexpected("dlinfo(RTLD_DI_LINKMAP) failed");
    }

    const auto base = static_cast<std::uintptr_t>(lm->l_addr);

    auto resolveDynPtr = [base](const std::uintptr_t raw) noexcept -> std::uintptr_t {
        if (raw == 0) {
            return 0;
        }
        return (base != 0 && raw < base) ? (base + raw) : raw;
    };

    std::uintptr_t symtabAddr = 0;
    std::uintptr_t strtabAddr = 0;
    std::size_t    strtabSize = 0;
    std::size_t    symEntSize = sizeof(RawElf64Sym);
    std::uintptr_t jmprelAddr = 0;
    std::size_t    jmprelSize = 0;
    std::uintptr_t relaAddr   = 0;
    std::size_t    relaSize   = 0;
    std::size_t    relaEntSz  = sizeof(RawElf64Rela);

    for (const auto* dyn = lm->l_ld; dyn->d_tag != DT_NULL; ++dyn) {
        switch (dyn->d_tag) {
        case DT_SYMTAB:
            symtabAddr = resolveDynPtr(static_cast<std::uintptr_t>(dyn->d_un.d_ptr));
            break;
        case DT_STRTAB:
            strtabAddr = resolveDynPtr(static_cast<std::uintptr_t>(dyn->d_un.d_ptr));
            break;
        case DT_STRSZ:
            strtabSize = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        case DT_SYMENT:
            symEntSize = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        case DT_JMPREL:
            jmprelAddr = resolveDynPtr(static_cast<std::uintptr_t>(dyn->d_un.d_ptr));
            break;
        case DT_PLTRELSZ:
            jmprelSize = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        case DT_RELA:
            relaAddr = resolveDynPtr(static_cast<std::uintptr_t>(dyn->d_un.d_ptr));
            break;
        case DT_RELASZ:
            relaSize = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        case DT_RELAENT:
            relaEntSz = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        default:
            break;
        }
    }

    PosixBindingTable out;
    if (symtabAddr != 0 && strtabAddr != 0) {
    #if defined(__aarch64__)
        constexpr std::uint16_t kMachine = kEmAArch64;
    #elif defined(__x86_64__)
        constexpr std::uint16_t kMachine = kEmX86_64;
    #else
        constexpr std::uint16_t kMachine = 0;
    #endif

        parseElfRelaTables(kMachine,
                           base,
                           reinterpret_cast<const RawElf64Sym*>(symtabAddr),
                           symEntSize,
                           reinterpret_cast<const char*>(strtabAddr),
                           strtabSize,
                           reinterpret_cast<const std::uint8_t*>(jmprelAddr),
                           jmprelSize,
                           reinterpret_cast<const std::uint8_t*>(relaAddr),
                           relaSize,
                           relaEntSz,
                           out);
    }

    ::dlclose(handle);
    return out;
}
#elif defined(__APPLE__)
auto PosixBindingScanner::scanLiveDarwin(const std::uintptr_t headerBase, const std::string_view modulePath)
        -> std::expected<PosixBindingTable, std::string> {
    const std::uint32_t count = ::_dyld_image_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* mh = reinterpret_cast<const RawMachHeader64*>(::_dyld_get_image_header(i));
        if (mh == nullptr || mh->magic != kMachMagic64) {
            continue;
        }
        const bool  baseMatch = headerBase != 0 && reinterpret_cast<std::uintptr_t>(mh) == headerBase;
        const char* imgName   = ::_dyld_get_image_name(i);
        const bool  pathMatch =
                !modulePath.empty() && imgName != nullptr &&
                (std::string_view(imgName) == modulePath || std::string_view(imgName).ends_with(modulePath));
        if (!baseMatch && !pathMatch) {
            continue;
        }
        const std::intptr_t slide = ::_dyld_get_image_vmaddr_slide(i);
        const std::size_t   avail = sizeof(RawMachHeader64) + static_cast<std::size_t>(mh->sizeofcmds);
        return parseMachOBuffer(reinterpret_cast<const std::uint8_t*>(mh), avail, slide,  true);
    }
    return std::unexpected("Mach-O image not found in dyld image table");
}
#endif

}
