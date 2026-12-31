find_package(Threads REQUIRED)

set(_selftest_sources
        ResolverSelfTest.cpp
        "${PROJECT_SOURCE_DIR}/native/src/Core/Config.cpp"
        "${PROJECT_SOURCE_DIR}/native/src/Allocator/MimallocBackend.cpp"
        "${PROJECT_SOURCE_DIR}/native/src/Allocator/PosixBindingScanner.cpp"
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Allocator/WrapperResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Allocator/WrapperResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Sqlite/SqliteResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Sqlite/SqliteResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Logger/LoggerResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Logger/LoggerResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Host/QqntEnvResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Host/QqntEnvResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Host/ShiplyPollResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Host/ShiplyPollResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Fge/FgeBitstreamResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Fge/FgeBitstreamResolver.Posix.cpp>
        $<$<PLATFORM_ID:Windows>:${PROJECT_SOURCE_DIR}/native/src/Oilpan/OilpanResolver.Windows.cpp>
        $<$<NOT:$<PLATFORM_ID:Windows>>:${PROJECT_SOURCE_DIR}/native/src/Oilpan/OilpanResolver.Posix.cpp>
)

add_executable(CloverOptimizeSelfTest ${_selftest_sources})

target_include_directories(CloverOptimizeSelfTest PRIVATE
        "${PROJECT_SOURCE_DIR}/native/include"
)

clover_optimize_configure_warnings(CloverOptimizeSelfTest)

target_link_libraries(CloverOptimizeSelfTest PRIVATE
        CloverNT::CompileOptions
        mimalloc-static
        Threads::Threads
)

target_use_libcxx(CloverOptimizeSelfTest)

add_test(NAME CloverOptimizeSelfTest COMMAND CloverOptimizeSelfTest)
