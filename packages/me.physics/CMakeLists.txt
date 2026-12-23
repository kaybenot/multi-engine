# Package me.physics: Jolt Physics behind the PhysicsWorld interface, the physics components,
# client prediction support; collider tools in the editor.
me_add_package(
    TARGET me_physics
    SOURCES src/JoltPhysicsWorld.cpp src/ColliderShapes.cpp src/PhysicsSettings.cpp src/PhysicsPackage.cpp src/PhysicsExports.cpp
    PRIVATE_LINK Jolt
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_TARGET me_physics_editor
    EDITOR_SOURCES editor/PhysicsEditor.cpp editor/ColliderEditor.cpp
    EDITOR_FACTORY createPhysicsEditor)
