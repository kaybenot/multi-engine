# Package me.terrain: heightmap terrains as components (data in .terrain files, materials in
# .terrainmat files), the non-destructive Terrain Volumes, brushes and erosion, height / surface
# queries every process shares (server, clients, editor) and C# exports. The Universal Render
# Pipeline draws terrains (packages/me.render.universal/src/Terrain.cpp); me.physics makes their
# height field colliders (Library/Imported/<id>.hcol, written by the editor).
me_add_package(
    TARGET me_terrain
    SOURCES src/TerrainData.cpp src/TerrainMaterial.cpp src/TerrainVolumes.cpp src/TerrainBrushes.cpp src/TerrainErosion.cpp src/TerrainStore.cpp
            src/TerrainComponents.cpp src/TerrainExports.cpp src/TerrainPackage.cpp
    RUNTIME_FACTORY createTerrainPackage
    EDITOR_TARGET me_terrain_editor
    EDITOR_SOURCES editor/TerrainEditor.cpp editor/TerrainInspector.cpp editor/TerrainScene.cpp
    EDITOR_FACTORY createTerrainEditor)

if(ME_BUILD_TESTS)
    add_executable(terrain_tests tests/TerrainTests.cpp)
    target_link_libraries(terrain_tests PRIVATE me_terrain)
    me_warnings(terrain_tests)
    add_test(NAME terrain_tests COMMAND terrain_tests)
endif()
