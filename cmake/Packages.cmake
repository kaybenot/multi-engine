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
# be missing at run time).
#
# The same function works inside the engine and in the SDK (find_package(MultiEngine)), so a
# package builds the same way in both: in the engine every library has an alias with the SDK's
# name (MultiEngine::core, MultiEngine::me.netcode, MultiEngine::editor, ...).

# Shared library defaults: everything exported (see core/include/me/core/Export.h), output next
# to the executables, found there at run time on Linux too.
function(me_shared_library target)
    set_target_properties(${target} PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        RUNTIME_OUTPUT_DIRECTORY ${ME_BIN_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${ME_BIN_DIR}
        ARCHIVE_OUTPUT_DIRECTORY ${ME_LIB_DIR}
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN")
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

# Reads the parts of a package.json CMake needs: id, dependencies, optional dependencies,
# native libraries. Sets <prefix>_ID, <prefix>_DEPS, <prefix>_OPTIONAL_DEPS, <prefix>_NATIVE.
function(me_read_package_json file prefix)
    file(READ ${file} manifest)
    string(JSON id ERROR_VARIABLE err GET "${manifest}" id)
    if(err)
        message(FATAL_ERROR "${file}: ${err}")
    endif()
    set(deps "")
    set(optional "")
    foreach(kind dependencies optionalDependencies)
        string(JSON type ERROR_VARIABLE err TYPE "${manifest}" ${kind})
        if(NOT err AND type STREQUAL "OBJECT")
            string(JSON n LENGTH "${manifest}" ${kind})
            if(n GREATER 0)
                math(EXPR last "${n} - 1")
                foreach(i RANGE ${last})
                    string(JSON dep MEMBER "${manifest}" ${kind} ${i})
                    if(kind STREQUAL "dependencies")
                        list(APPEND deps ${dep})
                    else()
                        list(APPEND optional ${dep})
                    endif()
                endforeach()
            endif()
        endif()
    endforeach()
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
    set(${prefix}_NATIVE "${native}" PARENT_SCOPE)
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
        me_write_generated(${gen}/PackageEntry.cpp
"// Generated from package.json by me_add_package() - do not edit.
#include \"me/packages/Package.h\"
${decl}
extern \"C\" ME_EXPORT const me::PackageEntry* mePackageEntry() {
    static const me::PackageEntry entry{me::kPackageAbiVersion, \"${id}\", me::kEngineVersion, ${factory}};
    return &entry;
}
")
        add_library(${P_TARGET} SHARED ${P_SOURCES} ${gen}/PackageEntry.cpp)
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
    if(P_EDITOR_TARGET)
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
        if(P_EDITOR_LINK)
            target_link_libraries(${P_EDITOR_TARGET} PRIVATE ${P_EDITOR_LINK})
        endif()
        if(COMMAND me_warnings)
            me_warnings(${P_EDITOR_TARGET})
        endif()
        set_property(GLOBAL APPEND PROPERTY ME_PACKAGE_TARGETS ${P_EDITOR_TARGET})
    elseif("editor" IN_LIST PKG_NATIVE AND TARGET MultiEngine::editor)
        message(FATAL_ERROR "${manifest_file}: \"native\" lists \"editor\" but me_add_package() has no EDITOR_TARGET")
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
