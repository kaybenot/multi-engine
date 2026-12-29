cmake_minimum_required(VERSION 3.20)
# Downloaded archives get the time of extraction, so a changed URL rebuilds what came from it (and no CMP0135 warning).
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
# With a compiler cache (sccache, ccache) as the launcher, e.g. in CI: MSVC's debug info goes into the objects (/Z7),
# because a shared PDB (/Zi) can't be cached. Without one nothing changes.
if(DEFINED ENV{CMAKE_CXX_COMPILER_LAUNCHER} OR CMAKE_CXX_COMPILER_LAUNCHER)
    if(POLICY CMP0141)
        cmake_policy(SET CMP0141 NEW)
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
    endif()
endif()
# macOS: Apple Silicon, macOS 14+ (std::format and std::to_chars for floats need 13.3+ in Apple's libc++).
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Oldest macOS the engine runs on")
endif()
project(MultiEngine VERSION 0.11.0 LANGUAGES C CXX)

# The engine version lives in two places (C++ needs it as a constant); releases change both (scripts/release).
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/core/include/me/core/EngineVersion.h _me_version_line REGEX "kEngineVersion = \"")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" _me_header_version "${_me_version_line}")
if(NOT "${_me_header_version}" STREQUAL "${PROJECT_VERSION}")
    message(FATAL_ERROR "EngineVersion.h says ${_me_header_version}, CMakeLists.txt says ${PROJECT_VERSION}: keep them equal")
endif()

# The same floating point results on every platform (the server and a predicting client may run on different ones):
# no fused multiply-add from separate * and +. Clang contracts by default, on ARM64 (macOS) that changes results.
if(NOT MSVC)
    add_compile_options(-ffp-contract=off)
endif()
# Linux on ARM64 (the dedicated server): plain char is unsigned there, signed on every other platform of the engine.
if(UNIX AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    add_compile_options(-fsigned-char)
endif()

# Debug builds whose tests run several times faster: light optimization of what the long tests spend their time in (the list
# is at the end of this file), with the assertions, the checked iterators and the debug runtime of a Debug build. Not
# everything: that makes compiling the whole engine half as long again. CI's test jobs set the environment variable
# (docs/design/build-speed.md); off by default, because a debugger shows less in optimized code.
if(DEFINED ENV{ME_FAST_DEBUG})
    set(_me_fast_debug_default "$ENV{ME_FAST_DEBUG}")
else()
    set(_me_fast_debug_default OFF)
endif()
option(ME_FAST_DEBUG "Optimize the simulation in Debug builds lightly (faster tests, harder to debug)" ${_me_fast_debug_default})
if(ME_FAST_DEBUG AND MSVC)
    # /RTC1 doesn't go with optimization, and /Od is the default without it
    string(REGEX REPLACE "/Od|/Ob0|/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    string(REGEX REPLACE "/Od|/Ob0|/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
endif()

# Sanitizers (docs/design/sanitizers.md): the whole build, third-party sources included, checks itself while the tests
# run. "address" = memory errors, leaks and undefined behaviour; "thread" = data races. ./build.sh sanitize ... uses it.
set(ME_SANITIZE "" CACHE STRING "Sanitizers for the whole build: address (with undefined behaviour), thread or empty")
set_property(CACHE ME_SANITIZE PROPERTY STRINGS "" address thread)
if(ME_SANITIZE)
    include(cmake/Sanitizers.cmake)
endif()

# The platform of this build: windows, linux, macos or web (Emscripten: the game client in a browser,
# docs/design/web-builds.md). package.json "platforms" names where a package runs.
if(EMSCRIPTEN)
    set(ME_PLATFORM web)
elseif(WIN32)
    set(ME_PLATFORM windows)
elseif(APPLE)
    set(ME_PLATFORM macos)
else()
    set(ME_PLATFORM linux)
endif()
set(ME_PLATFORM_WEB OFF)
if(ME_PLATFORM STREQUAL "web")
    set(ME_PLATFORM_WEB ON)
endif()
# Shared libraries everywhere but the web: a browser loads one WebAssembly module, so there the core and the packages
# are static libraries linked into each executable (me_link_packages in cmake/Packages.cmake).
set(ME_STATIC_PACKAGES ${ME_PLATFORM_WEB})
if(ME_STATIC_PACKAGES)
    set(ME_LIBRARY_TYPE STATIC)
else()
    set(ME_LIBRARY_TYPE SHARED)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# The core and the packages are shared libraries; static third-party code ends up inside them.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(ME_BUILD_TESTS "Build engine tests" ON)
option(ME_BUILD_GRAPHICS "Build the Vulkan renderer, the editor and the game client (downloads SDL3, Vulkan headers, volk, VMA, Dear ImGui, assimp, Slang)" ON)
option(ME_WITH_DOTNET "Build the C# scripting package (needs the .NET 11+ runtime at run time, nothing at build time)" ON)
option(ME_WITH_WEBGPU "Build package me.graphics.webgpu: the WebGPU backend through Dawn (downloads the prebuilt Dawn release, Windows)" ON)
# Precompiled headers (cmake/Precompiled.h: the standard library and nlohmann/json) for the engine's own targets. On by
# default for local MSVC builds, where parsing those headers is a large part of compiling a file. Off by default with
# GCC and Clang, where they did not pay off (docs/design/build-speed.md: the same build time with and without them),
# and with a compiler cache as the launcher (CI): sccache can't cache MSVC's precompiled headers, and a build without
# them checks that every file names the includes it needs.
if(MSVC AND NOT (DEFINED ENV{CMAKE_CXX_COMPILER_LAUNCHER} OR CMAKE_CXX_COMPILER_LAUNCHER))
    set(_me_pch_default ON)
else()
    set(_me_pch_default OFF)
endif()
option(ME_PRECOMPILED_HEADERS "Precompile the standard library and nlohmann/json headers (cmake/Precompiled.h) for the engine's targets" ${_me_pch_default})

# Everything runnable (executables and every shared library) lands in build/<Config>/bin,
# import libraries in build/<Config>/lib.
set(ME_BIN_DIR ${CMAKE_BINARY_DIR}/bin)
set(ME_LIB_DIR ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${ME_BIN_DIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${ME_BIN_DIR})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${ME_LIB_DIR})
# Libraries are found next to the executable that loads them ($ORIGIN on Linux, @loader_path on macOS).
if(APPLE)
    set(ME_RPATH "@loader_path")
else()
    set(ME_RPATH "$ORIGIN")
endif()
set(CMAKE_BUILD_RPATH "${ME_RPATH}")
set(CMAKE_INSTALL_RPATH "${ME_RPATH}")

# Compiled engine shaders (SPIR-V) and the shader library shader graphs build on (package
# me.render.universal).
set(ME_SHADER_OUTPUT_DIR ${CMAKE_BINARY_DIR}/shaders)
set(ME_SHADER_LIB_DIR ${PROJECT_SOURCE_DIR}/packages/me.render.universal/shaders/lib)

# Where `dotnet build managed/MultiEngine.sln` puts Engine.Managed.dll (see managed/Directory.Build.props).
set(ME_MANAGED_DIR "${PROJECT_SOURCE_DIR}/bin/managed" CACHE PATH "Directory with Engine.Managed.dll")

function(me_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /wd4100 /wd4251 /wd4275)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
        # Release with symbols in separate PDB files (no effect on the code): the profiler's C++
        # sampling names functions from them, crash dumps and debuggers use them too.
        if(NOT CMAKE_MSVC_DEBUG_INFORMATION_FORMAT)
            target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi /FS>)
        endif()
        get_target_property(_type ${target} TYPE)
        if(NOT _type STREQUAL "STATIC_LIBRARY")
            target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter -Wno-missing-field-initializers)
    endif()
    me_precompiled_headers(${target})
endfunction()

# The precompiled header for one of the engine's targets (every target that calls me_warnings). Each target compiles
# its own with its own flags: one shared header would not fit targets with other flags, such as me.physics with Jolt's
# CPU options. C++ sources only: C files (miniaudio) compile without it. A source file that must not have it:
# SKIP_PRECOMPILE_HEADERS ON.
function(me_precompiled_headers target)
    if(NOT ME_PRECOMPILED_HEADERS)
        return()
    endif()
    get_target_property(_type ${target} TYPE)
    if(_type STREQUAL "INTERFACE_LIBRARY")
        return()
    endif()
    target_precompile_headers(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${PROJECT_SOURCE_DIR}/cmake/Precompiled.h>")
    # No __@@_PchSym_ symbol in the objects: CMake would export it from a DLL (WINDOWS_EXPORT_ALL_SYMBOLS) under the cut
    # name "__", which does not link once a static library with a precompiled header of its own (Jolt, me_game_runtime)
    # is part of the DLL.
    target_compile_options(${target} PRIVATE "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/Yl->")
endfunction()

if(ME_PLATFORM_WEB)
    include(cmake/Web.cmake)  # what the web build has and leaves out (the editor, the server, Vulkan, ...)
endif()
include(cmake/DependenciesCore.cmake)
include(cmake/Packages.cmake)

# Before the first add_subdirectory: ctest only sees the tests of folders added after it.
if(ME_BUILD_TESTS)
    enable_testing()
endif()

# core/      the core (always built)
# packages/  everything else: networking, physics, rendering, scripting, editor tools, ...
# editor/    the editor (library for editor packages + executable)
# runtime/   the game executables (dedicated server, client)
add_subdirectory(core)
if(NOT ME_PLATFORM_WEB)
    add_subdirectory(tools)  # me-package (signing and registry entries)
endif()
if(ME_BUILD_GRAPHICS AND ME_PLATFORM_WEB)
    include(cmake/DependenciesWeb.cmake)
elseif(ME_BUILD_GRAPHICS)
    include(cmake/Dependencies.cmake)
endif()
if(ME_BUILD_GRAPHICS AND ME_WITH_DOTNET AND NOT ME_PLATFORM_WEB)
    # Before the packages: their editor libraries link the editor (MultiEngine::editor).
    add_subdirectory(editor)
endif()
me_add_package_folders(${PROJECT_SOURCE_DIR}/packages)
# Every package library (they are loaded at run time, nothing links most of them).
get_property(_package_targets GLOBAL PROPERTY ME_PACKAGE_TARGETS)
add_custom_target(me_packages)
if(_package_targets)
    add_dependencies(me_packages ${_package_targets})
endif()
if(TARGET editor)
    add_dependencies(editor me_packages)
endif()
add_subdirectory(runtime)

if(ME_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(NOT ME_PLATFORM_WEB)  # no SDK for packages built outside the engine on the web: they are linked into the module
    include(cmake/Sdk.cmake)
endif()

# ME_FAST_DEBUG (above)
if(ME_FAST_DEBUG)
    foreach(t Jolt me_core me_physics me_softbody me_terrain_heightmap me_terrain me_terrain_graph_core me_audio
              softbody_tests terrain_tests terrain_bodies_tests terrain_graph_tests audio_tests)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE $<$<CONFIG:Debug>:$<IF:$<BOOL:${MSVC}>,/O1,-O1>>)
        endif()
    endforeach()
    # optimized as in a release: chart_tests checks the drawing that MSVC's /O2 once broke (cmake/Dependencies.cmake)
    if(MSVC AND TARGET me_imgui)
        target_compile_options(me_imgui PRIVATE $<$<CONFIG:Debug>:/O2>)
    endif()
endif()
