# Package me.physics: Jolt Physics behind the PhysicsWorld interface, the physics components,
# client prediction support; collider tools in the editor.
me_add_package(
    TARGET me_physics
    SOURCES src/JoltPhysicsWorld.cpp src/ColliderShapes.cpp src/BodySettings.cpp src/ContactRules.cpp src/GroundSeams.cpp src/ShapeQueries.cpp src/SoftBodySimulation.cpp src/TerrainBodies.cpp src/PlacedBodies.cpp src/PhysicsSettings.cpp src/PhysicsPackage.cpp src/PhysicsExports.cpp
        src/PathJoint.cpp
        src/Vehicles.cpp src/VehicleComponents.cpp src/VehicleNet.cpp
    PRIVATE_LINK Jolt
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_TARGET me_physics_editor
    EDITOR_SOURCES editor/PhysicsEditor.cpp editor/ColliderEditor.cpp editor/PathJointEditor.cpp editor/VehicleEditor.cpp
    EDITOR_FACTORY createPhysicsEditor)

if(ME_BUILD_TESTS)
    # Bodies, surfaces, contacts and queries in a physics world of their own (joints, characters, zones and layers: engine_tests);
    # joints on a path, on a server and its clients
    add_executable(physics_tests tests/PhysicsTests.cpp)
    target_link_libraries(physics_tests PRIVATE me_core me_physics)
    me_warnings(physics_tests)
    if(ME_PLATFORM_WEB)
        me_web_node_executable(physics_tests)  # (its add_test: tests/CMakeLists.txt)
    else()
        add_test(NAME physics_tests COMMAND physics_tests)
    endif()
    # A world of terrains whose collision is in memory only where it is needed
    if(NOT ME_PLATFORM_WEB)
        add_executable(terrain_bodies_tests tests/TerrainBodiesTests.cpp)
        target_link_libraries(terrain_bodies_tests PRIVATE me_core me_physics)
        me_warnings(terrain_bodies_tests)
        add_test(NAME terrain_bodies_tests COMMAND terrain_bodies_tests)
        set_tests_properties(terrain_bodies_tests PROPERTIES RUN_SERIAL ON)  # it measures the time of a step
        # Collision shapes made in the background, and what a tick waits for
        add_executable(collider_loading_tests tests/ColliderLoadingTests.cpp)
        target_link_libraries(collider_loading_tests PRIVATE me_core me_physics)
        me_warnings(collider_loading_tests)
        add_test(NAME collider_loading_tests COMMAND collider_loading_tests)
        # Pieces of ground side by side: nothing bumps into their seams
        add_executable(ground_seam_tests tests/GroundSeamTests.cpp)
        target_link_libraries(ground_seam_tests PRIVATE me_core me_physics)
        me_warnings(ground_seam_tests)
        add_test(NAME ground_seam_tests COMMAND ground_seam_tests)
    endif()
    add_executable(path_joint_tests tests/PathJointTests.cpp)
    target_link_libraries(path_joint_tests PRIVATE me_physics me_netcode me_core)
    me_warnings(path_joint_tests)
    if(ME_PLATFORM_WEB)
        me_web_node_executable(path_joint_tests)
    else()
        add_test(NAME path_joint_tests COMMAND path_joint_tests)
    endif()
endif()
if(ME_BUILD_TESTS AND NOT ME_PLATFORM_WEB)
    add_executable(vehicle_tests tests/VehicleTests.cpp)
    target_include_directories(vehicle_tests PRIVATE src)
    # the package's own sources: the tests look into parts that it does not export
    target_link_libraries(vehicle_tests PRIVATE me_core me_netcode me_physics)
    target_compile_definitions(vehicle_tests PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
    me_link_packages(vehicle_tests)
    me_warnings(vehicle_tests)
    add_test(NAME vehicle_tests COMMAND vehicle_tests)
endif()
