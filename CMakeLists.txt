cmake_minimum_required(VERSION 3.20)
project(MultiEngine VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ME_BUILD_TESTS "Build engine tests" ON)
option(ME_BUILD_GRAPHICS "Build the Vulkan renderer, the editor and the game client (downloads SDL3, Vulkan headers, volk, VMA, Dear ImGui, assimp, Slang)" ON)
option(ME_WITH_DOTNET "Build the C# scripting module (needs the .NET 8+ runtime at run time, nothing at build time)" ON)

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
include(cmake/Modules.cmake)

# engine/   the core (always built)
# modules/  optional and platform parts: physics, renderer, networking, C#, editor tools, ...
# runtime/  the game executables (dedicated server, client)
# editor/   the editor
add_subdirectory(engine)
if(ME_BUILD_GRAPHICS)
    include(cmake/Dependencies.cmake)
    # What editor parts of modules build against: the editor's public headers + ImGui.
    add_library(me_editor_api INTERFACE)
    target_include_directories(me_editor_api INTERFACE editor/include)
    target_link_libraries(me_editor_api INTERFACE me_engine me_render me_imgui nlohmann_json::nlohmann_json)
endif()
add_subdirectory(modules)
add_subdirectory(runtime)
if(ME_BUILD_GRAPHICS AND ME_WITH_DOTNET)
    add_subdirectory(editor)
endif()

if(ME_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
