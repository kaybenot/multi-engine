# Package me.livelight: light from the surroundings, reflections and the sun's shadows found with rays every frame, on graphics
# cards with ray tracing units (docs/design/live-light.md). A renderer extension: only builds with graphics have it.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_livelight
    SOURCES src/LiveLightPackage.cpp
    RUNTIME_FACTORY createLiveLightPackage)
me_add_package_rendering(
    TARGET me_livelight
    DEFINE ME_LIVELIGHT_RENDERING
    SOURCES render/LiveGround.cpp render/LiveScene.cpp render/LiveLight.cpp
    SHADERS
        livelight:csLiveSweep:compute
        livelight:csLiveArguments:compute
        livelight:csLiveUpdate:compute:full
        livelight:csLiveTrace:compute:full
        livelight:csLiveReflect:compute:full
        livelight:csLiveSun:compute:full)

# Rooms, doors, thin walls and mirrors, measured in the picture. Without a graphics card that traces rays: skipped.
# Not in Web builds: a browser traces no rays, and the graph compiler (me_shadergraph_core) is not built there.
if(ME_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_executable(livelight_tests tests/LiveLightTests.cpp)
    target_include_directories(livelight_tests PRIVATE render ${PROJECT_SOURCE_DIR}/editor/src)  # StandardLitGraph.h
    # me_shadergraph_core: a mirror, made and compiled by the test
    target_link_libraries(livelight_tests PRIVATE me_livelight me_render me_raytracing me_shadergraph_core)
    target_compile_definitions(livelight_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}" ME_TEST_SLANGC="${ME_SLANGC}" ME_TEST_SHADER_LIB="${ME_SHADER_LIB_DIR}"
                                                       ME_TEST_GRAPH_COMPILER="${PROJECT_SOURCE_DIR}/packages/me.render.universal/tests/compile_graph.inl")
    add_dependencies(livelight_tests me_shaders)
    me_warnings(livelight_tests)
    add_test(NAME livelight_tests COMMAND livelight_tests)
endif()
