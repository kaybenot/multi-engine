# Version control (git) - editor only: the game never contains it.
set(editor_part "")
if(TARGET me_editor_api)
    add_library(me_versioncontrol_editor STATIC editor/VersionControlModule.cpp)
    target_link_libraries(me_versioncontrol_editor PRIVATE me_editor_api)
    me_warnings(me_versioncontrol_editor)
    set(editor_part EDITOR_TARGET me_versioncontrol_editor EDITOR_FACTORY createVersionControlEditorModule)
endif()
me_register_module(${editor_part})
