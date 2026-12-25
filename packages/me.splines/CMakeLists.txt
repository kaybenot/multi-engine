# Package me.splines: what is done along a curve (me/world/Spline.h): models placed along it, a model bent along it,
# entities that move along it. docs/design/curves.md, stage 5. Builds with graphics also draw them (render/).
me_add_package(
    TARGET me_splines
    SOURCES src/AlongSpline.cpp src/ShownAlong.cpp src/SplineBake.cpp src/SplineColliders.cpp src/SplineFollowSystem.cpp src/SplineToolComponents.cpp src/SplinesPackage.cpp
    RUNTIME_FACTORY createSplinesPackage
    EDITOR_TARGET me_splines_editor
    EDITOR_SOURCES editor/SplineToolsEditor.cpp
    EDITOR_FACTORY createSplineToolsEditor)
me_add_package_rendering(
    TARGET me_splines
    DEFINE ME_SPLINES_RENDERING
    SOURCES render/SplineItems.cpp)

if(ME_BUILD_TESTS)
    add_executable(spline_tools_tests tests/SplineToolsTests.cpp)
    target_link_libraries(spline_tools_tests PRIVATE me_splines me_physics me_navigation)
    me_warnings(spline_tools_tests)
    add_test(NAME spline_tools_tests COMMAND spline_tools_tests)
endif()
