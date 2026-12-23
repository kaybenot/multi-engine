# Package me.physics: Jolt Physics behind the PhysicsWorld interface, the physics components,
# client prediction support; collider tools in the editor.
me_add_package(
    TARGET me_physics
    SOURCES src/JoltPhysicsWorld.cpp src/PhysicsSettings.cpp src/PhysicsPackage.cpp src/PhysicsExports.cpp
            src/Vehicles.cpp src/VehicleComponents.cpp src/VehicleNet.cpp
    PRIVATE_LINK Jolt
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_TARGET me_physics_editor
    EDITOR_SOURCES editor/PhysicsEditor.cpp editor/VehicleEditor.cpp
    EDITOR_FACTORY createPhysicsEditor)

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
