# The editor: a shared library (me.editor) with the whole editor, which the editor libraries of
# packages link (MultiEngine::editor: EditorPackage, EditorContext, I18n, widgets, git), and a
# small executable that runs it.
add_library(me_editor SHARED
    src/EditorApp.cpp
    src/EditorPackages.cpp
    src/SelectionService.cpp
    src/SceneEditing.cpp
    src/SceneService.cpp
    src/DocumentRecovery.cpp
    src/PlayService.cpp
    src/BuildService.cpp
    src/DotNetSdk.cpp
    src/EngineUpdate.cpp
    src/EngineUpdateUi.cpp
    src/AgentService.cpp
    src/UnusedEditor.cpp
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
    src/EngineFeatures.cpp
    src/Screenshot.cpp
    src/AgentMode.cpp
    src/AgentTools.cpp
    src/AgentInput.cpp
    src/AgentSelfTest.cpp
    src/UiRecorder.cpp
    src/McpWindow.cpp
    src/mcp/McpServer.cpp
    src/Inspector.cpp
    src/InspectorPrefab.cpp
    src/PanelHosts.cpp
    src/PlaySettingsPanel.cpp
    src/PreferencesPanel.cpp
    src/ProjectLayoutPanel.cpp
    src/ConsolePanel.cpp
    src/NetworkPanel.cpp
    src/Hierarchy.cpp
    src/PrefabEditing.cpp
    src/AssetPicker.cpp
    src/ThemeEditor.cpp
    src/FontFiles.cpp
    src/ProjectLayout.cpp
    src/ManagedEditor.cpp
    src/EditorUi.cpp
    src/EventsPanel.cpp
    src/PrefsPanel.cpp
    src/SceneView.cpp
    src/ScenePalette.cpp
    src/GameView.cpp
    src/HistoryPanel.cpp
    src/InputActionsPanel.cpp
    src/ContentBrowser.cpp
    src/BuildAndRun.cpp
    src/GameBuild.cpp
    src/GameIcon.cpp
    src/LibraryImports.cpp
    src/Git.cpp
    src/StartScreen.cpp
    src/Menus.cpp
    src/PackageManager.cpp
    src/VendorInstall.cpp
    src/PackageBuild.cpp
    src/BuildTools.cpp
    src/ProjectSettingsWindow.cpp
    src/ScreenPreview.cpp
    src/ProjectMaps.cpp
    src/InstancesPanel.cpp
    src/MapInstances.cpp
    src/RendererFeaturesUi.cpp
    src/ShaderWarmupUi.cpp
    src/EditScene.cpp
    src/EditorSettings.cpp
    src/I18n.cpp
    src/Platform.cpp
    src/ProjectPresets.cpp
    src/ProjectTools.cpp
    src/CrashHandler.cpp
    src/Thumbnails.cpp
    src/NodeCanvas.cpp
    src/Colors.cpp
    src/Timeline.cpp
    src/CurveEditor.cpp
    src/CurveField.cpp
    src/ScenePoints.cpp
    src/SplineEditor.cpp
    src/StandardLit.cpp
    src/OrmMap.cpp
    src/TextureNames.cpp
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
# stb_image (StbImage.h) ships with assimp (contrib/stb)
target_include_directories(me_editor PRIVATE ${assimp_SOURCE_DIR}/contrib/stb)
target_compile_definitions(me_editor PRIVATE ${_editor_paths})
if(WIN32)
    target_link_libraries(me_editor PRIVATE dbghelp)  # crash reports (minidumps)
elseif(APPLE)
    target_link_libraries(me_editor PRIVATE "-framework Foundation" "-framework AppKit" objc)  # the Trash (Platform.cpp), icons of games (GameIcon.cpp)
endif()
me_warnings(me_editor)

add_executable(editor src/main.cpp)
# The icon (branding/): a resource of editor.exe on Windows, elsewhere a PNG compiled in for the window
set(_branding ${PROJECT_SOURCE_DIR}/branding/generated)
if(WIN32)
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/editor.rc.tmp "1 ICON \"${_branding}/editor.ico\"\n")
    file(COPY_FILE ${CMAKE_CURRENT_BINARY_DIR}/generated/editor.rc.tmp ${CMAKE_CURRENT_BINARY_DIR}/generated/editor.rc ONLY_IF_DIFFERENT)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/generated/editor.rc PROPERTIES OBJECT_DEPENDS ${_branding}/editor.ico)
    target_sources(editor PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated/editor.rc)
else()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_branding}/editor.png)
    file(READ ${_branding}/editor.png _icon HEX)
    string(REGEX REPLACE "(..)" "0x\\1," _icon "${_icon}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/EditorIcon.inc.tmp "constexpr unsigned char kEditorIcon[] = {${_icon}};\n")
    file(COPY_FILE ${CMAKE_CURRENT_BINARY_DIR}/generated/EditorIcon.inc.tmp ${CMAKE_CURRENT_BINARY_DIR}/generated/EditorIcon.inc ONLY_IF_DIFFERENT)
    target_include_directories(editor PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
endif()
target_link_libraries(editor PRIVATE me_editor)
target_compile_definitions(editor PRIVATE ${_editor_paths})
me_warnings(editor)
add_dependencies(editor GameServer GameClient)
