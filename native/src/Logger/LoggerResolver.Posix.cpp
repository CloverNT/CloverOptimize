#include "CloverOptimize/Logger/LoggerResolver.hpp"

#include <dlfcn.h>

namespace CloverOptimize::Logger {

auto LoggerResolver::resolve(std::span<const std::uint8_t>  , std::uintptr_t  )
        -> std::expected<LoggerTargets, std::string> {
    return LoggerTargets{};
}

auto LoggerResolver::resolveLive(const std::uintptr_t moduleBase, std::size_t  )
        -> std::expected<LoggerTargets, std::string> {
    LoggerTargets out{};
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
    if (void* sym = dlsym(handle, "xlogger_Level"); sym != nullptr) {
        out.xloggerLevel = reinterpret_cast<std::uintptr_t>(sym);
    }
    dlclose(handle);
    return out;
}

}
