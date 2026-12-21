# Package me.vfx: visual effects (VFX Graph). The runtime library holds the VisualEffect
# component (every process: the server replicates it) and what C# asks of effects at run time.
# render/ is the renderer extension "me.vfx" (builds with graphics only): it simulates and draws
# the particles on the GPU inside the Universal Render Pipeline's frame (render/Vfx.cpp), through
# the hooks of me/render/RendererExtension.h; the renderer itself has no particle code. Its shaders
# are here too: the kernels around every particle system (shaders/vfx.slang) and the VFX shader
# library (shaders/lib/me_vfx*.slang) that the kernels and every compiled effect include; it builds
# on the renderer's library (ME_SHADER_LIB_DIR), never the other way round. The editor
# library is the VFX Graph window: graphs, their blocks and operators, compilation to Slang.
# The compiled effect format and the CPU half of spawning are in package me.rendering
# (me/rendering/VfxEffect.h): a format of a rendering asset, like a mesh or a material.
me_add_package(
    TARGET me_vfx
    SOURCES src/VfxComponents.cpp src/VfxRuntime.cpp src/VfxExports.cpp src/VfxPackage.cpp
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
me_add_package_rendering(
    TARGET me_vfx
    DEFINE ME_VFX_RENDERING
    SOURCES render/VfxExtension.cpp render/Vfx.cpp
    SHADERS vfx:csReset:compute vfx:csBegin:compute vfx:csEventArgs:compute vfx:csFinalize:compute
            vfx:csSortKeys:compute vfx:csBitonicStep:compute vfx:csLightBin:compute)
# the VFX shader library: the VFX Graph's compiler (and its test) put it on slangc's include path
# next to the renderer's library
set(ME_VFX_SHADER_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders/lib)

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
    ME_VFX_SHADER_LIB_DIR="${ME_VFX_SHADER_LIB_DIR}"
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")

if(ME_BUILD_TESTS)
    # every template, block and operator through code generation and slangc
    add_executable(vfx_graph_tests tests/VfxGraphTests.cpp)
    target_link_libraries(vfx_graph_tests PRIVATE me_vfx_graph_core)
    me_warnings(vfx_graph_tests)
    add_test(NAME vfx_graph_tests COMMAND vfx_graph_tests ${ME_SLANGC} ${ME_SHADER_LIB_DIR} ${CMAKE_BINARY_DIR}/vfx_graph_tests ${ME_VFX_SHADER_LIB_DIR})
endif()
