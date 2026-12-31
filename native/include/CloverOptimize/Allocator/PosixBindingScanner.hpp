#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverOptimize::Allocator {

struct SymbolBindingSlots {

    std::string symbol;

    std::vector<std::uintptr_t> primarySlots;

    std::vector<std::uintptr_t> secondarySlots;
};

struct PosixBindingTable {
    std::vector<SymbolBindingSlots> symbols;

    [[nodiscard]] auto find(std::string_view symbol) const noexcept -> const SymbolBindingSlots*;
};

struct FatMachOSlice {
    std::uint32_t cpuType{0};
    std::uint32_t cpuSubtype{0};
    std::size_t   offset{0};
    std::size_t   size{0};
};

class PosixBindingScanner {
public:

    [[nodiscard]] static auto scanElfImage(std::span<const std::uint8_t> elfBytes)
            -> std::expected<PosixBindingTable, std::string>;

    [[nodiscard]] static auto scanMachOSlice(std::span<const std::uint8_t> sliceBytes)
            -> std::expected<PosixBindingTable, std::string>;

    [[nodiscard]] static auto listFatMachOSlices(std::span<const std::uint8_t> fileBytes)
            -> std::vector<FatMachOSlice>;

#if defined(__linux__)

    [[nodiscard]] static auto scanLiveLinux(std::string_view modulePath)
            -> std::expected<PosixBindingTable, std::string>;
#elif defined(__APPLE__)

    [[nodiscard]] static auto scanLiveDarwin(std::uintptr_t headerBase, std::string_view modulePath = {})
            -> std::expected<PosixBindingTable, std::string>;
#endif
};

}
