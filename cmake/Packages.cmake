# Engine packages (packages/<id>/, see core/include/me/packages/Package.h).
#
# Every folder in packages/ with a package.json and a CMakeLists.txt is a package. Its
# CMakeLists.txt builds its native libraries with one call:
#
#   me_add_package(
#       TARGET          <name>       # runtime library (shared: <id>.dll / lib<id>.so); omit if none
#       SOURCES         ...          #   its sources
#       INCLUDE         <dir>        #   public headers (default: include/ when it exists)
#       LINK            ...          #   extra public / private libraries
#       PRIVATE_LINK    ...
#       RUNTIME_FACTORY <function>   #   me::<function>() -> std::unique_ptr<me::Package> (optional)
#       EDITOR_TARGET   <name>       # editor library (<id>.editor.dll), loaded by the editor only
#       EDITOR_SOURCES  ...
#       EDITOR_LINK     ...
#       EDITOR_FACTORY  <function>)  #   me::editor::<function>() -> std::unique_ptr<me::editor::EditorPackage>
#
# Identity, dependencies and contexts come from package.json. Dependencies are linked
# automatically: the runtime library links the runtime libraries of the packages it depends
# on (MultiEngine::<id>), the editor library also links their editor libraries and the editor
# API (MultiEngine::editor). Optional dependencies only add their headers (no link: they may
# be missing at run time). "editorDependencies" are what only the editor library uses: it links
# them (and their editor libraries); the runtime library knows nothing of them.
#
# tests/dependency_tests.cpp checks at every build that the code includes only what these lists name.
#
# The same function works inside the engine and in the SDK (find_package(MultiEngine)), so a
# package builds the same way in both: in the engine every library has an alias with the SDK's
# name (MultiEngine::core, MultiEngine::me.netcode, MultiEngine::editor, ...).

# Shared library defaults: everything exported (see core/include/me/core/Export.h), output next
# to the executables, found there at run time on Linux too.
if(NOT ME_RPATH)  # set by the engine's CMakeLists.txt; the SDK includes this file without it
    if(APPLE)
        set(ME_RPATH "@loader_path")
    else()
        set(ME_RPATH "$ORIGIN")
    endif()
endif()

# Outside the engine's own build (find_package(MultiEngine): a project's package against the SDK) nothing has set the
# platform or the library type yet: packages are shared libraries for the platform the SDK is used on.
if(NOT ME_LIBRARY_TYPE)
    set(ME_LIBRARY_TYPE SHARED)
endif()
if(NOT ME_PLATFORM)
    if(EMSCRIPTEN)
        set(ME_PLATFORM web)
    elseif(WIN32)
        set(ME_PLATFORM windows)
    elseif(APPLE)
        set(ME_PLATFORM macos)
    else()
        set(ME_PLATFORM linux)
    endif()
endif()

function(me_shared_library target)
    set_target_properties(${target} PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        RUNTIME_OUTPUT_DIRECTORY ${ME_BIN_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${ME_BIN_DIR}
        ARCHIVE_OUTPUT_DIRECTORY ${ME_LIB_DIR}
        BUILD_RPATH "${ME_RPATH}"
        INSTALL_RPATH "${ME_RPATH}")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER ${config} upper)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${upper} ${ME_BIN_DIR}
            LIBRARY_OUTPUT_DIRECTORY_${upper} ${ME_BIN_DIR}
            ARCHIVE_OUTPUT_DIRECTORY_${upper} ${ME_LIB_DIR})
    endforeach()
endfunction()

# Writes a generated file only when its content changes (no needless rebuilds).
function(me_write_generated path content)
    file(WRITE ${path}.tmp "${content}")
    configure_file(${path}.tmp ${path} COPYONLY)
endfunction()

# Reads the parts of a package.json CMake needs: id, dependencies, optional and editor dependencies,
# native libraries. Sets <prefix>_ID, <prefix>_DEPS, <prefix>_OPTIONAL_DEPS, <prefix>_EDITOR_DEPS, <prefix>_NATIVE.
function(me_read_package_json file prefix)
    file(READ ${file} manifest)
    string(JSON id ERROR_VARIABLE err GET "${manifest}" id)
    if(err)
        message(FATAL_ERROR "${file}: ${err}")
    endif()
    set(deps "")
    set(optional "")
    set(editor_deps "")
    foreach(kind dependencies optionalDependencies editorDependencies)
        string(JSON type ERROR_VARIABLE err TYPE "${manifest}" ${kind})
        if(NOT err AND type STREQUAL "OBJECT")
            string(JSON n LENGTH "${manifest}" ${kind})
            if(n GREATER 0)
                math(EXPR last "${n} - 1")
                foreach(i RANGE ${last})
                    string(JSON dep MEMBER "${manifest}" ${kind} ${i})
                    if(kind STREQUAL "dependencies")
                        list(APPEND deps ${dep})
                    elseif(kind STREQUAL "optionalDependencies")
                        list(APPEND optional ${dep})
                    else()
                        list(APPEND editor_deps ${dep})
                    endif()
                endforeach()
            endif()
        endif()
    endforeach()
    set(platforms "")
    string(JSON type ERROR_VARIABLE err TYPE "${manifest}" platforms)
    if(NOT err AND type STREQUAL "ARRAY")
        string(JSON n LENGTH "${manifest}" platforms)
        if(n GREATER 0)
            math(EXPR last "${n} - 1")
            foreach(i RANGE ${last})
                string(JSON v GET "${manifest}" platforms ${i})
                list(APPEND platforms ${v})
            endforeach()
        endif()
    endif()
    set(native "")
    string(JSON type ERROR_VARIABLE err TYPE "${manifest}" native)
    if(NOT err AND type STREQUAL "ARRAY")
        string(JSON n LENGTH "${manifest}" native)
        if(n GREATER 0)
            math(EXPR last "${n} - 1")
            foreach(i RANGE ${last})
                string(JSON v GET "${manifest}" native ${i})
                list(APPEND native ${v})
            endforeach()
        endif()
    endif()
    set(${prefix}_ID "${id}" PARENT_SCOPE)
    set(${prefix}_DEPS "${deps}" PARENT_SCOPE)
    set(${prefix}_OPTIONAL_DEPS "${optional}" PARENT_SCOPE)
    set(${prefix}_EDITOR_DEPS "${editor_deps}" PARENT_SCOPE)
    set(${prefix}_NATIVE "${native}" PARENT_SCOPE)
    set(${prefix}_PLATFORMS "${platforms}" PARENT_SCOPE)
    set(${prefix}_MANIFEST "${manifest}" PARENT_SCOPE)
endfunction()

function(me_add_package)
    cmake_parse_arguments(P ""
        "TARGET;INCLUDE;RUNTIME_FACTORY;EDITOR_TARGET;EDITOR_FACTORY"
        "SOURCES;LINK;PRIVATE_LINK;EDITOR_SOURCES;EDITOR_LINK" ${ARGN})
    # package.json next to the CMakeLists.txt (engine packages) or one folder up (project
    # packages keep their C++ in Packages/<id>/Native)
    set(manifest_file ${CMAKE_CURRENT_SOURCE_DIR}/package.json)
    if(NOT EXISTS ${manifest_file} AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../package.json)
        get_filename_component(manifest_file ${CMAKE_CURRENT_SOURCE_DIR}/../package.json ABSOLUTE)
    endif()
    if(NOT EXISTS ${manifest_file})
        message(FATAL_ERROR "me_add_package: no package.json in ${CMAKE_CURRENT_SOURCE_DIR} or its parent folder")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${manifest_file})
    me_read_package_json(${manifest_file} PKG)
    set(id ${PKG_ID})
    # package.json "platforms" (windows, linux, macos, web; none listed: all): a package that does not run on the
    # platform of this build is skipped (its dependents check TARGET MultiEngine::<id>).
    if(PKG_PLATFORMS AND NOT ME_PLATFORM IN_LIST PKG_PLATFORMS)
        message(STATUS "package ${id}: not built for ${ME_PLATFORM} (package.json platforms: ${PKG_PLATFORMS})")
        return()
    endif()
    if(P_TARGET AND NOT "runtime" IN_LIST PKG_NATIVE)
        message(FATAL_ERROR "${manifest_file}: the package builds a runtime library: add \"native\": [\"runtime\"]")
    endif()
    if(P_EDITOR_TARGET AND NOT "editor" IN_LIST PKG_NATIVE)
        message(FATAL_ERROR "${manifest_file}: the package builds an editor library: add \"editor\" to \"native\"")
    endif()
    set(gen ${CMAKE_BINARY_DIR}/generated/packages/${id})

    # Headers of optional dependencies (no link).
    set(optional_includes "")
    foreach(dep IN LISTS PKG_OPTIONAL_DEPS)
        list(APPEND optional_includes "$<$<TARGET_EXISTS:MultiEngine::${dep}>:$<TARGET_PROPERTY:MultiEngine::${dep},INTERFACE_INCLUDE_DIRECTORIES>>")
    endforeach()

    # ---- runtime library
    if(P_TARGET)
        set(decl "")
        set(factory "nullptr")
        if(P_RUNTIME_FACTORY)
            set(decl "namespace me { std::unique_ptr<Package> ${P_RUNTIME_FACTORY}(); }\n")
            set(factory "&me::${P_RUNTIME_FACTORY}")
        endif()
        # Shared libraries export one mePackageEntry each. Linked statically (ME_STATIC_PACKAGES, the web build) every
        # package has its own name for it, and me_link_packages registers them all (me::native::registerStatic).
        set_property(GLOBAL APPEND PROPERTY ME_PACKAGE_IDS ${id})
        set(entry_name mePackageEntry)
        if(ME_STATIC_PACKAGES)
            string(MAKE_C_IDENTIFIER "mePackageEntry_${id}" entry_name)
            set_property(GLOBAL APPEND PROPERTY ME_STATIC_PACKAGE_ENTRIES ${entry_name})
        endif()
        me_write_generated(${gen}/PackageEntry.cpp
"// Generated from package.json by me_add_package() - do not edit.
#include \"me/core/EngineVersion.h\"
#include \"me/packages/Package.h\"
${decl}
extern \"C\" ME_EXPORT const me::PackageEntry* ${entry_name}() {
    static const me::PackageEntry entry{me::kPackageAbiVersion, \"${id}\", me::kEngineVersion, ${factory}};
    return &entry;
}
")
        add_library(${P_TARGET} ${ME_LIBRARY_TYPE} ${P_SOURCES} ${gen}/PackageEntry.cpp)
        add_library(MultiEngine::${id} ALIAS ${P_TARGET})
        set_target_properties(${P_TARGET} PROPERTIES OUTPUT_NAME ${id})
        me_shared_library(${P_TARGET})
        if(NOT P_INCLUDE AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/include)
            set(P_INCLUDE include)
        endif()
        if(P_INCLUDE)
            target_include_directories(${P_TARGET} PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/${P_INCLUDE}>)
        endif()
        # public: a package's headers may use types of an optional dependency (they are needed to
        # compile, not to run)
        target_include_directories(${P_TARGET} PUBLIC ${optional_includes})
        target_link_libraries(${P_TARGET} PUBLIC MultiEngine::core)
        foreach(dep IN LISTS PKG_DEPS)
            if(TARGET MultiEngine::${dep})
                target_link_libraries(${P_TARGET} PUBLIC MultiEngine::${dep})
            endif()
        endforeach()
        if(P_LINK)
            target_link_libraries(${P_TARGET} PUBLIC ${P_LINK})
        endif()
        if(P_PRIVATE_LINK)
            target_link_libraries(${P_TARGET} PRIVATE ${P_PRIVATE_LINK})
        endif()
        if(COMMAND me_warnings)
            me_warnings(${P_TARGET})
        endif()
        set_property(GLOBAL APPEND PROPERTY ME_PACKAGE_TARGETS ${P_TARGET})
    elseif("runtime" IN_LIST PKG_NATIVE)
        message(FATAL_ERROR "${manifest_file}: \"native\" lists \"runtime\" but me_add_package() has no TARGET")
    endif()

    # ---- editor library
    if(P_EDITOR_TARGET AND NOT ME_PLATFORM_WEB)
        if(NOT TARGET MultiEngine::editor)
            # No editor in this build (ME_BUILD_GRAPHICS off, an SDK without the editor).
            return()
        endif()
        set(decl "")
        set(factory "nullptr")
        if(P_EDITOR_FACTORY)
            set(decl "namespace me::editor { std::unique_ptr<EditorPackage> ${P_EDITOR_FACTORY}(); }\n")
            set(factory "&me::editor::${P_EDITOR_FACTORY}")
        endif()
        me_write_generated(${gen}/EditorPackageEntry.cpp
"// Generated from package.json by me_add_package() - do not edit.
#include \"me/core/EngineVersion.h\"
#include \"me/editor/EditorPackage.h\"
${decl}
extern \"C\" ME_EXPORT const me::editor::EditorPackageEntry* mePackageEditorEntry() {
    static const me::editor::EditorPackageEntry entry{me::kPackageAbiVersion, \"${id}\", ${factory}};
    return &entry;
}
")
        add_library(${P_EDITOR_TARGET} SHARED ${P_EDITOR_SOURCES} ${gen}/EditorPackageEntry.cpp)
        add_library(MultiEngine::${id}.editor ALIAS ${P_EDITOR_TARGET})
        set_target_properties(${P_EDITOR_TARGET} PROPERTIES OUTPUT_NAME ${id}.editor)
        me_shared_library(${P_EDITOR_TARGET})
        target_include_directories(${P_EDITOR_TARGET} PRIVATE ${optional_includes})
        # tr() of this library looks in packages/<id>/locales first (me/editor/I18n.h)
        target_compile_definitions(${P_EDITOR_TARGET} PRIVATE ME_I18N_DOMAIN="${id}")
        target_link_libraries(${P_EDITOR_TARGET} PUBLIC MultiEngine::editor)
        if(P_TARGET)
            target_link_libraries(${P_EDITOR_TARGET} PUBLIC ${P_TARGET})
        endif()
        foreach(dep IN LISTS PKG_DEPS)
            if(TARGET MultiEngine::${dep})
                target_link_libraries(${P_EDITOR_TARGET} PUBLIC MultiEngine::${dep})
            endif()
            if(TARGET MultiEngine::${dep}.editor)
                target_link_libraries(${P_EDITOR_TARGET} PUBLIC MultiEngine::${dep}.editor)
            endif()
        endforeach()
        # what only the editor library uses (package.json "editorDependencies"). A package later in the build is
        # not a target yet: the names are resolved when the build files are generated.
        foreach(dep IN LISTS PKG_EDITOR_DEPS)
            target_link_libraries(${P_EDITOR_TARGET} PRIVATE
                $<TARGET_NAME_IF_EXISTS:MultiEngine::${dep}> $<TARGET_NAME_IF_EXISTS:MultiEngine::${dep}.editor>)
        endforeach()
        if(P_EDITOR_LINK)
            target_link_libraries(${P_EDITOR_TARGET} PRIVATE ${P_EDITOR_LINK})
        endif()
        if(COMMAND me_warnings)
            me_warnings(${P_EDITOR_TARGET})
        endif()
        set_property(GLOBAL APPEND PROPERTY ME_PACKAGE_TARGETS ${P_EDITOR_TARGET})
    elseif("editor" IN_LIST PKG_NATIVE AND TARGET MultiEngine::editor AND NOT ME_PLATFORM_WEB)
        message(FATAL_ERROR "${manifest_file}: \"native\" lists \"editor\" but me_add_package() has no EDITOR_TARGET")
    endif()
endfunction()

# Compiles Slang shaders to SPIR-V, one file per entry point, into ME_SHADER_OUTPUT_DIR (where the
# renderer loads them by name: "terrain.vsTerrain"): <file>.<entry>.spv for the Full tier and
# <file>.<entry>.compat.spv for the Compat tier (SPIR-V 1.3, ME_TIER_COMPAT=1), <file>.<entry>.wgsl for
# WebGPU (with ME_WITH_WEBGPU), with the engine's shader library on the include
# path, and before it <source_dir>/lib when it exists: a package's own shader library (me.vfx: me_vfx*.slang),
# which may include the engine's but not the other way round. Entries: file:entry:stage[:full]
# (file = <source_dir>/<file>.slang; "full": no Compat tier or WebGPU variant). Creates the target <name>.
#   me_add_shaders(me_terrain_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders terrain:vsTerrain:vertex ...)
# Slang warnings the engine's shaders trigger by design: 39001 (explicit binding overlap: in WGSL a combined
# sampler becomes a texture and a sampler, and me.graphics.webgpu maps both back to the one RHI slot) and 15205
# (an undefined macro in #if, reported even behind defined(): #if defined(X) && X).
set(ME_SLANG_WARNINGS -warnings-disable 39001,15205)
# One slangc call. With Ninja or Makefiles slangc writes the files a shader includes into a depfile, so editing one
# file of the shader library recompiles only the shaders that include it; other generators fall back to every
# library file. `package_lib`: the package's own shader library folder ("" for none).
function(_me_slangc out src comment package_lib)
    if(CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
        set(_deps DEPFILE ${out}.d)
        set(_depfile_args -depfile ${out}.d)
    else()
        file(GLOB _shader_lib CONFIGURE_DEPENDS ${ME_SHADER_LIB_DIR}/*.slang)
        if(package_lib)
            file(GLOB _package_shader_lib CONFIGURE_DEPENDS ${package_lib}/*.slang)
            list(APPEND _shader_lib ${_package_shader_lib})
        endif()
        set(_deps DEPENDS ${_shader_lib})
        set(_depfile_args)
    endif()
    set(_includes)
    if(package_lib)
        set(_includes -I ${package_lib})
    endif()
    add_custom_command(
        OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${ME_SHADER_OUTPUT_DIR}
        COMMAND ${ME_SLANGC} ${src} ${_includes} -I ${ME_SHADER_LIB_DIR} ${ARGN} -fvk-use-entrypoint-name ${ME_SLANG_WARNINGS} ${_depfile_args} -o ${out}
        DEPENDS ${src}
        ${_deps}
        COMMENT "${comment}"
        VERBATIM)
endfunction()

function(me_add_shaders name source_dir)
    set(_spv_outputs)
    set(_lib "")
    if(IS_DIRECTORY ${source_dir}/lib AND NOT "${source_dir}/lib" STREQUAL "${ME_SHADER_LIB_DIR}")
        set(_lib ${source_dir}/lib)
    endif()
    foreach(entry IN LISTS ARGN)
        string(REPLACE ":" ";" _parts ${entry})
        list(GET _parts 0 _file)
        list(GET _parts 1 _entry)
        list(GET _parts 2 _stage)
        # a fourth part, "full": only for the Full tier (ray queries need Vulkan 1.3 devices)
        set(_full_only FALSE)
        if("full" IN_LIST _parts)
            set(_full_only TRUE)
        endif()
        set(_src ${source_dir}/${_file}.slang)
        if(ME_PLATFORM_WEB AND _full_only)
            continue()
        endif()
        if(ME_PLATFORM_WEB)
            # the browser has WebGPU only: the WGSL variant alone
            set(_wgsl ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.wgsl)
            _me_slangc(${_wgsl} ${_src} "slangc ${_file}.slang (${_entry}, WGSL)" "${_lib}"
                -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1 -entry ${_entry} -stage ${_stage})
            list(APPEND _spv_outputs ${_wgsl})
            continue()
        endif()
        set(_out ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.spv)
        _me_slangc(${_out} ${_src} "slangc ${_file}.slang (${_entry})" "${_lib}"
            -target spirv -entry ${_entry} -stage ${_stage})
        list(APPEND _spv_outputs ${_out})
        if(_full_only)
            continue()
        endif()
        # the Compat tier (docs/design/rhi.md): SPIR-V 1.3 (Vulkan 1.1) with ME_TIER_COMPAT defined
        set(_compat ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.compat.spv)
        _me_slangc(${_compat} ${_src} "slangc ${_file}.slang (${_entry}, Compat)" "${_lib}"
            -target spirv -profile spirv_1_3 -D ME_TIER_COMPAT=1 -entry ${_entry} -stage ${_stage})
        list(APPEND _spv_outputs ${_compat})
        # WebGPU (me.graphics.webgpu): WGSL, Compat tier, ME_BACKEND_WEBGPU=1
        if(ME_WITH_WEBGPU)
            set(_wgsl ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.wgsl)
            _me_slangc(${_wgsl} ${_src} "slangc ${_file}.slang (${_entry}, WGSL)" "${_lib}"
                -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1 -entry ${_entry} -stage ${_stage})
            list(APPEND _spv_outputs ${_wgsl})
        endif()
    endforeach()
    add_custom_target(${name} DEPENDS ${_spv_outputs})
endfunction()

# A package's part of the Universal Render Pipeline (renderer extensions, me/render/RendererExtension.h),
# compiled into its runtime library when the build has graphics: links the renderer, may use its
# private headers (packages/me.render.universal/src), defines <DEFINE>=1 and compiles the shaders.
#   me_add_package_rendering(TARGET me_terrain DEFINE ME_TERRAIN_RENDERING SOURCES render/X.cpp SHADERS terrain:vsTerrain:vertex ...)
function(me_add_package_rendering)
    cmake_parse_arguments(R "" "TARGET;DEFINE" "SOURCES;SHADERS" ${ARGN})
    if(NOT ME_BUILD_GRAPHICS)
        return()
    endif()
    target_sources(${R_TARGET} PRIVATE ${R_SOURCES})
    target_include_directories(${R_TARGET} PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.render.universal/src)
    target_link_libraries(${R_TARGET} PRIVATE me_render)
    target_compile_definitions(${R_TARGET} PRIVATE ${R_DEFINE}=1)
    if(R_SHADERS)
        me_add_shaders(${R_TARGET}_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders ${R_SHADERS})
        add_dependencies(${R_TARGET} ${R_TARGET}_shaders)
    endif()
endfunction()

# Adds every package folder under `dir` (with package.json + CMakeLists.txt), dependencies
# first, so a package can link the packages it depends on.
function(me_add_package_folders dir)
    file(GLOB children LIST_DIRECTORIES true RELATIVE ${dir} ${dir}/*)
    list(SORT children)
    set(pending "")
    foreach(child IN LISTS children)
        if(EXISTS ${dir}/${child}/package.json AND EXISTS ${dir}/${child}/CMakeLists.txt)
            me_read_package_json(${dir}/${child}/package.json M)
            # not for this platform (package.json "platforms"), or editor only in the web build: not even configured
            # (nothing of it is downloaded)
            if(M_PLATFORMS AND NOT ME_PLATFORM IN_LIST M_PLATFORMS)
                message(STATUS "package ${M_ID}: not built for ${ME_PLATFORM} (package.json platforms: ${M_PLATFORMS})")
                continue()
            endif()
            if(ME_PLATFORM_WEB AND NOT "runtime" IN_LIST M_NATIVE)
                continue()
            endif()
            set(_deps_${M_ID} ${M_DEPS})
            set(_folder_${M_ID} ${child})
            list(APPEND pending ${M_ID})
        endif()
    endforeach()
    set(added "")
    set(all ${pending})
    while(pending)
        set(progress OFF)
        set(still "")
        foreach(id IN LISTS pending)
            set(ready ON)
            foreach(dep IN LISTS _deps_${id})
                if(dep IN_LIST all AND NOT dep IN_LIST added)
                    set(ready OFF)
                endif()
            endforeach()
            if(ready)
                add_subdirectory(${dir}/${_folder_${id}} ${CMAKE_BINARY_DIR}/packages/${_folder_${id}})
                list(APPEND added ${id})
                set(progress ON)
            else()
                list(APPEND still ${id})
            endif()
        endforeach()
        if(NOT progress)
            message(FATAL_ERROR "Packages depend on each other in a cycle: ${still}")
        endif()
        set(pending ${still})
    endwhile()
endfunction()

# Packages linked into an executable. With shared libraries (desktop) nothing: packages are loaded at run time and
# the executable only has to be built after them. Linked statically (ME_STATIC_PACKAGES, the web build) the executable
# gets every package library and an object file that registers their entries before main() (me::native::registerStatic),
# so PackageCatalog finds them without opening libraries.
function(me_link_packages target)
    if(NOT ME_STATIC_PACKAGES)
        add_dependencies(${target} me_packages)
        return()
    endif()
    if(NOT TARGET me_static_packages)
        get_property(_targets GLOBAL PROPERTY ME_PACKAGE_TARGETS)
        get_property(_entries GLOBAL PROPERTY ME_STATIC_PACKAGE_ENTRIES)
        set(_decls "")
        set(_calls "")
        foreach(e IN LISTS _entries)
            string(APPEND _decls "extern \"C\" const me::PackageEntry* ${e}();\n")
            string(APPEND _calls "        me::native::registerStatic(&${e});\n")
        endforeach()
        me_write_generated(${CMAKE_BINARY_DIR}/generated/StaticPackages.cpp
"// Generated by me_link_packages() (cmake/Packages.cmake) - do not edit.
#include \"me/packages/Package.h\"
${_decls}
namespace {
struct Register {
    Register() {
${_calls}    }
} registerPackages;
}  // namespace
")
        add_library(me_static_packages OBJECT ${CMAKE_BINARY_DIR}/generated/StaticPackages.cpp)
        target_link_libraries(me_static_packages PUBLIC me_core ${_targets})
    endif()
    # whole libraries: C# calls a package's C functions by name ([DllImport("me.audio")]), nothing in C++ does
    get_property(_targets GLOBAL PROPERTY ME_PACKAGE_TARGETS)
    foreach(t IN LISTS _targets)
        target_link_options(${target} PRIVATE "SHELL:-Wl,--whole-archive $<TARGET_FILE:${t}> -Wl,--no-whole-archive")
    endforeach()
    target_link_libraries(${target} PRIVATE me_static_packages)
endfunction()
