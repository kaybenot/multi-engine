add_executable(editor
    src/main.cpp
    src/EditorApp.cpp
    src/EditorPanels.cpp
    src/EditorViewport.cpp
    src/ContentBrowser.cpp
    src/BuildAndRun.cpp
    src/GameBuild.cpp
    src/Git.cpp
    src/Hub.cpp
    src/VersionControl.cpp
    src/EditScene.cpp
    src/EditorSettings.cpp
    src/I18n.cpp
    src/ModelImporter.cpp
    src/Platform.cpp
    src/ProjectTools.cpp
)
# assimp is used only here (model import); the game and the server never link it.
target_link_libraries(editor PRIVATE me_engine me_render assimp nlohmann_json::nlohmann_json)
# The editor packages GameServer / GameClient into game builds: build them first.
add_dependencies(editor GameServer GameClient)
target_compile_definitions(editor PRIVATE
    ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}"
    ME_MANAGED_DIR="${ME_MANAGED_DIR}"
    ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
me_warnings(editor)
