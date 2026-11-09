# Shader Graph (editor only): node-based shaders, materials, texture import. Games load what it
# produces (Library/Imported/<id>.shader / .tex) through the renderer; they never contain it.
set(editor_part "")
if(TARGET me_editor_api)
    # graph model, node library and code generation: no UI (the tests use it too)
    add_library(me_shadergraph_core STATIC
        editor/Graph.cpp
        editor/NodeLibrary.cpp
        editor/CodeGen.cpp
        editor/CustomNodes.cpp
        editor/NodesInput.cpp
        editor/NodesMath.cpp
        editor/NodesArtistic.cpp
        editor/NodesProcedural.cpp
        editor/NodesUtility.cpp)
    target_include_directories(me_shadergraph_core PUBLIC editor)
    target_link_libraries(me_shadergraph_core PUBLIC me_engine)
    me_warnings(me_shadergraph_core)

    add_library(me_shadergraph_editor STATIC
        editor/Compiler.cpp
        editor/TextureImporter.cpp
        editor/Preview.cpp
        editor/GraphEditor.cpp
        editor/ShaderGraphModule.cpp)
    # stb_image ships with assimp (contrib/stb)
    target_include_directories(me_shadergraph_editor PRIVATE ${assimp_SOURCE_DIR}/contrib/stb)
    target_link_libraries(me_shadergraph_editor PRIVATE me_editor_api me_shadergraph_core)
    target_compile_definitions(me_shadergraph_editor PRIVATE
        ME_SLANGC="${ME_SLANGC}"
        ME_SHADER_LIB_DIR="${ME_SHADER_LIB_DIR}"
        ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    me_warnings(me_shadergraph_editor)
    set(editor_part EDITOR_TARGET me_shadergraph_editor EDITOR_FACTORY createShaderGraphEditorModule)

    if(ME_BUILD_TESTS)
        # every node through code generation and slangc
        add_executable(shadergraph_tests tests/ShaderGraphTests.cpp)
        target_link_libraries(shadergraph_tests PRIVATE me_shadergraph_core)
        me_warnings(shadergraph_tests)
        add_test(NAME shadergraph_tests COMMAND shadergraph_tests ${ME_SLANGC} ${ME_SHADER_LIB_DIR} ${CMAKE_BINARY_DIR}/shadergraph_tests)
    endif()
endif()
me_register_module(${editor_part})
