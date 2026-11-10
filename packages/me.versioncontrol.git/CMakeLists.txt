# Package me.versioncontrol.git: the Version Control window (editor only).
me_add_package(
    EDITOR_TARGET me_versioncontrol_editor
    EDITOR_SOURCES editor/VersionControlModule.cpp
    EDITOR_FACTORY createVersionControlEditor)
