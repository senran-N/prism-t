cmake_minimum_required(VERSION 3.24)
project(prismt_desktop LANGUAGES C CXX)

set(INLAY_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../Inlay" CACHE PATH "Path to sibling Inlay repository")
if(NOT EXISTS "${INLAY_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Inlay not found at INLAY_SOURCE_DIR='${INLAY_SOURCE_DIR}'")
endif()

set(INLAY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INLAY_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(INLAY_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(INLAY_INSTALL OFF CACHE BOOL "" FORCE)
set(ETCH_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ETCH_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ETCH_INSTALL OFF CACHE BOOL "" FORCE)

add_subdirectory("${INLAY_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/inlay_build")

function(prismt_configure_cpp target)
    target_compile_features(${target} PUBLIC cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /EHsc /W4 /utf-8 /permissive-)
        target_compile_definitions(${target} PRIVATE
            NOMINMAX
            WIN32_LEAN_AND_MEAN
            _CRT_SECURE_NO_WARNINGS
        )
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

function(prismt_copy_runtime_dlls target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E $<IF:$<BOOL:$<TARGET_RUNTIME_DLLS:${target}>>,copy_if_different,true>
                $<TARGET_RUNTIME_DLLS:${target}>
                $<$<BOOL:$<TARGET_RUNTIME_DLLS:${target}>>:$<TARGET_FILE_DIR:${target}>>
            COMMAND_EXPAND_LISTS
            VERBATIM
        )
    endif()
endfunction()

add_library(prismt_core STATIC
    src/json.cpp
    src/domain.cpp
    src/http_client.cpp
    src/daemon_bridge.cpp
    src/theme.cpp
    src/vfx.cpp
    src/manga_canvas.cpp
    src/draft_preview.cpp
    src/ink_picker.cpp
    src/inlay_panels.cpp
    src/studio_app.cpp
    src/reader.cpp
    src/reading_progress.cpp
    src/reading_hub.cpp
    src/bookshelf.cpp
    src/studio_panels.cpp
    src/stage_toolbar.cpp
    src/studio_modals.cpp
)
prismt_configure_cpp(prismt_core)
target_include_directories(prismt_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(prismt_core PUBLIC
    PRISMT_APP_VERSION="0.2.0"
    PRISMT_REPO_URL="https://github.com/senran-N/prism-t"
    PRISMT_RELEASES_URL="https://github.com/senran-N/prism-t/releases"
    PRISMT_ISSUES_URL="https://github.com/senran-N/prism-t/issues"
)
target_link_libraries(prismt_core PUBLIC Inlay::inlay)
if(WIN32)
    target_link_libraries(prismt_core PRIVATE winhttp shell32 ws2_32)
endif()

if(WIN32)
    add_executable(prismt-desktop WIN32
        src/main.cpp
        resources/prismt.rc
    )
    set_target_properties(prismt-desktop PROPERTIES OUTPUT_NAME "Prism-T")
else()
    add_executable(prismt-desktop
        src/main.cpp
    )
endif()
prismt_configure_cpp(prismt-desktop)
target_link_libraries(prismt-desktop PRIVATE prismt_core)
prismt_copy_runtime_dlls(prismt-desktop)

if(NOT COMMAND etch_compile_hlsl_surface)
    message(FATAL_ERROR "Etch must export etch_compile_hlsl_surface")
endif()
etch_compile_hlsl_surface(
    TARGET prismt_core
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sakuga_stage.hlsl"
    NAME sakuga_stage
)
etch_compile_hlsl_surface(
    TARGET prismt_core
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sakuga_fx.hlsl"
    NAME sakuga_fx
)

include(CTest)
if(BUILD_TESTING)
    add_executable(prismt_desktop_tests
        tests/desktop_tests.cpp
    )
    prismt_configure_cpp(prismt_desktop_tests)
    target_compile_definitions(prismt_desktop_tests PRIVATE PRISMT_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(prismt_desktop_tests PRIVATE prismt_core)
    if(WIN32)
        target_link_libraries(prismt_desktop_tests PRIVATE ws2_32)
    endif()
    prismt_copy_runtime_dlls(prismt_desktop_tests)
    add_test(NAME desktop_core_tests COMMAND prismt_desktop_tests)
    set_tests_properties(desktop_core_tests PROPERTIES TIMEOUT 60)
endif()
