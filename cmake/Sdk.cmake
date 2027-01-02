# The installed engine = the SDK: everything needed to make games AND to build packages for
# this engine without its source code.
#
#   cmake --install build/<Config> --prefix <folder>        (build.bat sdk -> build\<Config>\sdk)
#
#   <folder>/
#     bin/                    editor, GameServer, GameClient, MultiEngineRendezvous, me.core + package libraries, imgui, SDL3,
#                             shaders/ (SPIR-V), managed/ (C#), tools/, docs/
#     lib/                    import libraries (Windows) and the static Vulkan loader (volk)
#     core/include/           core headers
#     editor/include/         editor API for editor libraries of packages (EditorPackage, EditorContext, ...)
#     editor/locales/
#     packages/<id>/          package.json, features.json, include/, locales/, Documentation~/, Samples~/, shaders/
#     third_party/include/    headers the engine's headers use (nlohmann/json, Vulkan, volk, VMA, ImGui, SDL3)
#     templates/              new projects and scripts
#     web/                    the engine for the browser (.NET's runtime and the engine in one WebAssembly module, WGSL
#                             shaders; threads/: with threads), if it was built: build.bat web, web-threads
#     branding/               the logo games show ("Made with Multi Engine")
#     cmake/                  MultiEngineConfig.cmake (find_package(MultiEngine)) + Packages.cmake
#
# A package built against it (outside the engine):
#   cmake_minimum_required(VERSION 3.20)
#   project(MyPackage CXX)
#   find_package(MultiEngine REQUIRED)       # -DMultiEngine_DIR=<folder>/cmake
#   me_add_package(TARGET my_package SOURCES src/MyPackage.cpp RUNTIME_FACTORY createMyPackage)
# The editor does exactly this for packages with a Native/ folder in a project's Packages/.

include(GNUInstallDirs)

# ---- what to install
install(TARGETS me_core RUNTIME DESTINATION bin LIBRARY DESTINATION bin ARCHIVE DESTINATION lib)
get_property(_package_targets GLOBAL PROPERTY ME_PACKAGE_TARGETS)
foreach(t IN LISTS _package_targets)
    install(TARGETS ${t} RUNTIME DESTINATION bin LIBRARY DESTINATION bin ARCHIVE DESTINATION lib)
endforeach()
install(DIRECTORY core/include/ DESTINATION core/include)
install(FILES cmake/Packages.cmake DESTINATION cmake)
# Without local builds of the templates (templates/services/*/bin, obj: ignored by git).
install(DIRECTORY templates/ DESTINATION templates PATTERN "bin" EXCLUDE PATTERN "obj" EXCLUDE)
install(FILES README.md LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)
# The logo games show (LICENSE, condition 2)
install(FILES branding/made-with-on-dark.svg branding/made-with-on-light.svg branding/generated/made-with-on-dark.png branding/generated/made-with-on-light.png
        DESTINATION branding)

# The license files of the third-party libraries this build downloaded (THIRD_PARTY_NOTICES.md lists them):
# licenses/<library>/. A library the build did not fetch (e.g. no editor, no Steam Audio) is skipped.
include(FetchContent)
foreach(dep SDL3 vulkan_headers volk vma imgui imguizmo assimp meshoptimizer xatlas slang dawn nlohmann_json enet6 monocypher zstd bcdec rgbcx jolt
            recastnavigation miniaudio signalsmith_linear signalsmith_stretch libogg libvorbis tinysoundfont steamaudio moltenvk oidn)
    FetchContent_GetProperties(${dep})
    string(TOLOWER ${dep} _dep_lc)
    if(NOT ${_dep_lc}_POPULATED OR NOT EXISTS "${${_dep_lc}_SOURCE_DIR}")
        continue()
    endif()
    file(GLOB _dep_licenses LIST_DIRECTORIES false "${${_dep_lc}_SOURCE_DIR}/[Ll][Ii][Cc][Ee][Nn][CcSs][Ee]*" "${${_dep_lc}_SOURCE_DIR}/COPYING*"
         "${${_dep_lc}_SOURCE_DIR}/NOTICE*")
    if(_dep_licenses)
        install(FILES ${_dep_licenses} DESTINATION licenses/${_dep_lc})
    endif()
endforeach()

# Libraries downloaded as single files (me_fetch_files)
get_property(_fetched_files GLOBAL PROPERTY ME_FETCHED_FILES)
foreach(_entry IN LISTS _fetched_files)
    string(REPLACE "|" ";" _entry "${_entry}")
    list(GET _entry 0 _dep)
    list(GET _entry 1 _dep_dir)
    file(GLOB _dep_licenses LIST_DIRECTORIES false "${_dep_dir}/LICENSE*" "${_dep_dir}/NOTICE*")
    install(FILES ${_dep_licenses} DESTINATION licenses/${_dep})
endforeach()

# Fonts compiled into me.graphics (in the repository, not downloaded)
if(ME_BUILD_GRAPHICS)
    install(FILES packages/me.graphics/fonts/LICENSE DESTINATION licenses/dejavu)
endif()

install(FILES docs/engine-guide.md DESTINATION docs)
# The manual (the editor's MCP tools read it) and the scripts the editor builds project packages with.
install(DIRECTORY docs/manual/ DESTINATION docs/manual)
install(DIRECTORY docs/tutorials/ DESTINATION docs/tutorials)
install(FILES scripts/build-package.bat DESTINATION scripts)
install(PROGRAMS scripts/build-package.sh DESTINATION scripts)
install(DIRECTORY ${nlohmann_json_SOURCE_DIR}/single_include/ DESTINATION third_party/include)

# Package folders without their sources (headers, manifest, docs, samples, translations, shaders).
file(GLOB _package_dirs LIST_DIRECTORIES true ${PROJECT_SOURCE_DIR}/packages/*)
foreach(dir IN LISTS _package_dirs)
    if(NOT EXISTS ${dir}/package.json)
        continue()
    endif()
    get_filename_component(name ${dir} NAME)
    install(FILES ${dir}/package.json DESTINATION packages/${name})
    install(FILES ${dir}/features.json DESTINATION packages/${name} OPTIONAL)
    foreach(sub include locales Documentation~ Samples~ shaders)
        if(EXISTS ${dir}/${sub})
            install(DIRECTORY ${dir}/${sub}/ DESTINATION packages/${name}/${sub})
        endif()
    endforeach()
endforeach()

if(TARGET me_graphics)
    install(TARGETS me_imgui me_volk RUNTIME DESTINATION bin LIBRARY DESTINATION bin ARCHIVE DESTINATION lib)
    install(FILES $<TARGET_FILE:SDL3-shared> DESTINATION bin)
    if(WIN32)
        install(FILES $<TARGET_LINKER_FILE:SDL3-shared> DESTINATION lib)
    else()
        install(FILES $<TARGET_SONAME_FILE:SDL3-shared> DESTINATION bin)
    endif()
    if(TARGET me_dawn)  # webgpu_dawn.dll: without it me.graphics.webgpu does not load, in the editor and in games
        install(FILES $<TARGET_FILE:me_dawn> DESTINATION bin)
    endif()
    install(DIRECTORY ${vulkan_headers_SOURCE_DIR}/include/ DESTINATION third_party/include)
    install(FILES ${volk_SOURCE_DIR}/volk.h DESTINATION third_party/include)
    install(FILES ${vma_SOURCE_DIR}/include/vk_mem_alloc.h DESTINATION third_party/include)
    install(FILES ${imgui_SOURCE_DIR}/imgui.h ${imgui_SOURCE_DIR}/imconfig.h ${imgui_SOURCE_DIR}/imgui_internal.h
                  ${imgui_SOURCE_DIR}/imstb_textedit.h ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.h
                  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.h ${imguizmo_SOURCE_DIR}/src/ImGuizmo.h
            DESTINATION third_party/include)
    install(DIRECTORY ${SDL3_SOURCE_DIR}/include/SDL3 DESTINATION third_party/include)
    # OPTIONAL, not if(EXISTS): on the first configure of a build folder the shaders are not compiled yet.
    install(DIRECTORY ${ME_SHADER_OUTPUT_DIR}/ DESTINATION bin/shaders OPTIONAL FILES_MATCHING PATTERN "*.spv")
    # The shader compiler: shader graphs and VFX graphs are compiled by the editor
    # (installedEngineDir() in me/editor/Platform.h). Without the LLVM backend (CPU targets only, 80 MB).
    if(ME_SLANGC)
        get_filename_component(_slang_bin ${ME_SLANGC} DIRECTORY)
        install(DIRECTORY ${_slang_bin}/ DESTINATION bin/slang USE_SOURCE_PERMISSIONS
                PATTERN "slang-llvm*" EXCLUDE PATTERN "gfx*" EXCLUDE PATTERN "slangd*" EXCLUDE PATTERN "slangi*" EXCLUDE
                PATTERN "slang.exe" EXCLUDE PATTERN "*.slang" EXCLUDE)
        # Linux / macOS: slangc finds its libraries in ../lib (its rpath), so bin/lib; Windows has them in bin/
        if(NOT WIN32)
            install(DIRECTORY ${_slang_bin}/../lib/ DESTINATION bin/lib USE_SOURCE_PERMISSIONS
                    PATTERN "libslang-llvm*" EXCLUDE PATTERN "libgfx*" EXCLUDE PATTERN "cmake" EXCLUDE PATTERN "pkgconfig" EXCLUDE
                    PATTERN "*.a" EXCLUDE)
        endif()
    endif()
endif()
if(TARGET me_editor)
    install(TARGETS me_editor editor RUNTIME DESTINATION bin LIBRARY DESTINATION bin ARCHIVE DESTINATION lib)
    install(DIRECTORY editor/include/ DESTINATION editor/include)
    install(DIRECTORY editor/locales/ DESTINATION editor/locales)
endif()
foreach(exe GameServer GameClient MultiEngineRendezvous me-package)
    if(TARGET ${exe})
        install(TARGETS ${exe} RUNTIME DESTINATION bin)
    endif()
endforeach()
# The engine for the browser (docs/design/web-builds.md): the same files for every platform. OPTIONAL: most builds have none.
install(DIRECTORY ${PROJECT_SOURCE_DIR}/build/web/module/ DESTINATION web OPTIONAL)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/build/web-threads/module/ DESTINATION web/threads OPTIONAL)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/build/web/shaders/ DESTINATION web/shaders OPTIONAL FILES_MATCHING PATTERN "*.wgsl")
# C# assemblies, tools and documentation built by dotnet (build.bat runs it before CMake)
foreach(sub managed tools docs generators)
    install(DIRECTORY ${PROJECT_SOURCE_DIR}/bin/${sub}/ DESTINATION bin/${sub} OPTIONAL)
endforeach()

# ---- MultiEngineConfig.cmake: imported targets with the names packages use inside the engine
set(_targets "")
macro(_me_sdk_target name file kind includes deps defs)
    string(APPEND _targets "me_sdk_import(\"${name}\" \"${file}\" ${kind} \"${includes}\" \"${deps}\" \"${defs}\")\n")
endmacro()
_me_sdk_target(core me.core SHARED "core/include;third_party/include" "" "")
if(TARGET me_graphics)
    _me_sdk_target(volk me_volk STATIC "third_party/include" "" "VK_NO_PROTOTYPES")
    _me_sdk_target(sdl3 SDL3 SHARED "third_party/include" "" "")
    if(WIN32)
        _me_sdk_target(imgui imgui SHARED "third_party/include" "" "IMGUI_DISABLE_OBSOLETE_FUNCTIONS;IMGUI_ENABLE_TEST_ENGINE;IMGUI_IMPL_API=;IMGUI_API=__declspec(dllimport)")
    else()
        _me_sdk_target(imgui imgui SHARED "third_party/include" "" "IMGUI_DISABLE_OBSOLETE_FUNCTIONS;IMGUI_ENABLE_TEST_ENGINE;IMGUI_IMPL_API=")
    endif()
endif()
foreach(dir IN LISTS _package_dirs)
    if(NOT EXISTS ${dir}/package.json)
        continue()
    endif()
    get_filename_component(name ${dir} NAME)
    me_read_package_json(${dir}/package.json S)
    set(deps "core")
    foreach(d IN LISTS S_DEPS)
        list(APPEND deps ${d})
    endforeach()
    if(S_ID STREQUAL "me.graphics")
        list(APPEND deps volk imgui sdl3)
    endif()
    set(includes "packages/${name}/include")
    foreach(d IN LISTS S_OPTIONAL_DEPS)
        list(APPEND includes "packages/${d}/include")  # headers of optional dependencies (see Packages.cmake)
    endforeach()
    if(TARGET MultiEngine::${S_ID})
        _me_sdk_target(${S_ID} ${S_ID} SHARED "${includes}" "${deps}" "")
    endif()
    if(TARGET MultiEngine::${S_ID}.editor)
        _me_sdk_target(${S_ID}.editor ${S_ID}.editor SHARED "" "${S_ID};editor" "")
    endif()
endforeach()
if(TARGET me_editor)
    _me_sdk_target(editor me.editor SHARED "editor/include" "core;me.netcode;me.rendering;me.graphics;me.render.universal;imgui" "")
endif()

set(ME_SDK_TARGETS "${_targets}")
set(ME_SDK_VERSION ${PROJECT_VERSION})
set(ME_SDK_CONFIG "${CMAKE_BUILD_TYPE}")
configure_file(${PROJECT_SOURCE_DIR}/cmake/MultiEngineConfig.cmake.in ${CMAKE_BINARY_DIR}/sdk-config/MultiEngineConfig.cmake @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/sdk-config/MultiEngineConfig.cmake DESTINATION cmake)
