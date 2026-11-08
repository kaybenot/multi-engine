cmake_minimum_required(VERSION 3.20)
project(MultiEngine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ME_BUILD_TESTS "Build engine tests" ON)
option(ME_BUILD_GRAPHICS "Build the Vulkan renderer, the editor and the game client (downloads SDL3, Vulkan headers, volk, VMA, Dear ImGui, assimp, Slang)" ON)
option(ME_WITH_DOTNET "Build the C# scripting bridge (needs the .NET 8+ runtime at run time, nothing at build time)" ON)

# Everything runnable lands in build/bin (per configuration on multi-config generators).
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Where `dotnet build managed/MultiEngine.sln` puts Engine.Managed.dll (see managed/Directory.Build.props).
set(ME_MANAGED_DIR "${PROJECT_SOURCE_DIR}/bin/managed" CACHE PATH "Directory with Engine.Managed.dll")

function(me_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /wd4100)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter -Wno-missing-field-initializers)
    endif()
endfunction()

include(cmake/DependenciesCore.cmake)
add_subdirectory(engine)
if(ME_WITH_DOTNET)
    add_subdirectory(runtime/server)    # GameServer: dedicated server (headless)
endif()

if(ME_BUILD_GRAPHICS)
    include(cmake/Dependencies.cmake)
    add_subdirectory(engine/render)
    if(ME_WITH_DOTNET)
        add_subdirectory(runtime/client)  # GameClient: the game window
        add_subdirectory(editor)
    endif()
endif()

if(ME_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
