# Package me.vfx: visual effects (VFX Graph). The runtime library holds the VisualEffect
# component (every process: the server replicates it), the compiled effect format, the CPU
# half of spawning and what C# asks of effects at run time. The Universal Render Pipeline
# simulates and draws them on the GPU (packages/me.render.universal/src/Vfx.cpp); render/ is the
# renderer extension "me.vfx" that hands it the effects and this package's functions. The editor
# library is the VFX Graph window: graphs, their blocks and operators, compilation to Slang.
# The compiled effect format and the CPU half of spawning (data only, no state): linked statically by
# this package and by the Universal Render Pipeline, which simulates the particles without linking
# the package (a project can turn visual effects off).
add_library(me_vfx_effect STATIC src/VfxEffect.cpp)
target_include_directories(me_vfx_effect PUBLIC include)
target_link_libraries(me_vfx_effect PUBLIC me_rendering)
set_target_properties(me_vfx_effect PROPERTIES POSITION_INDEPENDENT_CODE ON)
me_warnings(me_vfx_effect)

me_add_package(
    TARGET me_vfx
    SOURCES src/VfxComponents.cpp src/VfxRuntime.cpp src/VfxExports.cpp src/VfxPackage.cpp
    LINK me_vfx_effect  # public: users of the package get the format too (stateless code, a copy per library)
    RUNTIME_FACTORY createVfxPackage
    EDITOR_TARGET me_vfx_editor
    EDITOR_SOURCES
        editor/VfxCompiler.cpp
        editor/VfxPreview.cpp
        editor/VfxGraphEditor.cpp
        editor/VfxGraphCanvas.cpp
        editor/VfxGraphWidgets.cpp
        editor/VfxEditorModule.cpp
    EDITOR_LINK me_vfx_graph_core
    EDITOR_FACTORY createVfxEditor)
me_add_package_rendering(TARGET me_vfx DEFINE ME_VFX_RENDERING SOURCES render/VfxExtension.cpp)

if(ME_BUILD_TESTS)
    add_executable(vfx_tests tests/VfxTests.cpp)
    target_link_libraries(vfx_tests PRIVATE me_vfx)
    me_warnings(vfx_tests)
    add_test(NAME vfx_tests COMMAND vfx_tests)
endif()

if(NOT TARGET me_vfx_editor)
    return()
endif()

# Graph model, blocks and operators, code generation: no UI (the tests use it too). Node graphs
# and every Shader Graph node come from the Shader Graph's core library (me_shadergraph_core).
add_library(me_vfx_graph_core STATIC
    editor/VfxNodes.cpp
    editor/VfxGraph.cpp
    editor/VfxCodeGen.cpp)
target_include_directories(me_vfx_graph_core PUBLIC editor)
target_link_libraries(me_vfx_graph_core PUBLIC me_vfx me_shadergraph_core)
me_warnings(me_vfx_graph_core)
target_compile_definitions(me_vfx_editor PRIVATE
    ME_SLANGC="${ME_SLANGC}"
    ME_SHADER_LIB_DIR="${ME_SHADER_LIB_DIR}"
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")

if(ME_BUILD_TESTS)
    # every template, block and operator through code generation and slangc
    add_executable(vfx_graph_tests tests/VfxGraphTests.cpp)
    target_link_libraries(vfx_graph_tests PRIVATE me_vfx_graph_core)
    me_warnings(vfx_graph_tests)
    add_test(NAME vfx_graph_tests COMMAND vfx_graph_tests ${ME_SLANGC} ${ME_SHADER_LIB_DIR} ${CMAKE_BINARY_DIR}/vfx_graph_tests)
endif()
