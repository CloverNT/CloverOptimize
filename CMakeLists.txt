cmake_minimum_required(VERSION 4.0)

set(CLOVER_RUNTIME_MODE "desktop" CACHE STRING "Target CloverCore runtime mode (desktop or headless)")
set_property(CACHE CLOVER_RUNTIME_MODE PROPERTY STRINGS desktop headless)
if (NOT CLOVER_RUNTIME_MODE STREQUAL "desktop" AND NOT CLOVER_RUNTIME_MODE STREQUAL "headless")
    message(FATAL_ERROR "Invalid CLOVER_RUNTIME_MODE='${CLOVER_RUNTIME_MODE}' (expected 'desktop' or 'headless')")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "headless" AND WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif ()

if (NOT DEFINED CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif ()

set(CLOVER_MANIFEST_IN "${CMAKE_CURRENT_SOURCE_DIR}/clover.json.in")
file(READ "${CLOVER_MANIFEST_IN}" CLOVER_MANIFEST)
string(REPLACE "@PLUGIN_RENDERER_ENTRY_JSON@" "" CLOVER_MANIFEST "${CLOVER_MANIFEST}")
string(JSON PLUGIN_NAME GET "${CLOVER_MANIFEST}" name)
string(JSON PLUGIN_VERSION GET "${CLOVER_MANIFEST}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CLOVER_MANIFEST_IN}")

project(${PLUGIN_NAME} VERSION ${PLUGIN_VERSION} LANGUAGES C CXX)

if (NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang)$")
    message(FATAL_ERROR "This plugin must be compiled with Clang (clang-cl on Windows, AppleClang on macOS). Current compiler: ${CMAKE_CXX_COMPILER_ID}")
endif ()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CLOVER_OPTIMIZE_BUILD_TESTS "Build standalone CloverOptimize self-test executable" OFF)

include(cmake/Dependencies.cmake)
include(cmake/AddOptimizeModule.cmake)

add_subdirectory(native/src)

if (CLOVER_OPTIMIZE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(native/tests)
endif ()
