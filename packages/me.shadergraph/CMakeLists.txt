# Package me.shadergraph (editor only): node-based shaders, materials, texture import. Games
# load what it produces (Library/Imported/<id>.shader / .tex) through the renderer; they never
# contain it.
if(NOT TARGET MultiEngine::editor)
    return()
endif()

# graph model, node library and code generation: no UI (the tests use it too)
add_library(me_shadergraph_core STATIC
    editor/Graph.cpp
    editor/NodeLibrary.cpp
    editor/CodeGen.cpp
    editor/CustomNodes.cpp
    editor/Subgraph.cpp
    editor/NodesInput.cpp
    editor/NodesMath.cpp
    editor/NodesArtistic.cpp
    editor/NodesProcedural.cpp
    editor/NodesLayers.cpp
    editor/LayeredLit.cpp
    editor/NodesUtility.cpp)
target_include_directories(me_shadergraph_core PUBLIC editor)
target_link_libraries(me_shadergraph_core PUBLIC me_core me_rendering me_editor)
me_warnings(me_shadergraph_core)

me_add_package(
    EDITOR_TARGET me_shadergraph_editor
    EDITOR_SOURCES
        editor/Compiler.cpp
        editor/TextureImporter.cpp
        editor/Preview.cpp
        editor/GraphEditor.cpp
        editor/ShaderGraphModule.cpp
        editor/ShaderGraphTools.cpp
    EDITOR_LINK me_shadergraph_core me_texture_compression
    EDITOR_FACTORY createShaderGraphEditor)
# stb_image ships with assimp (contrib/stb)
target_include_directories(me_shadergraph_editor PRIVATE ${assimp_SOURCE_DIR}/contrib/stb)
target_compile_definitions(me_shadergraph_editor PRIVATE
    ME_SLANGC="${ME_SLANGC}"
    ME_SHADER_LIB_DIR="${ME_SHADER_LIB_DIR}"
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")

if(ME_BUILD_TESTS)
    # every node through code generation and slangc
    add_executable(shadergraph_tests tests/ShaderGraphTests.cpp)
    target_link_libraries(shadergraph_tests PRIVATE me_shadergraph_core)
    target_include_directories(shadergraph_tests PRIVATE ${PROJECT_SOURCE_DIR}/editor/src)  # SurfaceGraphs.h
    me_warnings(shadergraph_tests)
    add_test(NAME shadergraph_tests COMMAND shadergraph_tests ${ME_SLANGC} ${ME_SHADER_LIB_DIR} ${CMAKE_BINARY_DIR}/shadergraph_tests)
endif()
