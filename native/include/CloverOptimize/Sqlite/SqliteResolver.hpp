#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace CloverOptimize::Sqlite {

struct SqliteEngineTargets {
    std::uintptr_t openDatabase{0};
    std::uintptr_t exec{0};
    std::uintptr_t prepareV2{0};
    std::uintptr_t busyTimeout{0};
    std::uintptr_t closeImpl{0};
    std::uintptr_t close{0};
    std::uintptr_t closeV2{0};
    std::uintptr_t freeFn{0};

    [[nodiscard]] auto hasAny() const noexcept -> bool {
        return openDatabase != 0 || exec != 0 || prepareV2 != 0 || busyTimeout != 0;
    }
};

struct SqliteTargets {
    std::uint16_t       machine{0};
    SqliteEngineTargets ntSqlite{};
    SqliteEngineTargets stdSqlite{};

    [[nodiscard]] auto hasAnyTargets() const noexcept -> bool {
        return ntSqlite.hasAny() || stdSqlite.hasAny();
    }
};

class SqliteResolver {
public:

    [[nodiscard]] static auto resolve(std::span<const std::uint8_t> mappedImage, std::uintptr_t baseAddress)
            -> std::expected<SqliteTargets, std::string>;

    [[nodiscard]] static auto resolveLive(std::uintptr_t moduleBase, std::size_t moduleSize)
            -> std::expected<SqliteTargets, std::string>;
};

}
