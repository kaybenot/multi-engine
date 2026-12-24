# Package me.animation: skeletons, clips and poses of skinned models (all processes), the system
# that poses them on clients. GPU skinning itself is in the render pipeline (me.render.universal).
me_add_package(
    TARGET me_animation
    SOURCES
        src/Skeleton.cpp
        src/AnimationClip.cpp
        src/ClipSource.cpp
        src/CurveTools.cpp
        src/ClipConversion.cpp
        src/ClipTools.cpp
        src/IkSolvers.cpp
        src/JointLimits.cpp
        src/Rig.cpp
        src/RigPosing.cpp
        src/ClipConstraints.cpp
        src/RootMotion.cpp
        src/ClipSequence.cpp
        src/RuntimeIk.cpp
        src/FootPlacement.cpp
        src/HitCapsules.cpp
        src/Ragdoll.cpp
        src/StepBalance.cpp
        src/WheelBones.cpp
        src/Retarget.cpp src/PoseTools.cpp
        src/Bvh.cpp
        src/PropertyAnimation.cpp
        src/BlendTree.cpp
        src/Inertialization.cpp
        src/AnimatorController.cpp
        src/StateMachine.cpp
        src/AnimationComponents.cpp
        src/AnimationSystem.cpp
        src/AnimationExports.cpp
        src/AnimationPackage.cpp
    RUNTIME_FACTORY createAnimationPackage
    EDITOR_TARGET me_animation_editor
    EDITOR_SOURCES editor/AnimationEditor.cpp editor/AnimatorWindow.cpp editor/HitCapsuleOverlay.cpp editor/ClipTool.cpp editor/ClipPreview.cpp editor/ClipCurves.cpp editor/AnimationWindow.cpp editor/AnimationWindowTools.cpp editor/PosePreview.cpp editor/PreviewWindow.cpp editor/InspectorPreview.cpp editor/RetargetWindow.cpp editor/AnimationWindowPose.cpp editor/PoseLibraryWindow.cpp editor/AnimationEditorApi.cpp editor/ScriptPreview.cpp editor/RagdollOverlay.cpp
    EDITOR_FACTORY createAnimationEditor)
if(TARGET me_animation_editor)
    # the previews' renderers (Animation Preview window, the Inspector's preview)
    target_compile_definitions(me_animation_editor PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
endif()

if(ME_BUILD_TESTS)
    add_executable(animation_tests tests/AnimationTests.cpp)
    target_include_directories(animation_tests PRIVATE src)
    target_link_libraries(animation_tests PRIVATE me_animation me_netcode me_rendering me_physics)  # (ragdolls in a real physics world)
    me_warnings(animation_tests)
    add_test(NAME animation_tests COMMAND animation_tests)
    # what animation costs per frame / tick (docs/design/animation-editing-benchmark.md); run it in Release
    add_executable(animation_bench tests/AnimationBench.cpp)
    target_include_directories(animation_bench PRIVATE src)
    target_link_libraries(animation_bench PRIVATE me_animation me_rendering)
    me_warnings(animation_bench)
    if(TARGET me_animation_editor)
        # curves of clips in the shared curve view
        add_executable(clip_curves_tests tests/ClipCurvesTests.cpp)
        target_include_directories(clip_curves_tests PRIVATE editor)
        target_link_libraries(clip_curves_tests PRIVATE me_animation_editor)
        target_compile_definitions(clip_curves_tests PRIVATE ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        me_warnings(clip_curves_tests)
        add_test(NAME clip_curves_tests COMMAND clip_curves_tests)
    endif()
endif()
