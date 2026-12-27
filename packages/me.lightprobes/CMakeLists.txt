# Package me.lightprobes: light probes in volumes and placed by hand (docs/design/light-probes.md). The components are for
# every process; builds with graphics also have render/: reading .lightprobes files, giving the volumes to the renderer
# (which keeps the probes on the graphics card, me.render.universal) and baking them with the path tracer of me.raytracing.
me_add_package(
    TARGET me_lightprobes
    SOURCES src/LightProbeComponents.cpp src/LightProbePackage.cpp
    RUNTIME_FACTORY createLightProbePackage
    EDITOR_TARGET me_lightprobes_editor
    EDITOR_SOURCES editor/LightProbesEditor.cpp
    EDITOR_FACTORY createLightProbesEditor)
me_add_package_rendering(
    TARGET me_lightprobes
    DEFINE ME_LIGHTPROBES_RENDERING
    SOURCES render/ProbeFile.cpp render/ProbeBake.cpp render/ProbeField.cpp render/PlaceLight.cpp render/LightProbeExtension.cpp)
if(ME_BUILD_GRAPHICS)
    target_link_libraries(me_lightprobes PUBLIC me_raytracing me_lightbaking)
endif()

# Files, packing and what the probes know, without a GPU; with one, a house with thin walls whose light must stay in its rooms.
if(ME_BUILD_TESTS AND ME_BUILD_GRAPHICS)
    add_executable(lightprobes_tests tests/LightProbeTests.cpp)
    target_include_directories(lightprobes_tests PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src)
    target_link_libraries(lightprobes_tests PRIVATE me_lightprobes me_raytracing me_render me_render_deferred)
    target_compile_definitions(lightprobes_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    if(NOT EMSCRIPTEN)  # the graph compiler (me_shadergraph_core) is not built for browsers
        # compile_graph.inl and SurfaceGraphs.h: a material that light shines through, compiled by the test
        target_include_directories(lightprobes_tests PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.render.universal/tests ${PROJECT_SOURCE_DIR}/editor/src)
        target_link_libraries(lightprobes_tests PRIVATE me_shadergraph_core)
        target_compile_definitions(lightprobes_tests PRIVATE ME_TEST_GRAPHS ME_TEST_SLANGC="${ME_SLANGC}" ME_TEST_SHADER_LIB="${ME_SHADER_LIB_DIR}")
    endif()
    # --rhi=webgpu: the WebGPU backend when it is built (its package may come after this one)
    target_link_libraries(lightprobes_tests PRIVATE $<TARGET_NAME_IF_EXISTS:me_graphics_webgpu>)
    target_compile_definitions(lightprobes_tests PRIVATE $<$<TARGET_EXISTS:me_graphics_webgpu>:ME_WEBGPU_BACKEND>)
    me_warnings(lightprobes_tests)
    add_test(NAME lightprobes_tests COMMAND lightprobes_tests)
    # Probes worked out while the game runs, and a prefab with a bake of its own among them.
    add_executable(probefield_tests tests/ProbeFieldTests.cpp)
    target_link_libraries(probefield_tests PRIVATE me_lightprobes me_lightbaking me_raytracing me_render $<TARGET_NAME_IF_EXISTS:me_graphics_webgpu>)
    target_compile_definitions(probefield_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}" $<$<TARGET_EXISTS:me_graphics_webgpu>:ME_WEBGPU_BACKEND>)
    me_warnings(probefield_tests)
    add_test(NAME probefield_tests COMMAND probefield_tests)
endif()
