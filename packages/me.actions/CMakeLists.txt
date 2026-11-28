# Package me.actions: timed actions (docs/design/realtime-interactions.md): the .action format, its evaluation,
# the ActionState component, the systems of map instances and clients, C# exports; the editor's Action window,
# the importer (bakes root motion and volumes from the clip) and the action_asset tool.
me_add_package(
    TARGET me_actions
    SOURCES
        src/ActionAsset.cpp
        src/ActionDrive.cpp
        src/ActionsSystem.cpp
        src/ActionsExports.cpp
        src/ActionsPackage.cpp
    RUNTIME_FACTORY createActionsPackage
    EDITOR_TARGET me_actions_editor
    EDITOR_SOURCES editor/ActionsEditor.cpp editor/ActionWindow.cpp editor/ActionBake.cpp
    EDITOR_FACTORY createActionsEditor)
# Baking root motion and volumes from clips needs me.animation, an optional dependency: packages are added in the
# order of their required dependencies (me.animation comes after me.actions), so the check waits until every package
# is there (a plain `if(TARGET me_animation)` here was always false).
function(me_actions_link_animation)
    if(TARGET me_actions_editor AND TARGET me_animation)
        target_link_libraries(me_actions_editor PRIVATE me_animation)
        target_compile_definitions(me_actions_editor PRIVATE ME_ACTIONS_BAKE=1)
    endif()
endfunction()
cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR} CALL me_actions_link_animation)
