cmake_minimum_required(VERSION 3.20)

project(PulseForge
    DESCRIPTION "PulseForge - a programmable audio-reactive video synthesizer"
    VERSION 1.0.0
    LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Global build settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif ()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ---------------------------------------------------------------------------
# Profiling instrumentation (see src/core/Profile.h)
# ---------------------------------------------------------------------------
# 0 = none (release builds: no probes, no strings, no code), 1 = frame phases,
# 2 = + the per-editor-panel breakdown, 3 = + the per-block ranking. A profiling
# build also honours PF_PROFILE_SECONDS / PF_PROFILE_AUTOPLAY so a session can
# run unattended. Configure a separate tree, e.g.
#   cmake -S . -B build_prof -DPF_PROFILE_LEVEL=3 [other options]
set(PF_PROFILE_LEVEL "0" CACHE STRING "Profiling depth: 0 none, 1 frame phases, 2 + panels, 3 + blocks")
if (NOT PF_PROFILE_LEVEL MATCHES "^[0-3]$")
    message(FATAL_ERROR "PF_PROFILE_LEVEL must be 0, 1, 2 or 3 (got '${PF_PROFILE_LEVEL}')")
endif ()

# Static link of raylib + CrystalGUI into a single executable avoids shipping
# DLLs next to the binary; DLL builds are still possible with -DBUILD_SHARED_LIBS=ON
if (NOT DEFINED BUILD_SHARED_LIBS)
    set(BUILD_SHARED_LIBS OFF)
endif ()

find_program(PF_FFMPEG_EXE NAMES ffmpeg ffmpeg.exe)
find_program(PF_FFPROBE_EXE NAMES ffprobe ffprobe.exe)
if (PF_FFMPEG_EXE)
    message(STATUS "PulseForge: found ffmpeg at ${PF_FFMPEG_EXE}")
else ()
    message(WARNING "PulseForge: ffmpeg not found on PATH, export will fail until it is installed")
endif ()

# ---------------------------------------------------------------------------
# Dependencies: CrystalGUI (which itself pulls in raylib)
# ---------------------------------------------------------------------------
if (NOT DEFINED CRYSTALGUI_DIR)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/crystalgui/CMakeLists.txt")
        set(CRYSTALGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/crystalgui")
    else ()
        # Falls back to the sibling checkout used on this machine.
        set(CRYSTALGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../crystalgui")
    endif ()
    set(CRYSTALGUI_DIR "${CRYSTALGUI_DIR}" CACHE PATH "Path to the CrystalGUI source tree")
endif ()

if (NOT EXISTS "${CRYSTALGUI_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "CrystalGUI sources not found at ${CRYSTALGUI_DIR}")
endif ()

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(BUILD_PACKAGE OFF CACHE BOOL "" FORCE)

add_subdirectory("${CRYSTALGUI_DIR}" crystalgui_build)

# ---------------------------------------------------------------------------
# PulseForge core library
# ---------------------------------------------------------------------------
add_library(pulseforge_core STATIC
    src/core/Port.cpp
    src/core/Node.cpp
    src/core/Graph.cpp
    src/core/Project.cpp
    src/core/Json.cpp
    src/core/MorphMask.cpp
    src/core/PureFunction.cpp
    src/core/Preferences.cpp
    src/core/Snapping.cpp
    src/core/Sorting.cpp
    src/core/TextEdit.cpp
    src/core/Registry.cpp
    src/core/Profile.cpp
    src/dsp/AudioClip.cpp
    src/dsp/Fft.cpp
    src/dsp/Analysis.cpp
    src/dsp/Dynamics.cpp
    src/render/ShaderLibrary.cpp
    src/render/Renderer.cpp
    src/render/Geometry.cpp
    src/render/FrameReadback.cpp
    src/render/Palette.cpp
    src/export/FFmpeg.cpp
    src/export/Exporter.cpp
)

target_include_directories(pulseforge_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(pulseforge_core PUBLIC CrystalGUI raylib)

# CrystalGUI hard-wires ASan/UBSan into its Debug static library. Some MinGW
# installations have the compiler front end but not libasan/libubsan, leaving
# every consumer with unresolved __asan_* symbols. Disable instrumentation for
# that external target; PulseForge's own Debug build was never instrumented.
if (CMAKE_BUILD_TYPE STREQUAL "Debug" AND
    CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(CrystalGUI PRIVATE -fno-sanitize=all)
endif ()

# Raw OpenGL access (glad ships with raylib and is compiled into libraylib).
target_include_directories(pulseforge_core PRIVATE
    "${CRYSTALGUI_DIR}/deps/raylib/src/external")

target_compile_definitions(pulseforge_core PUBLIC
    PF_FFMPEG_DEFAULT="${PF_FFMPEG_EXE}"
    PF_FFPROBE_DEFAULT="${PF_FFPROBE_EXE}"
    PF_PROFILE_LEVEL=${PF_PROFILE_LEVEL}
)

if (MSVC)
    target_compile_options(pulseforge_core PRIVATE /W3 /permissive- /MP)
    target_compile_definitions(pulseforge_core PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else ()
    target_compile_options(pulseforge_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_compile_options(pulseforge_core PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-march=native>)
endif ()

find_package(Threads REQUIRED)
target_link_libraries(pulseforge_core PUBLIC Threads::Threads)

if (WIN32)
    target_link_libraries(pulseforge_core PUBLIC winmm)
endif ()

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
option(PF_BUILD_APP "Build the PulseForge editor" ON)
if (PF_BUILD_APP)
    add_executable(PulseForge
        src/main.cpp
        src/ui/App.cpp
        src/ui/GraphCanvasWidget.cpp
        src/ui/NodeVisuals.cpp
        src/ui/TimelineWidget.cpp
        src/ui/InspectorWidget.cpp
        src/ui/PreviewWidget.cpp
        src/ui/BrowserDialog.cpp
        src/ui/Widgets.cpp
        src/ui/Theme.cpp
    )

    target_link_libraries(PulseForge PRIVATE pulseforge_core)

    # The startup banner prints when this binary was built. The header is
    # regenerated on every build, so the stamp stays honest even when only other
    # files changed; main.cpp falls back to __DATE__/__TIME__ without it.
    set(PF_STAMP_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/build_stamp.h")
    add_custom_target(build_stamp ALL
        COMMAND ${CMAKE_COMMAND} -DPF_STAMP_OUT=${PF_STAMP_HEADER}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildStamp.cmake"
        BYPRODUCTS "${PF_STAMP_HEADER}"
        COMMENT "Stamping the build time")
    add_dependencies(PulseForge build_stamp)
    target_include_directories(PulseForge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

    if (MSVC)
        set_property(TARGET PulseForge PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_options(PulseForge PRIVATE /ENTRY:mainCRTStartup)
    endif ()

    # Copy shader presets / assets next to the binary for convenience.
    add_custom_command(TARGET PulseForge POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/assets"
                "$<TARGET_FILE_DIR:PulseForge>/assets"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/templates"
                "$<TARGET_FILE_DIR:PulseForge>/templates"
        # CrystalGUI loads its shader and fonts from "resource/" relative to the
        # working directory, so keep a copy next to the executable.
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:PulseForge>/resource/shaders/glsl330"
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:PulseForge>/resource/fonts/Inter/static"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CRYSTALGUI_DIR}/resource/shaders/glsl330/box.fs"
                "$<TARGET_FILE_DIR:PulseForge>/resource/shaders/glsl330/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_18pt-Regular.ttf"
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_18pt-Italic.ttf"
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_18pt-Light.ttf"
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_18pt-LightItalic.ttf"
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_24pt-SemiBold.ttf"
                "${CRYSTALGUI_DIR}/resource/fonts/Inter/static/Inter_24pt-SemiBoldItalic.ttf"
                "$<TARGET_FILE_DIR:PulseForge>/resource/fonts/Inter/static/"
        COMMENT "Copying PulseForge assets and CrystalGUI resources"
    )
endif ()

option(PF_BUILD_TOOLS "Build PulseForge diagnostic tools" ON)
if (PF_BUILD_TOOLS)
    add_executable(pf_probe tools/probe.cpp)
    target_link_libraries(pf_probe PRIVATE pulseforge_core)
    # The probe talks raw OpenGL, which needs raylib's bundled glad headers.
    target_include_directories(pf_probe PRIVATE "${CRYSTALGUI_DIR}/deps/raylib/src/external")

    add_executable(pf_selftest tools/selftest.cpp tools/regression_samples.cpp)
    target_link_libraries(pf_selftest PRIVATE pulseforge_core)
    target_include_directories(pf_selftest PRIVATE "${CRYSTALGUI_DIR}/deps/raylib/src/external")
    target_compile_definitions(pf_selftest PRIVATE
        PF_TEST_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders"
        PF_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/regression_samples")

    add_executable(pf_stage tools/stage_dump.cpp)
    target_link_libraries(pf_stage PRIVATE pulseforge_core)
    target_include_directories(pf_stage PRIVATE "${CRYSTALGUI_DIR}/deps/raylib/src/external")

    add_executable(pf_export_probe tools/export_probe.cpp)
    target_link_libraries(pf_export_probe PRIVATE pulseforge_core)
    target_include_directories(pf_export_probe PRIVATE
        "${CRYSTALGUI_DIR}/deps/raylib/src/external")

    add_executable(pf_migrate tools/migrate.cpp)
    target_link_libraries(pf_migrate PRIVATE pulseforge_core)

    add_executable(pf_fake_ffmpeg tools/fake_ffmpeg.cpp)
    add_dependencies(pf_selftest pf_fake_ffmpeg)
    target_compile_definitions(pf_selftest PRIVATE
        PF_FAKE_FFMPEG_EXE="$<TARGET_FILE:pf_fake_ffmpeg>")
endif ()
