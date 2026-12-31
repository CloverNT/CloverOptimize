include_guard(GLOBAL)

function(clover_optimize_configure_warnings target)
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:/W4>
                $<$<COMPILE_LANGUAGE:CXX>:/clang:-Wno-unused-parameter>)
    else ()
        target_compile_options(${target} PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:-Wall>
                $<$<COMPILE_LANGUAGE:CXX>:-Wextra>
                $<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-parameter>)
    endif ()
endfunction()

function(clover_optimize_add_module target)
    cmake_parse_arguments(ARG "" "" "SOURCES;PUBLIC_DEPS;PRIVATE_DEPS;COMPILE_DEFINITIONS" ${ARGN})

    add_library(${target} OBJECT ${ARG_SOURCES})

    set_target_properties(${target} PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            C_VISIBILITY_PRESET hidden
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
    )

    target_include_directories(${target}
            PUBLIC
            "${PROJECT_SOURCE_DIR}/native/include"
            PRIVATE
            "${PROJECT_SOURCE_DIR}/native/src"
            $<TARGET_PROPERTY:CloverNT::Core,INTERFACE_INCLUDE_DIRECTORIES>
    )

    if (ARG_COMPILE_DEFINITIONS)
        target_compile_definitions(${target} PRIVATE ${ARG_COMPILE_DEFINITIONS})
    endif ()

    clover_optimize_configure_warnings(${target})

    target_link_libraries(${target}
            PUBLIC
            CloverNT::CompileOptions
            ${ARG_PUBLIC_DEPS}
            PRIVATE
            ${ARG_PRIVATE_DEPS}
    )

    target_use_libcxx(${target})
endfunction()
