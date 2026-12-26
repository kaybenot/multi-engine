# Package me.ui: game UI documents (.meui), their layout, styles, input, bindings and events, drawn
# over the game client's window and the editor's Game view; the UI Builder in the editor. Only the
# game client and the editor have it (UI is client-side, like cameras).
set(_ui_core src/UiModel.cpp src/UiExpression.cpp src/UiInstance.cpp src/UiChart.cpp src/UiLocalization.cpp src/UiRichText.cpp src/UiSplitScreen.cpp src/UiMask.cpp src/UiSurface.cpp src/UiTouch.cpp)

# The document model, layout and input without ImGui or a world: the tests build it on its own.
if(ME_BUILD_TESTS)
    add_library(me_ui_core_tests STATIC ${_ui_core})
    target_include_directories(me_ui_core_tests PUBLIC include ../me.rendering/include)  # (its mesh format: header only)
    target_link_libraries(me_ui_core_tests PUBLIC me_core)
    me_warnings(me_ui_core_tests)
    add_executable(ui_tests tests/UiTests.cpp tests/UiTextTests.cpp tests/UiAnimationTests.cpp tests/UiListTests.cpp tests/UiSplitScreenTests.cpp tests/UiMaskTests.cpp tests/UiSurfaceTests.cpp tests/UiTouchTests.cpp)
    target_link_libraries(ui_tests PRIVATE me_ui_core_tests)
    target_compile_definitions(ui_tests PRIVATE ME_UI_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
    me_warnings(ui_tests)
    if(ME_PLATFORM_WEB)
        me_web_node_executable(ui_tests)  # in Node.js, with the real file system: it reads the packages' samples
    endif()
    add_test(NAME ui_tests COMMAND ui_tests)
endif()

if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# Image tests of the Chart drawing, rich text and masks: ImGui's triangles rasterized on the CPU (no window, no GPU).
if(ME_BUILD_TESTS)
    add_executable(chart_tests tests/ChartImageTests.cpp src/UiChartDraw.cpp src/UiTextDraw.cpp src/UiMaskDraw.cpp)
    target_link_libraries(chart_tests PRIVATE me_ui_core_tests me_imgui)
    me_warnings(chart_tests)
    add_test(NAME chart_tests COMMAND chart_tests)
    set_tests_properties(chart_tests PROPERTIES RUN_SERIAL ON)  # it measures the CPU time of drawing
endif()

me_add_package(
    TARGET me_ui
    SOURCES
        ${_ui_core}
        src/UiComponents.cpp
        src/UiLoadingScreen.cpp
        src/UiSystem.cpp
        src/UiRender.cpp
        src/UiOcclusion.cpp
        src/UiChartDraw.cpp
        src/UiTextDraw.cpp
        src/UiMaskDraw.cpp
        src/UiDebugHud.cpp
        src/UiExports.cpp
        src/UiPackage.cpp
        src/UiAutomation.cpp
    RUNTIME_FACTORY createUiPackage
    EDITOR_TARGET me_ui_editor
    EDITOR_SOURCES editor/UiEditor.cpp editor/UiBuilder.cpp editor/UiBuilderPanels.cpp
    EDITOR_FACTORY createUiEditor)
