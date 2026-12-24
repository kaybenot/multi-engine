# Package me.navigation: navigation meshes (Recast / Detour, cmake/DependenciesCore.cmake, compiled
# into this library only), their bake, the navigation system of map instances (agents), C# exports;
# the editor's Navigation window, scene overlay and tools.
me_add_package(
    TARGET me_navigation
    SOURCES
        src/NavigationComponents.cpp
        src/NavigationSettings.cpp
        src/NavMeshBuild.cpp
        src/NavMeshFiles.cpp
        src/NavMesh.cpp
        src/NavMeshStreamer.cpp
        src/NavHierarchy.cpp
        src/NavQuery.cpp
        src/NavWalkable.cpp
        src/NavCorridor.cpp
        src/NavCarving.cpp
        src/NavLive.cpp
        src/NavAvoidance.cpp
        src/NavigationSystem.cpp
        src/NavigationClient.cpp
        src/NavigationExports.cpp
        src/NavigationPackage.cpp
    PRIVATE_LINK me_recast
    RUNTIME_FACTORY createNavigationPackage
    EDITOR_TARGET me_navigation_editor
    EDITOR_SOURCES editor/NavigationEditor.cpp
    EDITOR_FACTORY createNavigationEditor)

# Detour lays a tile's data out in steps of 4 bytes and keeps 64-bit references in it (dtLink), so its links are not
# aligned to 8 bytes. These files walk them the way Detour does; the processors the engine runs on read them fine.
if(ME_SANITIZE STREQUAL "address")
    set_source_files_properties(src/NavHierarchy.cpp src/NavWalkable.cpp src/NavigationSystem.cpp PROPERTIES COMPILE_OPTIONS -fno-sanitize=alignment)
endif()

if(ME_BUILD_TESTS)
    add_executable(navigation_tests tests/NavigationTests.cpp tests/TestScenes.cpp)
    target_link_libraries(navigation_tests PRIVATE me_navigation me_recast me_physics $<$<PLATFORM_ID:Windows>:dbghelp>)
    me_warnings(navigation_tests)
    add_test(NAME navigation_tests COMMAND navigation_tests)
    # meshes made while playing, on terrain that is generated and dug up
    if(TARGET me_terrain)
        add_executable(live_ground_tests tests/LiveGroundTests.cpp)
        target_link_libraries(live_ground_tests PRIVATE me_navigation me_recast me_terrain me_physics)
        me_warnings(live_ground_tests)
        add_test(NAME live_ground_tests COMMAND live_ground_tests)
    endif()
endif()

# The benchmark (docs/design/navigation-benchmark.md): not part of build.bat test (minutes in Release).
if(ME_BUILD_TESTS)
    add_executable(navigation_bench tests/NavigationBench.cpp tests/TestScenes.cpp)
    target_link_libraries(navigation_bench PRIVATE me_navigation me_recast)
    me_warnings(navigation_bench)
endif()
