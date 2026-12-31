#include "CloverOptimize/Core/Platform.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <vector>

#include <Windows.h>

namespace CloverOptimize::Core::Platform {
namespace {

    [[nodiscard]] auto toLowerAscii(const char ch) noexcept -> char {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }

    [[nodiscard]] auto equalsIgnoreCase(const std::string_view a, const std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) {
            return false;
        }
        return std::ranges::equal(a, b, [](const char lhs, const char rhs) noexcept {
            return toLowerAscii(lhs) == toLowerAscii(rhs);
        });
    }

    [[nodiscard]] auto startsWithIgnoreCase(const std::string_view s, const std::string_view prefix) noexcept -> bool {
        if (s.size() < prefix.size()) {
            return false;
        }
        return equalsIgnoreCase(s.substr(0, prefix.size()), prefix);
    }

    [[nodiscard]] auto endsWithIgnoreCase(const std::string_view s, const std::string_view suffix) noexcept -> bool {
        if (s.size() < suffix.size()) {
            return false;
        }
        return equalsIgnoreCase(s.substr(s.size() - suffix.size()), suffix);
    }

    [[nodiscard]] auto fileNameOf(const std::string_view path) noexcept -> std::string_view {
        const auto pos = path.find_last_of("\\/");
        return pos == std::string_view::npos ? path : path.substr(pos + 1);
    }

}

auto pinSelfModule() noexcept -> bool {
    static std::once_flag once;
    static bool           pinned = false;
    std::call_once(once, []() noexcept {
        HMODULE mod = nullptr;
        pinned      = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                         reinterpret_cast<LPCWSTR>(&pinSelfModule),
                                         &mod) != 0;
    });
    return pinned;
}

auto isWrapperModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return equalsIgnoreCase(base, "wrapper.node") || equalsIgnoreCase(base, "wrapper-arm64.node");
}

auto isVipsModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);

    if (!startsWithIgnoreCase(base, "libvips") || !endsWithIgnoreCase(base, ".dll")) {
        return false;
    }
    return !startsWithIgnoreCase(base, "libvips-cpp");
}

auto isGlibModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return startsWithIgnoreCase(base, "libglib-2.0") && endsWithIgnoreCase(base, ".dll");
}

auto isQqntHostModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return equalsIgnoreCase(base, "QQNT.dll");
}

auto isShiplyPcqqModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return equalsIgnoreCase(base, "shiply-pcqq.node");
}

auto isShiplyDllModuleName(const std::string_view moduleName) noexcept -> bool {
    const auto base = fileNameOf(moduleName);
    return equalsIgnoreCase(base, "shiply.dll");
}

auto findExportSymbol(const std::uintptr_t moduleBase,
                      const std::string_view  ,
                      const char* const symbolName) noexcept -> void* {
    if (moduleBase == 0 || symbolName == nullptr) {
        return nullptr;
    }
    auto* const hMod = reinterpret_cast<HMODULE>(moduleBase);
    return reinterpret_cast<void*>(GetProcAddress(hMod, symbolName));
}

auto targetTriple() noexcept -> std::string_view {
#if defined(CloverNT_ARCH_ARM64) || defined(_M_ARM64)
    return "windows-arm64";
#else
    return "windows-x64";
#endif
}

auto hasVisibleWindowForPid(const std::uint32_t pid) noexcept -> bool {
    if (pid == 0) {
        return true;
    }
    struct ProbeState {
        DWORD targetPid{0};
        bool  foundVisible{false};
    };
    ProbeState st{static_cast<DWORD>(pid), false};
    EnumWindows(
            [](HWND hwnd, LPARAM lParam) noexcept -> BOOL {
                auto* const state = reinterpret_cast<ProbeState*>(lParam);
                DWORD       wpid  = 0;
                GetWindowThreadProcessId(hwnd, &wpid);
                if (wpid != state->targetPid) {
                    return TRUE;
                }
                if (!IsWindowVisible(hwnd)) {
                    return TRUE;
                }
                if (IsIconic(hwnd)) {
                    state->foundVisible = true;
                    return FALSE;
                }
                RECT rc{};
                if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) > 1 && (rc.bottom - rc.top) > 1) {
                    state->foundVisible = true;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&st));
    return st.foundVisible;
}

auto compactProcessHeaps() noexcept -> std::uint32_t {
    const DWORD count = GetProcessHeaps(0, nullptr);
    if (count == 0 || count > 256u) {
        if (HANDLE defHeap = GetProcessHeap(); defHeap != nullptr) {
            return HeapCompact(defHeap, 0) != 0 ? 1u : 0u;
        }
        return 0u;
    }
    HANDLE             stackHeaps[64]{};
    std::vector<HANDLE> dynHeaps;
    HANDLE*            buf = stackHeaps;
    if (count > 64u) {
        try {
            dynHeaps.resize(count);
            buf = dynHeaps.data();
        } catch (...) {
            if (HANDLE defHeap = GetProcessHeap(); defHeap != nullptr) {
                return HeapCompact(defHeap, 0) != 0 ? 1u : 0u;
            }
            return 0u;
        }
    }
    const DWORD   got       = GetProcessHeaps(count, buf);
    std::uint32_t compacted = 0;
    for (DWORD i = 0; i < got && i < count; ++i) {
        if (buf[i] != nullptr && HeapCompact(buf[i], 0) != 0) {
            ++compacted;
        }
    }
    return compacted;
}

}
