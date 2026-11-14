# Package me.water: water surfaces (ocean, lake, river) as components, the deterministic wave
# simulation every process shares (height queries on the server, buoyancy), C# exports. Builds with
# graphics also draw them: render/ is the renderer extension "me.water" of the Universal Render
# Pipeline (with shaders/water.slang, waterfft.slang).
me_add_package(
    TARGET me_water
    SOURCES src/WaterComponents.cpp src/WaterSimulation.cpp src/WaterExports.cpp src/WaterPackage.cpp
    RUNTIME_FACTORY createWaterPackage
    EDITOR_TARGET me_water_editor
    EDITOR_SOURCES editor/WaterEditor.cpp
    EDITOR_FACTORY createWaterEditor)
me_add_package_rendering(
    TARGET me_water
    DEFINE ME_WATER_RENDERING
    SOURCES render/WaterRenderer.cpp render/WaterExtension.cpp
    SHADERS waterfft:csWaterRows:compute waterfft:csWaterColumns:compute waterfft:csWaterNormals:compute
            water:vsWater:vertex water:psWater:fragment water:vsUnderwater:vertex water:psUnderwater:fragment)

if(ME_BUILD_TESTS)
    add_executable(water_tests tests/WaterTests.cpp)
    target_link_libraries(water_tests PRIVATE me_water)
    me_warnings(water_tests)
    add_test(NAME water_tests COMMAND water_tests)
endif()
