# Third-party libraries for the renderer, the asset importer and the editor. Downloaded once
# by CMake into build/<Config>/_deps (nothing to install by hand). Versions are pinned on purpose.
# (nlohmann/json, needed by the engine core too, is declared in DependenciesCore.cmake.)

# --- SDL3: window, input, gamepads, Vulkan surface ----------------------------------------
FetchContent_Declare(SDL3 URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(SDL3)

# --- Vulkan headers + volk (loads Vulkan at run time: no SDK needed to build) -------------
me_fetch_sources(vulkan_headers https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz)
me_fetch_sources(volk https://github.com/zeux/volk/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz)
add_library(me_volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(me_volk PUBLIC ${volk_SOURCE_DIR} ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(me_volk PUBLIC VK_NO_PROTOTYPES)
if(WIN32)
    target_compile_definitions(me_volk PRIVATE VK_USE_PLATFORM_WIN32_KHR)
endif()

# --- Vulkan Memory Allocator (header-only; implemented in engine/render) ------------------
me_fetch_sources(vma https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.5.0.tar.gz)

# --- Dear ImGui (docking branch) with SDL3 + Vulkan backends ------------------------------
me_fetch_sources(imgui https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz)
add_library(me_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
)
target_include_directories(me_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(me_imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(me_imgui PUBLIC me_volk SDL3::SDL3-static)

# --- ImGuizmo: translate / rotate / scale gizmos in the viewport ---------------------------
me_fetch_sources(imguizmo https://github.com/CedricGuillemet/ImGuizmo/archive/105e4fde45e4e74aae8973d98750820ef7aca7e2.tar.gz)
target_sources(me_imgui PRIVATE ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
target_include_directories(me_imgui PUBLIC ${imguizmo_SOURCE_DIR}/src)

# --- assimp: model import (FBX, glTF, OBJ, ...). Editor only: games load our own .mesh files.
FetchContent_Declare(assimp URL https://github.com/assimp/assimp/archive/refs/tags/v6.0.5.tar.gz)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
foreach(fmt FBX OBJ GLTF COLLADA 3DS PLY STL)
    set(ASSIMP_BUILD_${fmt}_IMPORTER ON CACHE BOOL "" FORCE)
endforeach()
FetchContent_MakeAvailable(assimp)

# --- Slang shader compiler (prebuilt) ------------------------------------------------------
set(ME_SLANG_VERSION 2026.21)
if(WIN32)
    set(_slang_pkg slang-${ME_SLANG_VERSION}-windows-x86_64.zip)
    set(_slangc_name slangc.exe)
elseif(APPLE)
    set(_slang_pkg slang-${ME_SLANG_VERSION}-macos-aarch64.zip)
    set(_slangc_name slangc)
else()
    set(_slang_pkg slang-${ME_SLANG_VERSION}-linux-x86_64.tar.gz)
    set(_slangc_name slangc)
endif()
me_fetch_sources(slang https://github.com/shader-slang/slang/releases/download/v${ME_SLANG_VERSION}/${_slang_pkg})
set(ME_SLANGC ${slang_SOURCE_DIR}/bin/${_slangc_name} CACHE FILEPATH "Slang compiler" FORCE)
