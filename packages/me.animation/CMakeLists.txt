# Package me.animation: skeletons, clips and poses of skinned models (all processes), the system
# that poses them on clients. GPU skinning itself is in the render pipeline (me.render.universal).
me_add_package(
    TARGET me_animation
    SOURCES
        src/Skeleton.cpp
        src/AnimationClip.cpp
        src/ClipSource.cpp
        src/PropertyAnimation.cpp
        src/BlendTree.cpp
        src/AnimatorController.cpp
        src/StateMachine.cpp
        src/AnimationComponents.cpp
        src/AnimationSystem.cpp
        src/AnimationExports.cpp
        src/AnimationPackage.cpp
    RUNTIME_FACTORY createAnimationPackage
    EDITOR_TARGET me_animation_editor
    EDITOR_SOURCES editor/AnimationEditor.cpp editor/AnimatorWindow.cpp editor/ClipTool.cpp editor/ClipPreview.cpp editor/AnimationWindow.cpp
    EDITOR_FACTORY createAnimationEditor)

if(ME_BUILD_TESTS)
    add_executable(animation_tests tests/AnimationTests.cpp)
    target_include_directories(animation_tests PRIVATE src)
    target_link_libraries(animation_tests PRIVATE me_animation me_netcode me_rendering)
    me_warnings(animation_tests)
    add_test(NAME animation_tests COMMAND animation_tests)
    # what animation costs per frame / tick (docs/design/animation-editing-benchmark.md); run it in Release
    add_executable(animation_bench tests/AnimationBench.cpp)
    target_include_directories(animation_bench PRIVATE src)
    target_link_libraries(animation_bench PRIVATE me_animation me_rendering)
    me_warnings(animation_bench)
endif()
