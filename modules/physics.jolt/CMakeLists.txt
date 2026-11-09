# Physics module: Jolt Physics behind the engine's PhysicsWorld interface.
add_library(me_physics STATIC src/JoltPhysicsWorld.cpp src/PhysicsModule.cpp)
target_include_directories(me_physics PUBLIC include)
target_link_libraries(me_physics PUBLIC me_engine PRIVATE Jolt)
me_warnings(me_physics)

set(editor_part "")
if(TARGET me_editor_api)  # editor part: collider tools in the inspector and the scene view
    add_library(me_physics_editor STATIC editor/PhysicsEditor.cpp)
    target_link_libraries(me_physics_editor PRIVATE me_editor_api me_physics)
    me_warnings(me_physics_editor)
    set(editor_part EDITOR_TARGET me_physics_editor EDITOR_FACTORY createPhysicsEditorModule)
endif()

me_register_module(RUNTIME_TARGET me_physics RUNTIME_FACTORY createPhysicsModule ${editor_part})
