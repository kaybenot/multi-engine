# Package me.animation.studio: Animation Studio, the character animation workspace (editor only). It builds on
# me.animation: the rig, joint limits and posing (me/animation/Rig.h, RigPosing.h) and the editor library's
# preview renderer (PosePreview), whose headers live in packages/me.animation/editor.
me_add_package(
    EDITOR_TARGET me_animation_studio_editor
    EDITOR_SOURCES editor/StudioPackage.cpp editor/StudioWindow.cpp editor/StudioPanels.cpp editor/StudioCurves.cpp editor/StudioFollows.cpp editor/StudioTools.cpp editor/StudioSequence.cpp editor/StudioTool.cpp editor/StudioCapsules.cpp editor/StudioViewport.cpp editor/StudioRigFiles.cpp
    EDITOR_FACTORY createAnimationStudioEditor)
if(TARGET me_animation_studio_editor)
    target_include_directories(me_animation_studio_editor PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.animation/editor)
endif()
