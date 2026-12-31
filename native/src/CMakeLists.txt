# ------------------------------------------------------------------------------
# Modular OBJECT libraries (following CloverCore's architecture)
# ------------------------------------------------------------------------------

clover_optimize_add_module(OptimizeCore
        SOURCES
        Core/Config.cpp
        Core/ModuleBase.cpp
        $<$<PLATFORM_ID:Windows>:Core/Platform.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Core/Platform.Posix.cpp>
)

clover_optimize_add_module(OptimizeAllocator
        SOURCES
        Allocator/MimallocBackend.cpp
        Allocator/PosixBindingScanner.cpp
        $<$<PLATFORM_ID:Windows>:Allocator/WrapperResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Allocator/WrapperResolver.Posix.cpp>
        Allocator/WrapperAllocatorOptimizer.cpp
        $<$<PLATFORM_ID:Windows>:Allocator/WrapperAllocatorOptimizer.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Allocator/WrapperAllocatorOptimizer.Posix.cpp>
        PUBLIC_DEPS
        OptimizeCore
        PRIVATE_DEPS
        mimalloc-static
)

clover_optimize_add_module(OptimizeVips
        SOURCES
        Vips/VipsCacheOptimizer.cpp
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizeSqlite
        SOURCES
        $<$<PLATFORM_ID:Windows>:Sqlite/SqliteResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Sqlite/SqliteResolver.Posix.cpp>
        Sqlite/SqliteOptimizer.cpp
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizeLogger
        SOURCES
        $<$<PLATFORM_ID:Windows>:Logger/LoggerResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Logger/LoggerResolver.Posix.cpp>
        Logger/LoggerOptimizer.cpp
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizeHost
        SOURCES
        $<$<PLATFORM_ID:Windows>:Host/QqntEnvResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Host/QqntEnvResolver.Posix.cpp>
        Host/QqntEnvCacheOptimizer.cpp
        $<$<PLATFORM_ID:Windows>:Host/ShiplyPollResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Host/ShiplyPollResolver.Posix.cpp>
        Host/ShiplyPollOptimizer.cpp
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizeFge
        SOURCES
        $<$<PLATFORM_ID:Windows>:Fge/FgeBitstreamResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Fge/FgeBitstreamResolver.Posix.cpp>
        Fge/FgeBitstreamOptimizer.cpp
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizeOilpan
        SOURCES
        $<$<PLATFORM_ID:Windows>:Oilpan/OilpanResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Oilpan/OilpanResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:Oilpan/OilpanPoolOptimizer.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:Oilpan/OilpanPoolOptimizer.Posix.cpp>
        PUBLIC_DEPS
        OptimizeCore
)

clover_optimize_add_module(OptimizePlugin
        SOURCES
        Plugin/CloverOptimizePlugin.cpp
        PUBLIC_DEPS
        OptimizeCore
        OptimizeAllocator
        OptimizeVips
        OptimizeSqlite
        OptimizeLogger
        OptimizeHost
        OptimizeFge
        OptimizeOilpan
)

# ------------------------------------------------------------------------------
# Final shared plugin target
# ------------------------------------------------------------------------------

set(_optimize_modules
        OptimizeCore
        OptimizeAllocator
        OptimizeVips
        OptimizeSqlite
        OptimizeLogger
        OptimizeHost
        OptimizeFge
        OptimizeOilpan
        OptimizePlugin
)

set(_optimize_objects "")
foreach (_mod IN LISTS _optimize_modules)
    list(APPEND _optimize_objects "$<TARGET_OBJECTS:${_mod}>")
endforeach ()

add_library(${PROJECT_NAME} SHARED
        Main.cpp
        ${_optimize_objects}
)

set_target_properties(${PROJECT_NAME} PROPERTIES
        PREFIX ""
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        BUILD_WITH_INSTALL_RPATH ON
)

target_include_directories(${PROJECT_NAME} PRIVATE
        "${PROJECT_SOURCE_DIR}/native/include"
        $<TARGET_PROPERTY:CloverNT::Core,INTERFACE_INCLUDE_DIRECTORIES>
)

clover_optimize_configure_warnings(${PROJECT_NAME})

if (WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
            CloverNT::CompileOptions
            CloverNT::Core
            mimalloc-static
            advapi32
    )

    # Standalone zero-CloverCore-dependency renderer DLL loaded alongside CloverRenderer
    # in every QQNT renderer process. Links ONLY system kernel32 + static CRT/libc++.
    add_library(CloverOptimizeRenderer SHARED
            Oilpan/OilpanResolver.Windows.cpp
            Oilpan/OilpanRendererEntry.Windows.cpp
    )
    set_target_properties(CloverOptimizeRenderer PROPERTIES
            PREFIX ""
            C_VISIBILITY_PRESET hidden
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
    )
    target_include_directories(CloverOptimizeRenderer PRIVATE
            "${PROJECT_SOURCE_DIR}/native/include"
    )
    clover_optimize_configure_warnings(CloverOptimizeRenderer)
    target_link_libraries(CloverOptimizeRenderer PRIVATE
            CloverNT::CompileOptions
    )
    target_use_libcxx(CloverOptimizeRenderer)
else ()
    target_link_libraries(${PROJECT_NAME} PRIVATE
            CloverNT::CompileOptions
            mimalloc-static
    )
    if (APPLE)
        set_target_properties(${PROJECT_NAME} PROPERTIES
                BUILD_RPATH "@loader_path"
                INSTALL_RPATH "@loader_path"
        )
        target_link_options(${PROJECT_NAME} PRIVATE
                "LINKER:-undefined,dynamic_lookup"
                $<$<NOT:$<CONFIG:Debug>>:LINKER:-dead_strip>
        )
    else ()
        target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--exclude-libs,ALL")
    endif ()
endif ()

target_use_libcxx(${PROJECT_NAME})

include("${PROJECT_SOURCE_DIR}/cmake/StageDist.cmake")
