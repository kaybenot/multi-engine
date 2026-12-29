# Third-party libraries for the renderer, the asset importer and the editor. Downloaded once
# by CMake into build/<Config>/_deps (nothing to install by hand). Versions are pinned on purpose.
# (nlohmann/json, needed by the engine core too, is declared in DependenciesCore.cmake.)

# --- SDL3: window, input, gamepads, Vulkan surface ----------------------------------------
FetchContent_Declare(SDL3 URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz)
# Shared: the window (me.graphics), the editor and the game client use one SDL (one event queue).
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(SDL3)

# --- Vulkan headers + volk (loads Vulkan at run time: no SDK needed to build) -------------
me_fetch_sources(vulkan_headers https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz)
me_fetch_sources(volk https://github.com/zeux/volk/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz)
# Static: every library that calls Vulkan has its own copy of the function pointers and loads
# them with me::render::bindVulkan() (packages/me.graphics/include/me/render/VulkanContext.h).
add_library(me_volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(me_volk PUBLIC ${volk_SOURCE_DIR} ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(me_volk PUBLIC VK_NO_PROTOTYPES)
# Hidden on ELF platforms too (DLLs never share them): otherwise the dynamic linker binds every
# library's vkXxx pointers to the first copy it loaded, which another library never filled in.
set_target_properties(me_volk PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    target_compile_definitions(me_volk PRIVATE VK_USE_PLATFORM_WIN32_KHR)
endif()

# --- MoltenVK: Vulkan on macOS (over Metal). Prebuilt, next to the executables (libMoltenVK.dylib), which
# me.graphics loads directly (no Vulkan loader needed; a Vulkan SDK's loader is used instead with ME_VULKAN_LIBRARY).
if(APPLE)
    set(ME_MOLTENVK_VERSION 1.4.1)
    FetchContent_Declare(moltenvk
        URL https://github.com/KhronosGroup/MoltenVK/releases/download/v${ME_MOLTENVK_VERSION}/MoltenVK-macos.tar
        SOURCE_SUBDIR __no_cmake__)
    FetchContent_MakeAvailable(moltenvk)
    set(_mvk_dylib ${moltenvk_SOURCE_DIR}/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib)
    if(NOT EXISTS ${_mvk_dylib})
        file(GLOB_RECURSE _mvk_dylib ${moltenvk_SOURCE_DIR}/*/libMoltenVK.dylib)
        list(GET _mvk_dylib 0 _mvk_dylib)
    endif()
    file(MAKE_DIRECTORY ${ME_BIN_DIR})
    configure_file(${_mvk_dylib} ${ME_BIN_DIR}/libMoltenVK.dylib COPYONLY)
    install(FILES ${_mvk_dylib} DESTINATION bin)
endif()

# --- Vulkan Memory Allocator (header-only; implemented in me.graphics) ------------------
me_fetch_sources(vma https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.5.0.tar.gz)

# --- Dear ImGui (docking branch) + ImGuizmo -------------------------------------------------
# A shared library (imgui.dll): the editor and the editor libraries of packages draw into one
# ImGui context. The SDL3 / Vulkan backends are compiled into me.graphics (they use its Vulkan
# functions), see packages/me.graphics.
me_fetch_sources(imgui https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz)
# AddRect of a thick border with slightly rounded corners: MSVC 19.44 and newer (/O2, x64) reads the vertex counter before the
# loop that advances it, so the corners' triangles join the wrong vertices and smear over the whole box. The index is worked
# out instead, as ImGui does since 1.93.2 (github.com/ocornut/imgui/issues/9651): goes away with that version.
set(_tiny ${imgui_SOURCE_DIR}/imgui_draw.cpp)
file(READ "${_tiny}" _tiny_code)
set(_tiny_fix "const int stem_idx = arc_idx + (is_rounded ? arc_point_count : 1);")
string(FIND "${_tiny_code}" "${_tiny_fix}" _tiny_done)
if(_tiny_done EQUAL -1)
    string(REPLACE "const int stem_idx = (int)_VtxCurrentIdx;" "${_tiny_fix}" _tiny_fixed "${_tiny_code}")
    if(_tiny_fixed STREQUAL _tiny_code)
        message(FATAL_ERROR "imgui_draw.cpp changed: check whether the fix of _AddRectTinyRounding is still needed")
    endif()
    file(WRITE "${_tiny}" "${_tiny_fixed}")
endif()
me_fetch_sources(imguizmo https://github.com/CedricGuillemet/ImGuizmo/archive/105e4fde45e4e74aae8973d98750820ef7aca7e2.tar.gz)
add_library(me_imgui SHARED
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp
    ${PROJECT_SOURCE_DIR}/cmake/imgui/ImGuiHooks.cpp  # item hooks: the editor notices edits of any widget (undo)
)
set_target_properties(me_imgui PROPERTIES OUTPUT_NAME imgui)
me_shared_library(me_imgui)
target_include_directories(me_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imguizmo_SOURCE_DIR}/src)
target_compile_definitions(me_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_IMPL_API= IMGUI_ENABLE_TEST_ENGINE)
if(WIN32)
    target_compile_definitions(me_imgui PRIVATE "IMGUI_API=__declspec(dllexport)" INTERFACE "IMGUI_API=__declspec(dllimport)")
else()
    target_compile_definitions(me_imgui PUBLIC "IMGUI_API=__attribute__((visibility(\"default\")))")
endif()
add_library(MultiEngine::imgui ALIAS me_imgui)

# --- assimp: model import (FBX, glTF, OBJ, ...). Editor only: games load our own .mesh files.
FetchContent_Declare(assimp URL https://github.com/assimp/assimp/archive/refs/tags/v6.0.5.tar.gz)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
# macOS: the system's zlib (assimp's bundled copy defines fdopen away, which Apple's current SDK headers reject)
if(APPLE)
    set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)
else()
    set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
endif()
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
foreach(fmt FBX OBJ GLTF COLLADA 3DS PLY STL)
    set(ASSIMP_BUILD_${fmt}_IMPORTER ON CACHE BOOL "" FORCE)
endforeach()
# assimp would put its own ccache in front of every compiler call (a global launch rule): switched off. With MSVC it adds
# /Zi (a shared PDB) to its flags, which a compiler cache can't store: there it is built without the launcher (CI's sccache).
set(ASSIMP_BUILD_USE_CCACHE OFF CACHE BOOL "" FORCE)
# With a launcher the debug info format comes from CMAKE_MSVC_DEBUG_INFORMATION_FORMAT (CMakeLists.txt), which
# assimp's older policies ignore: it builds without debug info, so there is no .pdb for its install rule.
if(CMAKE_CXX_COMPILER_LAUNCHER)
    set(ASSIMP_INSTALL_PDB OFF CACHE BOOL "" FORCE)
endif()
set(_me_c_launcher "${CMAKE_C_COMPILER_LAUNCHER}")
set(_me_cxx_launcher "${CMAKE_CXX_COMPILER_LAUNCHER}")
if(MSVC)
    set(CMAKE_C_COMPILER_LAUNCHER "")
    set(CMAKE_CXX_COMPILER_LAUNCHER "")
endif()
FetchContent_MakeAvailable(assimp)
# Animated blend shapes of an FBX: assimp never frees what it collects their keys in (6.0.5).
set(_morph "${assimp_SOURCE_DIR}/code/AssetLib/FBX/FBXConverter.cpp")
file(READ "${_morph}" _morph_code)
string(FIND "${_morph_code}" "delete animData;" _morph_done)
if(_morph_done EQUAL -1)
    set(_morph_at "                anim->mMorphMeshChannels[i++] = meshMorphAnim;\n")
    string(FIND "${_morph_code}" "${_morph_at}" _morph_found)
    if(_morph_found EQUAL -1)
        message(FATAL_ERROR "assimp changed: look again at the keys of blend shapes in ${_morph}")
    endif()
    string(REPLACE "${_morph_at}" "${_morph_at}                for (auto &animIt : *animData) delete animIt.second;\n                delete animData;\n" _morph_code "${_morph_code}")
    file(WRITE "${_morph}" "${_morph_code}")
endif()
# assimp's own /Zi stays: no second debug info format from CMAKE_MSVC_DEBUG_INFORMATION_FORMAT (D9025 on every file)
if(TARGET assimp)
    set_target_properties(assimp PROPERTIES MSVC_DEBUG_INFORMATION_FORMAT "")
endif()
set(CMAKE_C_COMPILER_LAUNCHER "${_me_c_launcher}")
set(CMAKE_CXX_COMPILER_LAUNCHER "${_me_cxx_launcher}")

# --- xatlas: places in a lightmap for the triangles of a model (editor only)
me_fetch_sources(xatlas https://github.com/jpcy/xatlas/archive/f700c7790aaa030e794b52ba7791a05c085faf0c.tar.gz)
add_library(me_xatlas STATIC ${xatlas_SOURCE_DIR}/source/xatlas/xatlas.cpp)
target_include_directories(me_xatlas SYSTEM PUBLIC ${xatlas_SOURCE_DIR}/source/xatlas)
target_compile_definitions(me_xatlas PRIVATE XA_MULTITHREADED=0)  # the importers have their own threads
set_target_properties(me_xatlas PROPERTIES CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(me_xatlas PRIVATE /w)
else()
    target_compile_options(me_xatlas PRIVATE -w)
endif()

# --- Texture compression (editor only: games read the result). BC7: the scalar version of bc7e, one file of Basis Universal.
# BC1 and BC5: rgbcx of bc7enc_rdo.
me_fetch_files(bc7e https://raw.githubusercontent.com/BinomialLLC/basis_universal/v2_50
    encoder/basisu_bc7e_scalar.cpp=684b106e6037042bee065694e5956a97ba91cf2b2417c1a44217e0087a5e808f
    encoder/basisu_bc7e_scalar.h=5395f673cbdb9b4ce5115d18369f36b6002712bf88ac3ce71170cdeace889b79
    NOTICE=a710c77f53231533f19fbc00e04a7109077f2dec74232b62a96f2ac1a1c04c85
    LICENSE=065fcf48d6af21c0b75e23be5ed5753aee75c892e1c2cf178fa6736305614a5c)
me_fetch_sources(rgbcx https://github.com/richgel999/bc7enc_rdo/archive/b9438627eef73a1157e84201b6fa6eb2ffd6d9f0.tar.gz)
add_library(me_texture_encoders STATIC ${bc7e_SOURCE_DIR}/basisu_bc7e_scalar.cpp ${rgbcx_SOURCE_DIR}/rgbcx.cpp)
target_include_directories(me_texture_encoders SYSTEM PUBLIC ${bc7e_SOURCE_DIR} ${rgbcx_SOURCE_DIR})
set_target_properties(me_texture_encoders PROPERTIES CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(me_texture_encoders PRIVATE /w)
else()
    target_compile_options(me_texture_encoders PRIVATE -w -O2)  # (a Debug editor imports textures too)
endif()

# --- Slang shader compiler (prebuilt, for the machine that builds; shared with the web build) ---------------------
include(${CMAKE_CURRENT_LIST_DIR}/DependenciesSlang.cmake)

# --- Dawn: WebGPU (D3D12 / D3D11 / Vulkan) for package me.graphics.webgpu (prebuilt, Release) -----
# The official release of google/dawn: webgpu_dawn.dll with the C API (webgpu.h), so one Release
# DLL serves Debug and Release builds of the engine. Only downloaded with ME_WITH_WEBGPU.
# The Windows package is built on GitHub's windows-latest (Visual Studio 2026), so its static library
# calls the vectorized algorithms of the MSVC 14.50+ STL (__std_rotate, __std_unique_4...); an older
# toolset can't link it. Then the package is skipped for this build only, not switched off in the cache.
if(ME_WITH_WEBGPU AND MSVC AND MSVC_VERSION LESS 1950)
    message(WARNING "WebGPU (Dawn): the prebuilt Dawn needs MSVC 14.50+ (Visual Studio 2026), this is "
        "${CMAKE_CXX_COMPILER_VERSION}; me.graphics.webgpu is skipped")
    set(ME_WITH_WEBGPU OFF)
endif()
if(ME_WITH_WEBGPU)
    set(ME_DAWN_RELEASE v20261113.214538)
    set(ME_DAWN_COMMIT 7daf3b0bee2c73621001ab15b256b5a84fb0b45f)
    if(WIN32)
        FetchContent_Declare(dawn
            URL https://github.com/google/dawn/releases/download/${ME_DAWN_RELEASE}/Dawn-${ME_DAWN_COMMIT}-windows-latest-Release.tar.gz
            URL_HASH SHA256=94a43a12086a510af44cfbbad9c3530c3a2249246ac5cff1241ee7ee47407811
            SOURCE_SUBDIR __no_cmake__)
        FetchContent_MakeAvailable(dawn)
        # webgpu_dawn.dll: the C API of the static Release library, always with the release CRT (/MD),
        # so Debug builds of the engine use it too (only C functions cross the DLL boundary). The
        # exports are every wgpu* function the header declares.
        file(READ ${dawn_SOURCE_DIR}/include/dawn/webgpu.h _wgpu_header)
        string(REGEX MATCHALL "WGPU_EXPORT [^\n(]*[ *]wgpu[A-Z][A-Za-z0-9]*\\(" _wgpu_decls "${_wgpu_header}")
        set(_wgpu_def "EXPORTS\n")
        foreach(_decl IN LISTS _wgpu_decls)
            string(REGEX MATCH "wgpu[A-Z][A-Za-z0-9]*" _fn "${_decl}")
            string(APPEND _wgpu_def "    ${_fn}\n")
        endforeach()
        set(_dawn_dir ${CMAKE_BINARY_DIR}/webgpu_dawn)
        # written only when they change: a rewritten file would relink webgpu_dawn.dll at every configure
        me_write_generated(${_dawn_dir}/webgpu_dawn.def "${_wgpu_def}")
        me_write_generated(${_dawn_dir}/webgpu_dawn.c "/* exports only: webgpu_dawn.def */\n")
        add_library(me_dawn SHARED ${_dawn_dir}/webgpu_dawn.c ${_dawn_dir}/webgpu_dawn.def)
        me_shared_library(me_dawn)
        set_target_properties(me_dawn PROPERTIES OUTPUT_NAME webgpu_dawn WINDOWS_EXPORT_ALL_SYMBOLS OFF MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
        target_link_libraries(me_dawn PRIVATE ${dawn_SOURCE_DIR}/lib/webgpu_dawn.lib user32.lib onecore_apiset.lib dxguid.lib advapi32.lib dbghelp.lib)
        target_link_options(me_dawn PRIVATE /OPT:REF /IGNORE:4221)
        target_include_directories(me_dawn INTERFACE ${dawn_SOURCE_DIR}/include)
        target_compile_definitions(me_dawn INTERFACE WGPU_SHARED_LIBRARY)
        add_library(MultiEngine::dawn ALIAS me_dawn)
    else()
        message(STATUS "WebGPU (Dawn): no prebuilt package wired up for this platform yet, me.graphics.webgpu is skipped")
        set(ME_WITH_WEBGPU OFF CACHE BOOL "" FORCE)
    endif()
endif()
