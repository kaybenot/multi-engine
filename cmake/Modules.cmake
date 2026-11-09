# Engine modules (modules/<folder>/, see engine/include/me/modules/Module.h).
#
# Every folder in modules/ with a module.json and a CMakeLists.txt is a module. Its
# CMakeLists.txt builds whatever targets it needs and then registers itself:
#
#   me_register_module(
#       RUNTIME_TARGET  <lib>        # optional: linked into every executable that runs the module
#       RUNTIME_FACTORY <function>   # optional: me::<function>() -> std::unique_ptr<me::RuntimeModule>
#       EDITOR_TARGET   <lib>        # optional: editor part, linked into the editor only
#       EDITOR_FACTORY  <function>)  # optional: me::editor::<function>() -> std::unique_ptr<me::editor::EditorModule>
#
# Identity, dependencies and contexts ("server", "client", "editor") come from module.json.
# Executables pick up the modules of their context with me_link_modules(<target> <context>):
# a list of the modules is generated and compiled into the executable, so the dedicated
# server never contains client-only modules (renderer) and only the editor has editor parts.

set_property(GLOBAL PROPERTY ME_MODULES "")

# Writes a generated file only when its content changes (no needless rebuilds).
function(me_write_generated path content)
    file(WRITE ${path}.tmp "${content}")
    configure_file(${path}.tmp ${path} COPYONLY)
endfunction()

function(me_register_module)
    cmake_parse_arguments(M "" "RUNTIME_TARGET;RUNTIME_FACTORY;EDITOR_TARGET;EDITOR_FACTORY" "" ${ARGN})
    set(manifest_file ${CMAKE_CURRENT_SOURCE_DIR}/module.json)
    if(NOT EXISTS ${manifest_file})
        message(FATAL_ERROR "me_register_module: ${CMAKE_CURRENT_SOURCE_DIR} has no module.json")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${manifest_file})
    file(READ ${manifest_file} manifest)
    string(JSON id ERROR_VARIABLE json_error GET "${manifest}" id)
    if(json_error)
        message(FATAL_ERROR "${manifest_file}: ${json_error}")
    endif()
    set(contexts "")
    string(JSON count ERROR_VARIABLE no_contexts LENGTH "${manifest}" contexts)
    if(NOT no_contexts AND count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
            string(JSON c GET "${manifest}" contexts ${i})
            list(APPEND contexts ${c})
        endforeach()
    endif()
    string(MAKE_C_IDENTIFIER "${id}" sym)
    file(RELATIVE_PATH folder ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})

    # Registration: module.json embedded as text + the runtime factory.
    set(decl "")
    set(factory "nullptr")
    if(M_RUNTIME_FACTORY)
        set(decl "namespace me { std::unique_ptr<RuntimeModule> ${M_RUNTIME_FACTORY}(); }\n")
        set(factory "&me::${M_RUNTIME_FACTORY}")
    endif()
    set(reg_source ${CMAKE_BINARY_DIR}/generated/modules/register_${sym}.cpp)
    me_write_generated(${reg_source}
"// Generated from ${folder}/module.json - do not edit.
#include \"me/modules/Module.h\"
${decl}
void meRegisterModule_${sym}(me::ModuleCatalog& catalog) {
    catalog.add(R\"__me_module__(${manifest})__me_module__\", \"${folder}\", ${factory});
}
")
    add_library(me_modreg_${sym} STATIC ${reg_source})
    target_link_libraries(me_modreg_${sym} PUBLIC me_engine)
    if(M_RUNTIME_TARGET)
        target_link_libraries(me_modreg_${sym} PUBLIC ${M_RUNTIME_TARGET})
    endif()

    set_property(GLOBAL APPEND PROPERTY ME_MODULES ${sym})
    set_property(GLOBAL PROPERTY ME_MODULE_${sym}_ID "${id}")
    set_property(GLOBAL PROPERTY ME_MODULE_${sym}_CONTEXTS "${contexts}")
    set_property(GLOBAL PROPERTY ME_MODULE_${sym}_EDITOR_TARGET "${M_EDITOR_TARGET}")
    set_property(GLOBAL PROPERTY ME_MODULE_${sym}_EDITOR_FACTORY "${M_EDITOR_FACTORY}")
    message(STATUS "Module ${id} (${folder}): ${contexts}")
endfunction()

# Compiles the list of modules for `context` (server / client / editor) into `target`.
# The editor gets every module: play mode runs a server and clients inside it.
function(me_link_modules target context)
    get_property(modules GLOBAL PROPERTY ME_MODULES)
    set(decls "")
    set(calls "")
    foreach(sym IN LISTS modules)
        get_property(contexts GLOBAL PROPERTY ME_MODULE_${sym}_CONTEXTS)
        set(include_it OFF)
        if(context STREQUAL "editor")
            set(include_it ON)
        elseif(context IN_LIST contexts)
            set(include_it ON)
        endif()
        if(include_it)
            string(APPEND decls "void meRegisterModule_${sym}(me::ModuleCatalog&);\n")
            string(APPEND calls "    meRegisterModule_${sym}(catalog);\n")
            target_link_libraries(${target} PRIVATE me_modreg_${sym})
        endif()
    endforeach()
    set(list_source ${CMAKE_BINARY_DIR}/generated/modules/${target}_modules.cpp)
    me_write_generated(${list_source}
"// Generated: modules compiled into ${target} (${context}) - do not edit.
#include \"me/modules/Module.h\"

${decls}
void me::registerBuiltinModules(me::ModuleCatalog& catalog) {
${calls}    (void)catalog;
}
")
    target_sources(${target} PRIVATE ${list_source})
endfunction()

# The editor parts of all modules (EditorModule factories), compiled into the editor.
function(me_link_editor_modules target)
    get_property(modules GLOBAL PROPERTY ME_MODULES)
    set(decls "")
    set(calls "")
    foreach(sym IN LISTS modules)
        get_property(id GLOBAL PROPERTY ME_MODULE_${sym}_ID)
        get_property(editor_target GLOBAL PROPERTY ME_MODULE_${sym}_EDITOR_TARGET)
        get_property(editor_factory GLOBAL PROPERTY ME_MODULE_${sym}_EDITOR_FACTORY)
        if(editor_target)
            target_link_libraries(${target} PRIVATE ${editor_target})
        endif()
        if(editor_factory)
            string(APPEND decls "std::unique_ptr<me::editor::EditorModule> ${editor_factory}();\n")
            string(APPEND calls "    catalog.add(\"${id}\", &me::editor::${editor_factory});\n")
        endif()
    endforeach()
    set(list_source ${CMAKE_BINARY_DIR}/generated/modules/${target}_editor_modules.cpp)
    me_write_generated(${list_source}
"// Generated: editor parts of the modules - do not edit.
#include \"me/editor/EditorModule.h\"

namespace me::editor {
${decls}
void registerEditorModules(EditorModuleCatalog& catalog) {
${calls}    (void)catalog;
}
}  // namespace me::editor
")
    target_sources(${target} PRIVATE ${list_source})
endfunction()
