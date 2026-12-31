#pragma once

#include <cstdint>
#include <string_view>

namespace CloverOptimize::Core::Platform {

[[nodiscard]] auto pinSelfModule() noexcept -> bool;

[[nodiscard]] auto isWrapperModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto isVipsModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto isGlibModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto isQqntHostModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto isShiplyPcqqModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto isShiplyDllModuleName(std::string_view moduleName) noexcept -> bool;

[[nodiscard]] auto findExportSymbol(std::uintptr_t moduleBase,
                                    std::string_view modulePathOrName,
                                    const char*      symbolName) noexcept -> void*;

[[nodiscard]] auto targetTriple() noexcept -> std::string_view;

[[nodiscard]] auto hasVisibleWindowForPid(std::uint32_t pid) noexcept -> bool;

auto compactProcessHeaps() noexcept -> std::uint32_t;

}
