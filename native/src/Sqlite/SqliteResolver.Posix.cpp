#include "CloverOptimize/Sqlite/SqliteResolver.hpp"

#include <dlfcn.h>

namespace CloverOptimize::Sqlite {

auto SqliteResolver::resolve(std::span<const std::uint8_t>  , std::uintptr_t  )
        -> std::expected<SqliteTargets, std::string> {

    return SqliteTargets{};
}

auto SqliteResolver::resolveLive(const std::uintptr_t moduleBase, std::size_t  )
        -> std::expected<SqliteTargets, std::string> {
    SqliteTargets out{};
    if (moduleBase == 0) {
        return out;
    }

    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(moduleBase), &info) == 0 || info.dli_fname == nullptr) {
        return out;
    }
    void* handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
    if (handle == nullptr) {
        return out;
    }

    auto symAddr = [handle](const char* const name) noexcept -> std::uintptr_t {
        return reinterpret_cast<std::uintptr_t>(dlsym(handle, name));
    };

    out.ntSqlite.openDatabase = symAddr("nt_sqlite3_open_v2");
    out.ntSqlite.exec         = symAddr("nt_sqlite3_exec");
    out.ntSqlite.prepareV2    = symAddr("nt_sqlite3_prepare_v2");
    out.ntSqlite.busyTimeout  = symAddr("nt_sqlite3_busy_timeout");
    out.ntSqlite.close        = symAddr("nt_sqlite3_close");
    out.ntSqlite.closeV2      = symAddr("nt_sqlite3_close_v2");
    out.ntSqlite.freeFn       = symAddr("nt_sqlite3_free");

    out.stdSqlite.openDatabase = symAddr("sqlite3_open_v2");
    out.stdSqlite.exec         = symAddr("sqlite3_exec");
    out.stdSqlite.prepareV2    = symAddr("sqlite3_prepare_v2");
    out.stdSqlite.busyTimeout  = symAddr("sqlite3_busy_timeout");
    out.stdSqlite.close        = symAddr("sqlite3_close");
    out.stdSqlite.closeV2      = symAddr("sqlite3_close_v2");
    out.stdSqlite.freeFn       = symAddr("sqlite3_free");

    dlclose(handle);
    return out;
}

}
