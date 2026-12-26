# Package me.raytracing: rays through a scene on the GPU and a path tracer on top (docs/design/ray-tracing.md).
# What it needs from the engine is the graphics API alone; the renderer does not know about it.
# Only the game client and the editor have it - the dedicated server has no GPU to trace with.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_raytracing
    SOURCES src/WideBvh.cpp src/RaySceneData.cpp src/RayTracer.cpp src/DistanceTracer.cpp src/RayTracingPackage.cpp
    RUNTIME_FACTORY createRayTracingPackage)

# the same path tracer twice: walking the scene's own tree (every GPU), and with ray queries
me_add_shaders(me_raytracing_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders
    pathtrace:csPathTrace:compute
    pathtrace:csPathTraceWide:compute
    pathtrace:csLightVisibility:compute
    pathtracehw:csPathTrace:compute:full
    pathtracehw:csPathTraceWide:compute:full
    pathtracehw:csLightVisibility:compute:full
    probedistance:csProbeDistance:compute
    probedistancehw:csProbeDistance:compute:full)
add_dependencies(me_raytracing me_raytracing_shaders)

# Trees and scene data without a GPU; with one, light in rooms whose answer is known, both ways of tracing rays.
if(ME_BUILD_TESTS)
    add_executable(raytracing_tests tests/RayTests.cpp)
    target_link_libraries(raytracing_tests PRIVATE me_raytracing)
    target_compile_definitions(raytracing_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    # --rhi=webgpu: the WebGPU backend when it is built
    if(TARGET me_graphics_webgpu)
        target_link_libraries(raytracing_tests PRIVATE me_graphics_webgpu)
        target_compile_definitions(raytracing_tests PRIVATE ME_WEBGPU_BACKEND)
    endif()
    me_warnings(raytracing_tests)
    add_test(NAME raytracing_tests COMMAND raytracing_tests)
endif()
