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
project(MultiEngine VERSION 0.5.0 LANGUAGES C CXX)

# The engine version lives in two places (C++ needs it as a constant); releases change both (scripts/release).
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/core/include/me/core/EngineVersion.h _me_version_line REGEX "kEngineVersion = \"")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" _me_header_version "${_me_version_line}")
if(NOT "${_me_header_version}" STREQUAL "${PROJECT_VERSION}")
    message(FATAL_ERROR "EngineVersion.h says ${_me_header_version}, CMakeLists.txt says ${PROJECT_VERSION}: keep them equal")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# The core and the packages are shared libraries; static third-party code ends up inside them.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(ME_BUILD_TESTS "Build engine tests" ON)
option(ME_BUILD_GRAPHICS "Build the Vulkan renderer, the editor and the game client (downloads SDL3, Vulkan headers, volk, VMA, Dear ImGui, assimp, Slang)" ON)
option(ME_WITH_DOTNET "Build the C# scripting package (needs the .NET 8+ runtime at run time, nothing at build time)" ON)
option(ME_WITH_WEBGPU "Build package me.graphics.webgpu: the WebGPU backend through Dawn (downloads the prebuilt Dawn release, Windows)" ON)

# Everything runnable (executables and every shared library) lands in build/<Config>/bin,
# import libraries in build/<Config>/lib.
set(ME_BIN_DIR ${CMAKE_BINARY_DIR}/bin)
set(ME_LIB_DIR ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${ME_BIN_DIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${ME_BIN_DIR})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${ME_LIB_DIR})
set(CMAKE_BUILD_RPATH "$ORIGIN")
set(CMAKE_INSTALL_RPATH "$ORIGIN")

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
endfunction()

include(cmake/DependenciesCore.cmake)
include(cmake/Packages.cmake)

# core/      the core (always built)
# packages/  everything else: networking, physics, rendering, scripting, editor tools, ...
# editor/    the editor (library for editor packages + executable)
# runtime/   the game executables (dedicated server, client)
add_subdirectory(core)
if(ME_BUILD_GRAPHICS)
    include(cmake/Dependencies.cmake)
endif()
if(ME_BUILD_GRAPHICS AND ME_WITH_DOTNET)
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
    enable_testing()
    add_subdirectory(tests)
endif()

include(cmake/Sdk.cmake)
