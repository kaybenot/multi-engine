# Package me.terrain: heightmap terrains as components (data in .terrain files, materials in
# .terrainmat files), the non-destructive Terrain Volumes, brushes and erosion, height / surface
# queries every process shares (server, clients, editor) and C# exports. Builds with graphics also
# draw them: render/ is the renderer extension "me.terrain" of the Universal Render Pipeline (with
# shaders/terrain.slang). me.physics makes their height field colliders (Library/Imported/<id>.hcol,
# written by the editor).

# Heightmap files (RAW, PNG): editor only - the terrain editor and terrain generators link it, games
# never do. PNG decoding comes from stb_image (shipped with assimp).
if(NOT ME_PLATFORM_WEB)  # (the web build has no editor and no assimp)
    add_library(me_terrain_heightmap STATIC src/TerrainHeightmap.cpp)
    target_include_directories(me_terrain_heightmap PUBLIC include PRIVATE ${assimp_SOURCE_DIR}/contrib/stb)
    set_target_properties(me_terrain_heightmap PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_terrain_heightmap)
endif()

me_add_package(
    TARGET me_terrain
    SOURCES src/TerrainData.cpp src/TerrainMaterial.cpp src/TerrainVolumes.cpp src/TerrainBrushes.cpp src/TerrainErosion.cpp src/TerrainStore.cpp
            src/TerrainComponents.cpp src/TerrainGenerators.cpp src/GeneratedTerrain.cpp src/TerrainWorldSystem.cpp src/LiveTerrains.cpp
            src/TerrainChanges.cpp src/TerrainBake.cpp src/TerrainExports.cpp src/TerrainPackage.cpp
    RUNTIME_FACTORY createTerrainPackage
    EDITOR_TARGET me_terrain_editor
    EDITOR_SOURCES editor/TerrainEditor.cpp editor/TerrainInspector.cpp editor/TerrainScene.cpp editor/TerrainGenerators.cpp
    EDITOR_LINK me_terrain_heightmap
    EDITOR_FACTORY createTerrainEditor)
me_add_package_rendering(
    TARGET me_terrain
    DEFINE ME_TERRAIN_RENDERING
    SOURCES render/TerrainRenderer.cpp render/TerrainExtension.cpp
    SHADERS terrain:vsTerrain:vertex terrain:psTerrain:fragment terrain:psTerrainPrepass:fragment terrain:psTerrainShadow:fragment)

if(ME_BUILD_TESTS AND TARGET me_terrain_heightmap)
    add_executable(terrain_tests tests/TerrainTests.cpp tests/GeneratedTerrainTests.cpp)
    target_link_libraries(terrain_tests PRIVATE me_terrain me_terrain_heightmap)
    me_warnings(terrain_tests)
    add_test(NAME terrain_tests COMMAND terrain_tests)
endif()
