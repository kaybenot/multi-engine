// Multi Engine editor.
//   editor.exe [--project <folder>] [--open <file>] [--user-dir <folder>] [--validation] [--no-vsync]
//              [--self-test undo|agent [--report <file.json>]]
//              [--background [--background-size WxH] [--background-fps ACTIVE[:IDLE]]
//               [--background-quit IDLE[:DISCONNECTED]] [--eco]] [--gpu=auto|integrated|discrete]
//   --background: for an AI assistant working while the user does something else (docs/design/agent-mode.md): the
//   window is never shown or activated, frames are drawn offscreen (default 1920x1080), at most ACTIVE frames per
//   second while something happens and IDLE while nothing does, below-normal process priority (--eco: also EcoQoS),
//   play mode is silent and no native dialog, browser or Explorer window opens. Tools work as usual over MCP;
//   editor_window shows the window on request. Without use it closes itself: after IDLE minutes without a request of an
//   assistant (default 10), or DISCONNECTED minutes after the last one disconnected (default 3); 0: never. Unsaved changes
//   are kept and come back when the project is opened again.
//   --user-dir: the per-user settings (preferences, themes, layout, MCP address) in this folder instead of
//   %APPDATA%/MultiEngine/Editor (tests, a second editor with its own settings)
//   --open: a file of the project to open at start (scene, shader graph, ...), as a double-click would
//   --create-project <parent folder> --name <name> [--game-type multiplayer|singleplayer|both]
//   [--preset <id>] [--git]: a new project
//   from this engine's template in <parent folder>/<name>, then opened (with --git a repository and a first commit).
//   --preset: the settings it starts with (templates/project-presets.json: standard, realistic, stylized, light).
//   Used by Multi Engine Hub, so the template always matches the engine version. A project that cannot be created:
//   "ERROR: ..." on stderr and exit code 1 before any window opens; created: its folder on stdout.
// Without --project the start screen opens (open, create or clone a project; Multi Engine Hub manages projects).
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED  // our own main(); SDL only needs SDL_SetMainReady()
#include <SDL3/SDL_main.h>

#include <imgui.h>

#include "CrashHandler.h"
#include "ProjectTools.h"
#include "EditorApp.h"
#include "EditorSettings.h"
#include "LogBuffer.h"
#include "VendorInstall.h"
#include "me/assets/AssetManager.h"
#include "me/core/FrameLimiter.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/editor/Platform.h"
#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#include "me/rendering/RenderingSettings.h"

using namespace me;

namespace {
#ifndef _WIN32
#include "EditorIcon.inc"  // kEditorIcon: branding/generated/editor.png (editor/CMakeLists.txt)
#endif
// A project name becomes a folder name: no path separators or characters Windows refuses in file names.
bool validProjectName(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ') return false;
    for (unsigned char c : name)
        if (c < 32 || std::strchr("<>:\"/\\|?*", c)) return false;
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    me::profiling::setThreadName("Main");
    editor::LogBuffer::instance().install();
    SDL_SetMainReady();

    render::AppWindowSettings settings;
    settings.title = "Multi Engine";
    settings.maximized = true;
    settings.docking = true;
#ifndef _WIN32
    settings.icon = kEditorIcon;  // on Windows the window takes the icon of editor.exe (editor.rc)
#endif
    settings.shaderDirectory = ME_SHADER_DIR;

    editor::EditorOptions options;
    options.engineDir = ME_SOURCE_DIR;
    options.managedDir = ME_MANAGED_DIR;
    options.shaderDir = ME_SHADER_DIR;
    bool graphicsFlag = false;  // --tier / --rhi given (they win over Preferences > Graphics)
    std::filesystem::path userDirFlag;
    std::filesystem::path createParent;  // --create-project
    std::string createName, createType = "multiplayer", createPreset = editor::kDefaultProjectPreset;
    bool createGit = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--validation") == 0) settings.context.validation = true;
        else if (std::strcmp(argv[i], "--no-vsync") == 0) settings.context.vsync = false;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], settings.context, &flagError)) {
            if (!flagError.empty()) logWarn("{}", flagError);
            graphicsFlag = true;
        }
        else if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) options.project = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--open") == 0 && i + 1 < argc) options.open = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--create-project") == 0 && i + 1 < argc) createParent = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--name") == 0 && i + 1 < argc) createName = argv[++i];
        else if (std::strcmp(argv[i], "--game-type") == 0 && i + 1 < argc) createType = argv[++i];
        else if (std::strcmp(argv[i], "--preset") == 0 && i + 1 < argc) createPreset = argv[++i];
        else if (std::strcmp(argv[i], "--git") == 0) createGit = true;
        else if (std::strcmp(argv[i], "--user-dir") == 0 && i + 1 < argc) userDirFlag = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--self-test") == 0 && i + 1 < argc) options.selfTest = argv[++i];
        else if (std::strcmp(argv[i], "--report") == 0 && i + 1 < argc) options.selfTestReport = editor::pathFromUtf8(argv[++i]);
        else if (std::strcmp(argv[i], "--background") == 0) options.background = true;
        else if (std::strcmp(argv[i], "--eco") == 0) options.eco = true;
        else if (std::strcmp(argv[i], "--background-size") == 0 && i + 1 < argc) {
            int w = 0, h = 0;
            if (std::sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240 && w <= 8192 && h <= 8192) {
                options.backgroundWidth = w;
                options.backgroundHeight = h;
            } else {
                logWarn("--background-size {}: expected WIDTHxHEIGHT, e.g. 1920x1080", argv[i]);
            }
        } else if (std::strcmp(argv[i], "--background-fps") == 0 && i + 1 < argc) {
            int active = 0, idle = 0;
            const int n = std::sscanf(argv[++i], "%d:%d", &active, &idle);
            if (n >= 1) options.activeFps = active;
            if (n == 2) options.idleFps = idle;
        } else if (std::strcmp(argv[i], "--background-quit") == 0 && i + 1 < argc) {
            double idle = 0, disconnected = 0;
            const int n = std::sscanf(argv[++i], "%lf:%lf", &idle, &disconnected);
            if (n < 1 || idle < 0 || disconnected < 0) {
                logWarn("--background-quit {}: expected minutes, e.g. 10 or 10:3 (0: never)", argv[i]);
            } else {
                options.quitIdleMinutes = idle;
                if (n == 2) options.quitDisconnectedMinutes = disconnected;
                else if (idle == 0) options.quitDisconnectedMinutes = 0;  // "never" means never
            }
        }
    }
    if (options.background) {
        // nothing of this process may disturb the user: lower priority (inherited by script builds, shader compilers,
        // game servers and clients), no credential windows of git, and child processes know it (ME_BACKGROUND)
        editor::lowerProcessPriority(options.eco);
        editor::suppressErrorDialogs();
#ifndef _WIN32
        std::signal(SIGPIPE, SIG_IGN);  // started with its log on a pipe (Engine.Tools editor start): the reader may go away
#endif
        editor::setEnvironment("ME_BACKGROUND", "1");
        editor::setEnvironment("GIT_TERMINAL_PROMPT", "0");
        editor::setEnvironment("GCM_INTERACTIVE", "Never");
        settings.maximized = false;
        settings.width = options.backgroundWidth;
        settings.height = options.backgroundHeight;
        settings.errorDialogs = false;  // a graphics failure: the log and the exit code, no message box
    }
    // a self-test changes preferences on purpose: never the user's own
    if (!options.selfTest.empty() && userDirFlag.empty()) {
        std::error_code ec;
        userDirFlag = std::filesystem::temp_directory_path(ec) / (options.selfTest == "agent" ? "me-agent-selftest-user" : "me-undo-selftest-user");
        if (options.selfTest == "agent") std::filesystem::remove_all(userDirFlag, ec);  // a fresh layout every time
    }
    if (options.selfTest == "agent") options.background = true;  // the agent's self-test runs in the background

    // Per-user settings (%APPDATA%\MultiEngine\Editor on Windows), never inside the engine or a project.
    if (char* pref = SDL_GetPrefPath("MultiEngine", "Editor")) {
        options.userDir = editor::pathFromUtf8(pref);
        SDL_free(pref);
    } else {
        options.userDir = std::filesystem::temp_directory_path() / "MultiEngine";
    }
    options.sharedUserDir = options.userDir;  // the list of running editors is shared by all of them
    // The background (an AI assistant's editor) keeps its own settings and window layout: the user's are left alone.
    // One folder per project, so two assistants on two projects do not share a layout either.
    if (options.background && userDirFlag.empty()) {
        std::string key = options.project.empty() ? std::string("hub") : editor::pathToUtf8(std::filesystem::absolute(options.project).lexically_normal());
        uint32_t hash = 2166136261u;  // FNV-1a of the folder (case-insensitive on Windows)
        for (char c : key) hash = (hash ^ static_cast<uint8_t>(std::tolower(static_cast<unsigned char>(c)))) * 16777619u;
        char name[16];
        std::snprintf(name, sizeof(name), "%08x", hash);
        userDirFlag = options.userDir / "agent" / editor::pathFromUtf8(options.project.empty() ? std::string("hub") : editor::pathToUtf8(options.project.filename()) + "-" + name);
        std::error_code ec;
        // the first time: the user's preferences (language, code editor, ...) as a start, not their layout
        if (!std::filesystem::exists(userDirFlag / "settings.json", ec)) {
            std::filesystem::create_directories(userDirFlag, ec);
            editor::EditorSettings user;
            if (user.load(options.userDir / "settings.json")) {
                user.windows.clear();  // the layout is its own (windows the user left open would float over it)
                user.openLastProject = false;
                user.save(userDirFlag / "settings.json");
            }
        }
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
    // --create-project: made before the window opens, so a failure ends the process at once with a reason
    if (!createParent.empty()) {
        GameType gameType = GameType::Multiplayer;
        std::string createError;
        Project created;
        if (!gameTypeFromName(createType, gameType)) {
            createError = "unknown game type '" + createType + "' (multiplayer, singleplayer or both)";
        } else if (!validProjectName(createName)) {
            createError = "invalid project name '" + createName + "'";
        } else if (editor::createProject(options.engineDir, createParent, createName, gameType, created, &createError, createPreset)) {
            std::printf("%s\n", editor::pathToUtf8(created.root).c_str());
            std::fflush(stdout);
            options.project = created.root;
            options.initGit = createGit;
        }
        if (options.project.empty()) {
            std::fprintf(stderr, "ERROR: cannot create the project: %s\n", createError.c_str());
            return 1;
        }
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
    editor::loadGraphicsAddons(options);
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
    if (!options.background) window.show();  // the background: hidden until a tool asks (editor_window)
    std::string title;
    FrameLimiter limiter;
#ifdef _WIN32
    window.holdSubmits(true);  // even pictures, as in the game client
#endif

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

        // The frame's steps are render::ClientFrame's, the same as a built client's: statistics and the profiler's
        // frame, changed asset files, the clock; after the update what packages do once a frame (the audio engine).
        const float dt = app.frame().begin();
        {
            ME_PROFILE_SCOPE("Editor: update");
            app.update(dt);
            app.frame().endUpdate(dt);
        }

        // the window, or offscreen frames (hidden / minimized while a tool needs them), and the frame limit
        const editor::EditorApp::FramePlan plan = app.planFrame();
        if (plan.draw) {
            {
                ME_PROFILE_SCOPE("Editor: UI");
                window.beginUi();
                app.beginUiFrame();
                app.drawUi();
                app.endUiFrame();
            }
            {
                ME_PROFILE_SCOPE("Editor: render + present");
                window.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { app.renderScene(cmd, frameIndex); });
            }
            app.afterFrame();
        }
        if (plan.minFrameMs > 0) {
            ME_PROFILE_WAIT("Frame limit");
            app.waitForWork(plan.minFrameMs);  // a tool call coming in ends the wait
        }
        window.waitForFrame();  // before the input is read, not after it
        const int32_t fpsLimit = frameRateLimit();  // the game's, in play mode (0 otherwise)
        const int64_t waitStart = static_cast<int64_t>(SDL_GetTicksNS());
        if (const int64_t wait = limiter.remaining(waitStart, fpsLimit); wait > 0) {
            ME_PROFILE_WAIT("Frame limit");
            SDL_DelayPrecise(static_cast<Uint64>(wait));
            perf::add(perf::Stat::WaitFrameLimit, static_cast<double>(static_cast<int64_t>(SDL_GetTicksNS()) - waitStart) * 1e-6);
        }
        limiter.started(static_cast<int64_t>(SDL_GetTicksNS()), fpsLimit);
    }

    SDL_HideWindow(window.window());  // closed at once for the user; saving and stopping servers follow
    window.device().waitIdle();
    app.shutdown();
    window.shutdown();
    editor::LogBuffer::instance().uninstall();
    return app.exitCode();
}
