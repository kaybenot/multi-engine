# Package me.water: water surfaces (ocean, lake, river) as components, the deterministic wave
# simulation every process shares (height queries on the server, buoyancy), C# exports. The
# Universal Render Pipeline draws them (packages/me.render.universal/src/Water.cpp).
me_add_package(
    TARGET me_water
    SOURCES src/WaterComponents.cpp src/WaterSimulation.cpp src/WaterExports.cpp src/WaterPackage.cpp
    RUNTIME_FACTORY createWaterPackage
    EDITOR_TARGET me_water_editor
    EDITOR_SOURCES editor/WaterEditor.cpp
    EDITOR_FACTORY createWaterEditor)

if(ME_BUILD_TESTS)
    add_executable(water_tests tests/WaterTests.cpp)
    target_link_libraries(water_tests PRIVATE me_water)
    me_warnings(water_tests)
    add_test(NAME water_tests COMMAND water_tests)
endif()
