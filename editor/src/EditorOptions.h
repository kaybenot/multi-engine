#pragma once
// How this editor was started: the folders main.cpp found and the command line (EditorApp::init).
#include <filesystem>
#include <string>

namespace me::editor {

struct EditorOptions {
    std::filesystem::path engineDir;   // engine source folder: templates/, packages/, build.bat
    std::filesystem::path managedDir;  // bin/managed (Engine.Managed.dll)
    std::filesystem::path shaderDir;   // compiled shaders
    std::filesystem::path binDir;      // folder of editor.exe (GameServer / GameClient are next to it)
    std::filesystem::path userDir;     // per-user settings (AppData)
    // the default per-user folder, also when --user-dir chose another one: the list of running editors
    // (instances/<pid>.json, for Engine.Tools mcp) is shared by all of them
    std::filesystem::path sharedUserDir;
    std::filesystem::path project;     // project to open at start (optional; else the start screen)
    std::filesystem::path open;        // then a file of it to open (optional)
    bool initGit = false;              // then a git repository with a first commit (--create-project --git)
    // --self-test undo: opens every window, edits a value in each and checks Ctrl+Z / Ctrl+Y (UndoSelfTest.cpp); without
    // --project in a new project in the temp folder. The report (JSON) goes to selfTestReport; the editor then quits
    // with exit code 0 (passed) or 1.
    std::string selfTest;
    std::filesystem::path selfTestReport;
    // --background (docs/design/agent-mode.md): an AI assistant works with the editor while the user does something
    // else. The window is never shown or activated (unless a tool asks), frames are drawn offscreen at
    // backgroundWidth x backgroundHeight, at most activeFps / idleFps frames per second, the process runs at a lower
    // priority, play mode is silent, no native dialog, browser or Explorer window opens, and ImGui copies and pastes
    // through a clipboard of its own. 0 fps: from Preferences (AI Assistants window).
    bool background = false;
    int backgroundWidth = 1920, backgroundHeight = 1080;
    int activeFps = 0, idleFps = 0;
    // --background-quit IDLE[:DISCONNECTED]: minutes without use after which the background's editor closes itself, and
    // after which it does when every assistant has disconnected (UnusedEditor.h; 0 = never). Below 0: from Preferences.
    double quitIdleMinutes = -1.0, quitDisconnectedMinutes = -1.0;
    bool eco = false;  // --eco: EcoQoS on top of the lower priority
};

}  // namespace me::editor
