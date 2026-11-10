add_executable(editor
    src/main.cpp
    src/EditorApp.cpp
    src/EditorModules.cpp
    src/EditorPanels.cpp
    src/EventsWindow.cpp
    src/PrefsWindow.cpp
    src/EditorViewport.cpp
    src/ContentBrowser.cpp
    src/BuildAndRun.cpp
    src/GameBuild.cpp
    src/Git.cpp
    src/Hub.cpp
    src/Menus.cpp
    src/PackageManager.cpp
    src/ProjectSettingsWindow.cpp
    src/EditScene.cpp
    src/EditorSettings.cpp
    src/I18n.cpp
    src/Platform.cpp
    src/ProjectTools.cpp
    src/CrashHandler.cpp
    src/Thumbnails.cpp
    src/code/CodeDocument.cpp
    src/code/CodeEditor.cpp
    src/code/CodeEditorDraw.cpp
    src/code/CodeEditorEdit.cpp
    src/code/CSharpLexer.cpp
    src/code/LspClient.cpp
)
target_include_directories(editor PRIVATE include)
target_link_libraries(editor PRIVATE me_engine me_render me_scripting me_game_runtime nlohmann_json::nlohmann_json)
# Every module: runtime parts (play mode runs server + clients here) and editor parts.
me_link_modules(editor editor)
me_link_editor_modules(editor)
# The editor packages GameServer / GameClient into game builds: build them first.
add_dependencies(editor GameServer GameClient)
target_compile_definitions(editor PRIVATE
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}"
    ME_MANAGED_DIR="${ME_MANAGED_DIR}"
    ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if(WIN32)
    target_link_libraries(editor PRIVATE dbghelp)  # crash reports (minidumps)
endif()
me_warnings(editor)
