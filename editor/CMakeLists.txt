# The editor: a shared library (me.editor) with the whole editor, which the editor libraries of
# packages link (MultiEngine::editor: EditorPackage, EditorContext, I18n, widgets, git), and a
# small executable that runs it.
add_library(me_editor SHARED
    src/EditorApp.cpp
    src/EditorPackages.cpp
    src/SelectionService.cpp
    src/SceneService.cpp
    src/PlayService.cpp
    src/BuildService.cpp
    src/DotNetSdk.cpp
    src/AgentService.cpp
    src/EditorTask.cpp
    src/Undo.cpp
    src/EditorUndo.cpp
    src/UndoSelfTest.cpp
    src/ComponentTree.cpp
    src/ProjectOpen.cpp
    src/ProjectScan.cpp
    src/EditorTools.cpp
    src/ToolRegistryImpl.cpp
    src/BuiltinTools.cpp
    src/BuiltinToolsProject.cpp
    src/Screenshot.cpp
    src/AgentMode.cpp
    src/AgentTools.cpp
    src/AgentInput.cpp
    src/AgentSelfTest.cpp
    src/UiRecorder.cpp
    src/McpWindow.cpp
    src/mcp/McpServer.cpp
    src/EditorPanels.cpp
    src/ConsolePanel.cpp
    src/NetworkPanel.cpp
    src/Hierarchy.cpp
    src/PrefabEditing.cpp
    src/AssetPicker.cpp
    src/ThemeEditor.cpp
    src/ProjectLayout.cpp
    src/ManagedEditor.cpp
    src/EditorUi.cpp
    src/EventsWindow.cpp
    src/PrefsPanel.cpp
    src/EditorViewport.cpp
    src/ScenePalette.cpp
    src/GameView.cpp
    src/InputActionsWindow.cpp
    src/ContentBrowser.cpp
    src/BuildAndRun.cpp
    src/GameBuild.cpp
    src/Git.cpp
    src/StartScreen.cpp
    src/Menus.cpp
    src/PackageManager.cpp
    src/PackageBuild.cpp
    src/BuildTools.cpp
    src/ProjectSettingsWindow.cpp
    src/ProjectMaps.cpp
    src/InstancesWindow.cpp
    src/RendererFeaturesUi.cpp
    src/ShaderWarmupUi.cpp
    src/EditScene.cpp
    src/EditorSettings.cpp
    src/I18n.cpp
    src/Platform.cpp
    src/ProjectTools.cpp
    src/CrashHandler.cpp
    src/Thumbnails.cpp
    src/NodeCanvas.cpp
    src/Colors.cpp
    src/Timeline.cpp
    src/CurveEditor.cpp
    src/Controls.cpp
    src/AssetDocument.cpp
    src/code/CodeDocument.cpp
    src/code/CodeEditor.cpp
    src/code/CodeEditorDraw.cpp
    src/code/CodeEditorEdit.cpp
    src/code/CSharpLexer.cpp
    src/code/LspClient.cpp
)
add_library(MultiEngine::editor ALIAS me_editor)
set_target_properties(me_editor PROPERTIES OUTPUT_NAME me.editor)
me_shared_library(me_editor)
target_include_directories(me_editor PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(me_editor
    PUBLIC me_core me_netcode me_rendering me_graphics me_render me_imgui nlohmann_json::nlohmann_json
    PRIVATE me_scripting me_game_runtime)
set(_editor_paths
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}"
    ME_MANAGED_DIR="${ME_MANAGED_DIR}"
    ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    ME_BINARY_DIR="${CMAKE_BINARY_DIR}")
target_compile_definitions(me_editor PRIVATE ${_editor_paths})
if(WIN32)
    target_link_libraries(me_editor PRIVATE dbghelp)  # crash reports (minidumps)
elseif(APPLE)
    target_link_libraries(me_editor PRIVATE "-framework Foundation" objc)  # the Trash (NSFileManager, Platform.cpp)
endif()
me_warnings(me_editor)

add_executable(editor src/main.cpp)
target_link_libraries(editor PRIVATE me_editor)
target_compile_definitions(editor PRIVATE ${_editor_paths})
me_warnings(editor)
add_dependencies(editor GameServer GameClient)
