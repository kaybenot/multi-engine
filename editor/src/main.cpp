// Multi Engine editor.
//   editor.exe [--project <folder>] [--open <file>] [--user-dir <folder>] [--validation] [--no-vsync]
//              [--self-test undo [--report <file.json>]]
//   --user-dir: the per-user settings (preferences, themes, layout, MCP address) in this folder instead of
//   %APPDATA%/MultiEngine/Editor (tests, a second editor with its own settings)
//   --open: a file of the project to open at start (scene, shader graph, ...), as a double-click would
// Without --project the project hub opens (pick, create or clone a project).
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED  // our own main(); SDL only needs SDL_SetMainReady()
#include <SDL3/SDL_main.h>

#include <imgui.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "EditorSettings.h"
#include "LogBuffer.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/editor/Platform.h"
#include "me/core/Log.h"
#include "me/render/AppWindow.h"

using namespace me;

int main(int argc, char** argv) {
    me::profiling::setThreadName("Main");
    editor::LogBuffer::instance().install();
    SDL_SetMainReady();

    render::AppWindowSettings settings;
    settings.title = "Multi Engine";
    settings.maximized = true;
    settings.docking = true;
    settings.shaderDirectory = ME_SHADER_DIR;

    editor::EditorOptions options;
    options.engineDir = ME_SOURCE_DIR;
    options.managedDir = ME_MANAGED_DIR;
    options.shaderDir = ME_SHADER_DIR;
    bool graphicsFlag = false;  // --tier / --rhi given (they win over Preferences > Graphics)
    std::filesystem::path userDirFlag;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--validation") == 0) settings.context.validation = true;
        else if (std::strcmp(argv[i], "--no-vsync") == 0) settings.context.vsync = false;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], settings.context, &flagError)) {
            if (!flagError.empty()) logWarn("{}", flagError);
            graphicsFlag = true;
        }
        else if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) options.project = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--open") == 0 && i + 1 < argc) options.open = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--user-dir") == 0 && i + 1 < argc) userDirFlag = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--self-test") == 0 && i + 1 < argc) options.selfTest = argv[++i];
        else if (std::strcmp(argv[i], "--report") == 0 && i + 1 < argc) options.selfTestReport = editor::pathFromUtf8(argv[++i]);
    }
    // a self-test changes preferences on purpose: never the user's own
    if (!options.selfTest.empty() && userDirFlag.empty()) {
        std::error_code ec;
        userDirFlag = std::filesystem::temp_directory_path(ec) / "me-undo-selftest-user";
    }

    // Per-user settings (%APPDATA%\MultiEngine\Editor on Windows), never inside the engine or a project.
    if (char* pref = SDL_GetPrefPath("MultiEngine", "Editor")) {
        options.userDir = editor::pathFromUtf8(pref);
        SDL_free(pref);
    } else {
        options.userDir = std::filesystem::temp_directory_path() / "MultiEngine";
    }
    if (!userDirFlag.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(userDirFlag, ec);
        options.userDir = userDirFlag;
    }
    if (char* base = const_cast<char*>(SDL_GetBasePath())) options.binDir = editor::pathFromUtf8(base);
    // An installed engine (deploy.bat) lives anywhere: everything is found next to editor.exe
    // instead of in the source checkout this editor was built from.
    if (const std::filesystem::path installed = editor::installedEngineDir(); !installed.empty()) {
        options.engineDir = installed;
        options.managedDir = installed / "bin" / "managed";
        options.shaderDir = installed / "bin" / "shaders";
        settings.shaderDirectory = editor::pathToUtf8(options.shaderDir);
    }
    settings.imguiIniFile = editor::pathToUtf8(options.userDir / "layout.ini");
    // Preferences > Graphics: preview of the Compat tier (the device is made with it; --tier wins)
    if (!graphicsFlag) {
        editor::EditorSettings prefs;
        if (prefs.load(options.userDir / "settings.json") && prefs.compatPreview) {
            settings.context.tier = rhi::TierChoice::Compat;
            settings.context.tierSource = "Preferences > Graphics > Compat tier preview";
        }
    }

    // The editor draws with Vulkan (any tier): its window exists before the packages are loaded, so
    // WebGPU is not there yet. Game clients with WebGPU: Build Settings > Graphics of the clients.
    if (settings.context.backend == rhi::BackendChoice::WebGPU) logWarn("the editor draws with Vulkan (--rhi=webgpu is for game clients)");
    settings.context.backend = rhi::BackendChoice::Vulkan;
    settings.context.backendFallback = false;
    // the Frame Debugger: pass labels and object names in graphics debuggers, every texture copyable
    settings.context.debugMarkers = true;
    settings.context.frameCapture = true;
    render::AppWindow window;
    std::string error;
    if (!window.init(settings, &error)) {
        logError("{}", error);
        return 1;
    }
    // UI mistakes (unbalanced Push/Pop, ...) are reported and repaired instead of asserting.
    ImGui::GetIO().ConfigErrorRecoveryEnableAssert = false;

    editor::EditorApp app;
    // A crash anywhere: report in the user folder + an emergency copy of the unsaved scene.
    editor::installCrashHandler(options.userDir / "CrashReports", [&app] { app.writeRecoveryCopy(); });
    app.init(window, options);
    window.show();
    std::string title;

    auto last = std::chrono::steady_clock::now();
    while (window.pollEvents([&](const SDL_Event& event) {
        app.onSdlEvent(event);  // the Game view's input, "Listen" for input bindings
        switch (event.type) {
            case SDL_EVENT_QUIT: app.requestQuit(); break;  // asks to save the scene first
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if (event.window.windowID == SDL_GetWindowID(window.window())) app.requestQuit();
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED: app.onFocusGained(); break;
            case SDL_EVENT_DROP_FILE: app.onFileDropped(event.drop.data); break;  // files dragged from Explorer
            default: break;
        }
    })) {
        if (app.wantsQuit()) window.requestQuit();
        if (std::string t = app.title(); t != title) {
            title = t;
            SDL_SetWindowTitle(window.window(), title.c_str());
        }

        perf::frame();  // performance statistics: the frame that ended goes into the ring
        ME_PROFILE_FRAME("Editor");
        auto now = std::chrono::steady_clock::now();
        float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.25f);
        last = now;
        {
            ME_PROFILE_SCOPE("Editor: update");
            app.update(dt);
        }

        if (window.minimized()) {
            SDL_Delay(16);
            continue;
        }
        {
            ME_PROFILE_SCOPE("Editor: UI");
            window.beginUi();
            app.beginUiFrame();
            app.drawUi();
        }
        ME_PROFILE_SCOPE("Editor: render + present");
        window.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { app.renderScene(cmd, frameIndex); });
    }

    SDL_HideWindow(window.window());  // closed at once for the user; saving and stopping servers follow
    window.device().waitIdle();
    app.shutdown();
    window.shutdown();
    editor::LogBuffer::instance().uninstall();
    return app.exitCode();
}
