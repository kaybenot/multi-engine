# Package me.vegetation: plants on terrains. The rules (.vegetation files), what was painted (.vegmap files) and the
# deterministic scattering every process shares, plants made in cells near whoever asks. Builds with graphics also draw
# them: render/ gives the Universal Render Pipeline the plants near the camera. docs/design/vegetation.md
# Plants a game places itself, without the engine's terrain: src/PlacedPlants.cpp, docs/design/vegetation-without-terrain.md
me_add_package(
    TARGET me_vegetation
    SOURCES src/VegetationSet.cpp src/VegetationMap.cpp src/Scatter.cpp src/VegetationStore.cpp src/PlacedPlants.cpp src/VegetationComponents.cpp src/VegetationBake.cpp src/VegetationColliders.cpp src/VegetationExports.cpp src/VegetationPackage.cpp
    RUNTIME_FACTORY createVegetationPackage
    EDITOR_TARGET me_vegetation_editor
    EDITOR_SOURCES editor/VegetationEditor.cpp editor/VegetationInspector.cpp
    EDITOR_FACTORY createVegetationEditor)
me_add_package_rendering(
    TARGET me_vegetation
    DEFINE ME_VEGETATION_RENDERING
    SOURCES render/VegetationItems.cpp render/GrassRenderer.cpp render/ImpostorRenderer.cpp render/PlantBuffers.cpp
    SHADERS grass:vsGrass:vertex grass:psGrass:fragment grass:psGrassPrepass:fragment
            impostor:vsImpostor:vertex impostor:psImpostor:fragment impostor:psImpostorPrepass:fragment impostor:psImpostorShadow:fragment
            impostorpack:vsPicture:vertex impostorpack:psPack:fragment impostorpack:psShrink:fragment)

if(ME_BUILD_TESTS)
    add_executable(vegetation_tests tests/VegetationTests.cpp)
    target_link_libraries(vegetation_tests PRIVATE me_vegetation)
    me_warnings(vegetation_tests)
    add_test(NAME vegetation_tests COMMAND vegetation_tests)
    # trunks in a physics world and in navigation meshes
    add_executable(vegetation_physics_tests tests/VegetationPhysicsTests.cpp)
    target_link_libraries(vegetation_physics_tests PRIVATE me_vegetation me_physics me_navigation)
    me_warnings(vegetation_physics_tests)
    add_test(NAME vegetation_physics_tests COMMAND vegetation_physics_tests)
endif()
