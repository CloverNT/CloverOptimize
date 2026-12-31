include_guard(GLOBAL)

if (WIN32)
    set(PLUGIN_PLATFORM "windows")
elseif (APPLE)
    set(PLUGIN_PLATFORM "macos")
else ()
    set(PLUGIN_PLATFORM "linux")
endif ()

set(PLUGIN_ENTRY "${PROJECT_NAME}${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(PLUGIN_DIST "${CMAKE_BINARY_DIR}/dist/${PROJECT_NAME}")
set(PLUGIN_JS_DIST "${CMAKE_SOURCE_DIR}/dist/${PROJECT_NAME}")

if (WIN32 AND TARGET CloverOptimizeRenderer)
    set(PLUGIN_RENDERER_ENTRY "CloverOptimizeRenderer${CMAKE_SHARED_LIBRARY_SUFFIX}")
    add_dependencies(${PROJECT_NAME} CloverOptimizeRenderer)
endif ()

if (APPLE)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:${PROJECT_NAME}>"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUGIN_DIST}"
            COMMAND ${CMAKE_COMMAND} -E rm -f "${PLUGIN_DIST}/${PLUGIN_ENTRY}"
            COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${PROJECT_NAME}>" "${PLUGIN_DIST}/${PLUGIN_ENTRY}"
            COMMAND /usr/bin/codesign --force --sign - --timestamp=none "${PLUGIN_DIST}/${PLUGIN_ENTRY}"
            VERBATIM)
elseif (WIN32 AND TARGET CloverOptimizeRenderer)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUGIN_DIST}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${PLUGIN_DIST}/"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:CloverOptimizeRenderer>" "${PLUGIN_DIST}/"
            VERBATIM)
else ()
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUGIN_DIST}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${PLUGIN_DIST}/"
            VERBATIM)
endif ()

if (EXISTS "${PLUGIN_JS_DIST}/main.js" AND EXISTS "${PLUGIN_JS_DIST}/renderer.js")
    add_custom_target(${PROJECT_NAME}StageJs ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUGIN_DIST}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PLUGIN_JS_DIST}/main.js" "${PLUGIN_DIST}/main.js"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PLUGIN_JS_DIST}/renderer.js" "${PLUGIN_DIST}/renderer.js"
            VERBATIM)
    add_dependencies(${PROJECT_NAME}StageJs ${PROJECT_NAME})
endif ()

configure_file("${CLOVER_MANIFEST_IN}" "${PLUGIN_DIST}/clover.json" @ONLY)

if (WIN32 AND TARGET CloverOptimizeRenderer)
    file(READ "${PLUGIN_DIST}/clover.json" _staged_manifest)
    string(JSON _staged_manifest SET "${_staged_manifest}" "plugins" 0 "rendererEntry" "\"${PLUGIN_RENDERER_ENTRY}\"")
    file(WRITE "${PLUGIN_DIST}/clover.json" "${_staged_manifest}\n")
endif ()
