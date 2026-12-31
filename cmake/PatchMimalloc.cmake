# Guard MI_PAGE_MIN_COMMIT_SIZE and MI_MAX_EXTEND_SIZE with #ifndef in mimalloc v3.7.3
# so CloverOptimize can override them cleanly via target_compile_definitions without
# maintaining a forked submodule. Idempotent across re-configures.
if (NOT DEFINED MIMALLOC_SRC_DIR OR NOT EXISTS "${MIMALLOC_SRC_DIR}")
    message(FATAL_ERROR "PatchMimalloc.cmake: MIMALLOC_SRC_DIR is not set or missing")
endif ()

set(_cfg_file "${MIMALLOC_SRC_DIR}/include/mimalloc/config.h")
if (EXISTS "${_cfg_file}")
    file(READ "${_cfg_file}" _cfg)
    string(FIND "${_cfg}" "#ifndef MI_PAGE_MIN_COMMIT_SIZE" _has_guard)
    if (_has_guard EQUAL -1)
        string(REPLACE
            "#define MI_PAGE_MIN_COMMIT_SIZE       (16*MI_KiB) /* MI_ARENA_SLICE_SIZE */"
            "#ifndef MI_PAGE_MIN_COMMIT_SIZE\n#define MI_PAGE_MIN_COMMIT_SIZE       (16*MI_KiB) /* MI_ARENA_SLICE_SIZE */\n#endif"
            _cfg_patched "${_cfg}")
        if (NOT _cfg_patched STREQUAL _cfg)
            file(WRITE "${_cfg_file}" "${_cfg_patched}")
            message(STATUS "[CloverOptimize] Guarded MI_PAGE_MIN_COMMIT_SIZE in mimalloc config.h")
        endif ()
    endif ()
endif ()

set(_page_file "${MIMALLOC_SRC_DIR}/src/alloc/page.c")
if (EXISTS "${_page_file}")
    file(READ "${_page_file}" _page)
    string(FIND "${_page}" "#ifndef MI_MAX_EXTEND_SIZE" _has_ext_guard)
    if (_has_ext_guard EQUAL -1)
        string(REPLACE
            "#define MI_MAX_EXTEND_SIZE    (8*1024)      // heuristic, one or two OS pages seems to work well."
            "#ifndef MI_MAX_EXTEND_SIZE\n#define MI_MAX_EXTEND_SIZE    (8*1024)      // heuristic, one or two OS pages seems to work well.\n#endif"
            _page_patched "${_page}")
        if (NOT _page_patched STREQUAL _page)
            file(WRITE "${_page_file}" "${_page_patched}")
            message(STATUS "[CloverOptimize] Guarded MI_MAX_EXTEND_SIZE in mimalloc page.c")
        endif ()
    endif ()
endif ()
