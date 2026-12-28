# Package me.livelight: light from the surroundings found with rays every frame: live light (from the pixels, with reflections and
# the sun's shadows; graphics cards with ray tracing units, docs/design/live-light.md) and the surface cache (from patches of the
# surfaces in view; every card of the Full tier, docs/design/surface-cache-gi.md). A renderer extension: only builds with graphics
# have it.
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
    SOURCES render/LiveCarriers.cpp render/LiveGround.cpp render/LiveScene.cpp render/LiveTree.cpp render/LiveLight.cpp
    SHADERS
        livelight:csLiveSweep:compute
        livelight:csLiveArguments:compute
        livelight:csLiveUpdate:compute:full
        livelight:csLiveTrace:compute:full
        livelight:csLiveReflect:compute:full
        livelight:csLiveSun:compute:full
        livememory:csLiveMemory:compute:full
        livememorytree:csLiveMemory:compute:full
        surfacecache:csPatchSweep:compute:full
        surfacecache:csPatchArguments:compute:full
        surfacecache:csPatchAsk:compute:full
        surfacecache:csPatchPlan:compute:full
        surfacecache:csPatchStart:compute:full
        surfacecache:csPatchShoot:compute:full
        surfacecache:csPatchUpdate:compute:full
        surfacecache:csPatchFilter:compute:full
        surfacecache:csPatchGather:compute:full
        surfacecache:csPatchReflect:compute:full
        surfacecachetree:csPatchSweep:compute:full
        surfacecachetree:csPatchArguments:compute:full
        surfacecachetree:csPatchAsk:compute:full
        surfacecachetree:csPatchPlan:compute:full
        surfacecachetree:csPatchStart:compute:full
        surfacecachetree:csPatchShoot:compute:full
        surfacecachetree:csPatchUpdate:compute:full
        surfacecachetree:csPatchFilter:compute:full
        surfacecachetree:csPatchGather:compute:full)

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
    add_test(NAME surface_cache_tests COMMAND livelight_tests --surface-cache)
    add_test(NAME surface_cache_tree_tests COMMAND livelight_tests --tree)
    add_test(NAME screen_space_cabin_tests COMMAND livelight_tests --screen-space --only cabin)

    # Every kind of global illumination while the camera moves (docs/design/gi-in-motion.md): run by hand, minutes on a CPU driver.
    add_executable(gi_motion tests/GiMotion.cpp)
    target_include_directories(gi_motion PRIVATE render ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src)
    target_link_libraries(gi_motion PRIVATE me_livelight me_render me_render_deferred me_raytracing)
    target_compile_definitions(gi_motion PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    add_dependencies(gi_motion me_shaders)
    me_warnings(gi_motion)
endif()
