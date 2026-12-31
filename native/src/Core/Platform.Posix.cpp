#include "CloverOptimize/Core/Platform.hpp"

#include <dlfcn.h>
#include <mutex>
#include <string>
#if defined(__GLIBC__)
    #include <malloc.h>
#endif

namespace CloverOptimize::Core::Platform {
namespace {

    [[nodiscard]] auto fileNameOf(const std::string_view path) noexcept -> std::string_view {
        const auto pos = path.find_last_of('/');
        return pos == std::string_view::npos ? path : path.substr(pos + 1);
    }

}

auto pinSelfModule() noexcept -> bool {
    static std::once_flag once;
    static bool           pinned = false;
    std::call_once(once, []() noexcept {
        Dl_info info{};
        if (dladdr(reinterpret_cast<const void*>(&pinSelfModule), &info) != 0 && info.dli_fname != nullptr) {
            pinned = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
        }
    });
    return pinned;
}

auto isWrapperModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return base == "wrapper.node" || base == "wrapper-arm64.node";
}

auto isVipsModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    if (!base.starts_with("libvips") || base.starts_with("libvips-cpp")) {
        return false;
    }
    return base.contains(".so") || base.ends_with(".dylib");
}

auto isGlibModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    if (!base.starts_with("libglib-2.0")) {
        return false;
    }
    return base.contains(".so") || base.ends_with(".dylib");
}

auto isQqntHostModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return base == "libQQNT.so" || base == "QQNT.framework" || base == "QQNT";
}

auto isShiplyPcqqModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return base == "shiply-pcqq.node";
}

auto isShiplyDllModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return base == "libshiply.so" || base == "libshiply.dylib" || base == "shiply.dll";
}

auto findExportSymbol(const std::uintptr_t   moduleBase,
                      const std::string_view modulePathOrName,
                      const char* const      symbolName) noexcept -> void* {
    if (symbolName == nullptr) {
        return nullptr;
    }
    void* handle = nullptr;
    if (!modulePathOrName.empty()) {
        const std::string pathStr{modulePathOrName};
        handle = dlopen(pathStr.c_str(), RTLD_LAZY | RTLD_NOLOAD);
    }
    if (handle == nullptr && moduleBase != 0) {
        Dl_info info{};
        if (dladdr(reinterpret_cast<const void*>(moduleBase), &info) != 0 && info.dli_fname != nullptr) {
            handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
        }
    }
    if (handle != nullptr) {
        void* sym = dlsym(handle, symbolName);
        dlclose(handle);
        if (sym != nullptr) {
            return sym;
        }
    }
    return dlsym(RTLD_DEFAULT, symbolName);
}

auto targetTriple() noexcept -> std::string_view {
#if defined(CloverNT_SYSTEM_MACOS)
    #if defined(CloverNT_ARCH_ARM64)
    return "macos-arm64";
    #else
    return "macos-x64";
    #endif
#else
    #if defined(CloverNT_ARCH_ARM64)
    return "linux-arm64";
    #else
    return "linux-x64";
    #endif
#endif
}

auto hasVisibleWindowForPid(const std::uint32_t  ) noexcept -> bool {
    return true;
}

auto compactProcessHeaps() noexcept -> std::uint32_t {
#if defined(__GLIBC__)
    return malloc_trim(0) != 0 ? 1u : 0u;
#else
    return 0u;
#endif
}

}
