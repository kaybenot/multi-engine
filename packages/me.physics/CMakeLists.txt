# Package me.physics: Jolt Physics behind the PhysicsWorld interface, the physics components,
# client prediction support; collider tools in the editor.
me_add_package(
    TARGET me_physics
    SOURCES src/JoltPhysicsWorld.cpp src/PhysicsSettings.cpp src/PhysicsPackage.cpp src/PhysicsExports.cpp
        src/SplineCurve.cpp src/PathJoint.cpp
    PRIVATE_LINK Jolt
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_TARGET me_physics_editor
    EDITOR_SOURCES editor/PhysicsEditor.cpp editor/SplineEditor.cpp
    EDITOR_FACTORY createPhysicsEditor)

if(ME_BUILD_TESTS)
    add_executable(path_joint_tests tests/PathJointTests.cpp)
    target_link_libraries(path_joint_tests PRIVATE me_physics me_netcode me_core)
    me_warnings(path_joint_tests)
    add_test(NAME path_joint_tests COMMAND path_joint_tests)
endif()
