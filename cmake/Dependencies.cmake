include_guard(GLOBAL)

include(FetchContent)

# ------------------------------------------------------------------------------
# CloverCore SDK & runtime headers
# ------------------------------------------------------------------------------
set(CLOVERNT_GENERATE_DTS OFF CACHE BOOL "" FORCE)
set(CLOVERNT_BUILD_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(CloverCore
        GIT_REPOSITORY https://github.com/CloverNT/CloverCore.git
        GIT_TAG main
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(CloverCore)

set(LIBCXX_GITHUB_REPO "CloverNT/libcxx-build")
set(LIBCXX_ABI_NAMESPACE "__Cr")
include("${clovercore_SOURCE_DIR}/cmake/Libc++.cmake")

# ------------------------------------------------------------------------------
# Microsoft mimalloc (static, non-overriding C library)
#
# CRITICAL: MI_OVERRIDE and MI_OVERRIDE_CXX MUST stay OFF so CloverOptimize.dll
# itself continues using the host UCRT + libc++ (__Cr) allocator when passing
# STL objects across the CloverCore ABI boundary. We explicitly route only
# wrapper.node allocations into mimalloc via mi_malloc/mi_cfree/mi_realloc.
# ------------------------------------------------------------------------------
set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
set(MI_OVERRIDE_CXX OFF CACHE BOOL "" FORCE)
set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MI_WIN_REDIRECT OFF CACHE BOOL "" FORCE)
set(MI_NO_USE_CXX ON CACHE BOOL "" FORCE)
# Disable MI_FREE_BATCH so cross-thread frees across QQNT's 150+ threads are published
# immediately instead of hoarding up to 256 KiB per idle worker thread in private batches.
set(MI_FREE_BATCH OFF CACHE BOOL "" FORCE)
set(MI_FREE_IS_CHECKED OFF CACHE BOOL "" FORCE)
set(MI_SKIP_COLLECT_ON_EXIT ON CACHE BOOL "" FORCE)
set(MI_PROFILE OFF CACHE STRING "" FORCE)
set(MI_SHOW_ERRORS OFF CACHE STRING "" FORCE)
set(MI_INSTALL_TOPLEVEL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(mimalloc
        GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
        GIT_TAG v3.7.3
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(mimalloc)

# Guard MI_PAGE_MIN_COMMIT_SIZE and MI_MAX_EXTEND_SIZE so we can tune per-page commit
# granularity for QQNT's 150+ concurrent threads without forking mimalloc:
#  - MI_RETIRE_CYCLES=4 & MI_RETIRE_MAX_PAGES=1: preserves single-page burst hysteresis
#    (zero alloc/free thrashing on hot threads) while capping idle empty-page hoarding to
#    at most 1 page per bin and expiring 8x faster than default (32 cycles / 3 pages).
#  - MI_PAGE_MIN_COMMIT_SIZE=4096 & MI_MAX_EXTEND_SIZE=4096: commit 4 KiB (1 OS page on
#    Windows/Linux; auto-clamped to _mi_os_page_size()=16 KiB on macOS ARM64) instead of
#    16 KiB on sparse 1-object pages across 150+ worker threads.
set(MIMALLOC_SRC_DIR "${mimalloc_SOURCE_DIR}")
include("${CMAKE_CURRENT_LIST_DIR}/PatchMimalloc.cmake")
if (TARGET mimalloc-static)
    target_compile_definitions(mimalloc-static PRIVATE
            MI_RETIRE_CYCLES=16
            MI_RETIRE_MAX_PAGES=1
            MI_PAGE_MIN_COMMIT_SIZE=4096
            MI_MAX_EXTEND_SIZE=4096
    )
endif ()
