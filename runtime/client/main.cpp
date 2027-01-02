// Game client. Runs from a game build made by the editor:
//
//   <Game>.exe [--connect host[:port]] [--validation] [--no-vsync] [--fps-limit N] [--user-data FOLDER]
//              [--rhi=vulkan|webgpu|webgpu-d3d11|webgpu-vulkan|webgpu-warp] [--tier=auto|full|compat]
//              [--debug-markers] [--frame-capture] [--benchmark SECONDS FILE.csv]
//              [--remote-profiler [PORT]] [--remote-profiler-bind ADDRESS]
//              [--pipeline-warnings] [--record-pipelines FILE]
//
// --debug-markers: pass names and object names reach the graphics API (graphics debuggers).
// --frame-capture: frames can be captured for the Frame Debugger (every texture copyable).
// --remote-profiler: the editor's Profiler (Remote) may record this client and read its performance
// statistics (also on with Project Settings > Player > Remote profiler): this computer only unless
// --remote-profiler-bind, with a token printed at start and written to Saved/remote-profiler.token.
// --benchmark: keeps the performance statistics of every frame for SECONDS from the first frame,
// writes them to FILE.csv (and the statistics of each metric to FILE.summary.csv) and quits.
//
// --connect: play on that server (a game with a dedicated server: Player > Game type multiplayer
// or both), whatever Player > Start mode says. Also a friend's game: code:K7QM2X (Session.JoinCode) or an address on the
// network of a platform (steam:76561197960287930 with package me.steam, which starts games with it).
//
// --pipeline-warnings: a warning in client.log for every pipeline compiled while the game is played
// (also on with Project Settings > Player > Debug HUD in builds). --record-pipelines: appends the
// material pipelines made during gameplay to FILE (the format of ProjectSettings/PipelineKeys.txt), for
// the shader warm-up of the next build (docs/design/pipeline-cache.md).
//
// The persistent pipeline cache (compiled shaders of this GPU and driver) is kept in the player's cache
// folder (%LOCALAPPDATA%\Company\Game\ShaderCache), or <--user-data>/ShaderCache, or Saved/ShaderCache
// with Player > Prefs in the game folder. Shader warm-ups: Project Settings > Rendering > Shader Warmup.
//
// --fps-limit: at most N frames per second (0: no limit) instead of Project Settings > Player > Frame rate limit and the
// player's choice; the game's code can still change it (C#: DisplaySettings.FrameRateLimit).
//
// --user-data: where Prefs (C#) are stored instead of the player's user folder, e.g. to run
// several clients on one machine with different settings.
//
// --background [--background-size WxH] [--background-fps N]: for an AI assistant testing the game while the user does
// something else (docs/design/agent-mode.md): the window is never shown or activated, frames are drawn offscreen (Vulkan;
// WebGPU shows the window without activating it), at most N frames per second (default 30), below-normal priority,
// silent. --automation FILE: tools drive the client through a local endpoint whose port and token go into FILE
// (Automation.h); without it nothing listens.
//
// --tier: the renderer tier (docs/design/rhi.md). auto (default): Full when the graphics card has
// everything for it, else Compat; compat: the Compat tier on any card (testing how the game looks
// there); full: only Full (fails on cards without it). --rhi: the graphics API: Vulkan, or WebGPU through
// Dawn when the game has the package me.graphics.webgpu (always the Compat tier).
//
// The graphics API (docs/design/rhi.md §7): Vulkan (Full, else Compat), and when it cannot run, WebGPU
// (D3D12, else D3D11, else Vulkan through Dawn) if the game has the package; else a message saying
// what the game needs. The first API to try comes from, last one wins: Project Settings > Rendering
// (graphicsApi, fullTier), the player's choice (C#: GraphicsSettings.SetApi, "graphics.api" in
// prefs.json), --rhi / --tier. An API named by --rhi runs or fails, without the other one.
//
// F9 starts / stops a profiler recording (package me.profiler), written to Profiles/client-*.meprof.
// F3 shows the debug overlay (again: graphs of the frames, then the cost of every effect): the game's name, where it plays and the FPS (always there with Project Settings >
// Player > Name and FPS in builds), the graphics API, adapter and tier and why they were chosen, and the cells
// of a streaming map (an open world) around the camera. Pressed again it adds graphs of the last frames: where the time of
// each went on the CPU and the GPU, and how even the movement is (me/render/FrameGraphs.h). The third time hides it all.
//
// Where it plays (GameSession, docs/design/singleplayer.md): a game with a local server
// (singleplayer / both) runs the server in this process and plays through an in-memory network;
// otherwise it connects to a game server over UDP. Player > Start mode: auto starts the local game
// (singleplayer) or connects (multiplayer / both) at once; menu leaves it to the game's code
// (C#: Session.StartLocal / Session.Connect). Receives the world through replication (plus the map's
// ClientOnly and Static entities, created locally: the camera, the level), renders what the active
// camera entity sees and passes keyboard, mouse and gamepad to the C# client systems
// (ClientSystem.Input, which evaluates the input actions). Reconnects automatically if the server
// is not there (yet).
#include <fstream>
#include <chrono>
#include <cmath>
#include <thread>
#include <algorithm>
#include <cstdio>

#include "Automation.h"
#include "ClientRun.h"
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include <imgui.h>

#include <nlohmann/json.hpp>

#include "me/assets/AssetManager.h"
#include "me/render/ClientFrame.h"
#include "me/render/FrameGeneration.h"
#include "me/render/FrameGraphs.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/FrameLimiter.h"
#include "me/core/Input.h"
#include "me/core/Log.h"
#include "me/core/FramePacer.h"
#include "me/core/Performance.h"
#include "me/runtime/RemoteProfiler.h"
#include "me/core/Profiler.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>

#include "WebMaps.h"
#include "me/render/WebGpuBackend.h"
#include "me/scripting/DotNetHost.h"
#else
#include "me/net/EnetTransport.h"
#include "me/net/TransportProvider.h"
#endif
#include "me/net/WebSocketTransport.h"
#include "me/netcode/NetworkSettings.h"
#include "me/netcode/NetComponents.h"
#include "me/render/AppWindow.h"
#include "me/render/GameWarmup.h"
#include "me/render/InputCollector.h"
#include "me/render/LoadingPicture.h"
#include "me/render/StartScreen.h"
#include "me/render/StreamingOverlay.h"
#include "me/render/ViewOverlay.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rhi/PipelineCacheFile.h"
#include "me/render/WorldView.h"
#include "me/maps/MapFiles.h"
#include "me/maps/MapScenes.h"
#include "me/replication/ClientHost.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/runtime/CrashReport.h"
#include "me/runtime/GameRuntime.h"
#include "me/runtime/GameSession.h"
#include "me/runtime/LoadingScreen.h"
#include "me/scripting/ManagedModule.h"

using namespace me;

namespace {

// The player's prefs file: the same place as C# Prefs uses for the client (PrefsLocation in
// managed/Engine.Managed/Data/Prefs.cs; keep the two the same): --user-data, Saved/ next to the game
// (Player > Prefs in the game folder) or the user folder (%APPDATA%\Company\Game).
std::filesystem::path playerPrefsFile(const GameRuntime& game, const std::string& userData) {
    namespace fs = std::filesystem;
    auto u8 = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    if (!userData.empty()) return u8(userData) / "prefs.json";
    const ProjectSettings& settings = game.config().settings;
    if (settings.player.prefsInGameFolder) return game.directory() / "Saved" / "prefs.json";
    auto safeName = [](const std::string& name) {  // as SafeName in Prefs.cs: invalid file name characters become _, then trimmed
        std::string out;
        for (unsigned char c : name) {
            const bool invalid = c < 32 || std::strchr("<>:\"/\\|?*", c) != nullptr;
            out += invalid ? '_' : static_cast<char>(c);
        }
        while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
        while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
        return out;
    };
    fs::path base;
#ifdef _WIN32
    if (const wchar_t* appData = _wgetenv(L"APPDATA")) base = appData;
#else
    if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && *config) base = config;
    else if (const char* home = std::getenv("HOME")) base = fs::path(home) / ".config";
#endif
    if (base.empty()) return {};
    const std::string company = safeName(settings.player.company);
    std::string product = safeName(game.config().productName());
    if (product.empty()) product = "Game";
    return (company.empty() ? base / u8(product) : base / u8(company) / u8(product)) / "prefs.json";
}

// The graphics API the player chose in the game's settings ("graphics.api" in prefs.json: auto, vulkan
// or webgpu; C# GraphicsSettings.SetApi). False when there is none.
bool playerGraphicsApi(const std::filesystem::path& prefs, GraphicsApi& out) {
    nlohmann::json values;
    if (prefs.empty() || !scene::readJson(prefs, values) || !values.is_object()) return false;
    auto it = values.find("graphics.api");
    return it != values.end() && it->is_string() && graphicsApiFromName(it->get<std::string>(), out);
}

// The player's display settings (C# DisplaySettings: "display.windowMode", "display.resolution", "display.vsync",
// "display.frameRateLimit" in prefs.json). False when none is set.
bool playerDisplay(const std::filesystem::path& prefs, DisplayPrefs& out) {
    nlohmann::json values;
    return !prefs.empty() && scene::readJson(prefs, values) && readDisplayPrefs(values, out);
}

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The window for C# DisplaySettings (me.rendering's DisplayBridge). Game code asks during the frame; the change
// waits for the start of the next one (the window belongs to the main loop, the frame is already laid out).
struct DisplayControl {
    render::AppWindow* app = nullptr;
    bool background = false;   // --background: frames offscreen, the window never shows
    int32_t backgroundMode = 0;  // what the game asked for in the background (it stays offscreen)
    bool pending = false;
    int32_t mode = 0, width = 0, height = 0, vsync = 1;
    render::HdrOutput hdr = render::HdrOutput::Auto;  // what "on" means (--hdr=hdr10 and so on)
};
DisplayControl g_display;

void displayState(int32_t* out) {
    render::AppWindow& app = *g_display.app;
    if (g_display.pending) {
        out[0] = g_display.mode;
        out[1] = g_display.width;
        out[2] = g_display.height;
        out[3] = g_display.vsync;
        if (out[1] <= 0 || out[2] <= 0) app.sizeInPixels(out[1], out[2]);
        return;
    }
    out[0] = g_display.background ? g_display.backgroundMode : static_cast<int32_t>(app.windowMode());
    app.sizeInPixels(out[1], out[2]);
    out[3] = app.vsync() ? 1 : 0;
}

int32_t displayResolutions(int32_t* out, int32_t max) {
    const std::vector<render::DisplayResolution> list = g_display.app->displayResolutions();
    for (int32_t i = 0; i < max && i < static_cast<int32_t>(list.size()); ++i) {
        out[i * 3] = list[static_cast<size_t>(i)].width;
        out[i * 3 + 1] = list[static_cast<size_t>(i)].height;
        out[i * 3 + 2] = static_cast<int32_t>(std::lround(list[static_cast<size_t>(i)].refreshRate * 1000.0f));
    }
    return static_cast<int32_t>(list.size());
}

int32_t displayApply(int32_t mode, int32_t width, int32_t height, int32_t vsync) {
    g_display.pending = true;
    g_display.mode = mode;
    g_display.width = width;
    g_display.height = height;
    g_display.vsync = vsync;
    return 1;
}

void hdrStatus(HdrStatus& out, std::string& reason) {
    const render::HdrState& s = g_display.app->hdr();
    out = {s.available ? 1 : 0, s.active ? 1 : 0, s.paperWhite, s.peak, s.uiWhite, s.display.white, s.display.peak};
    reason = s.reason;
}

void hdrChoice(HdrChoice& out) {
    const render::HdrRequest& r = g_display.app->hdrRequest();
    out = {r.output != render::HdrOutput::Off ? 1 : 0, r.paperWhite, r.peak, r.uiWhite};
}

void setHdr(const HdrChoice& choice) {
    render::HdrRequest r = g_display.app->hdrRequest();
    r.output = choice.enabled ? g_display.hdr : render::HdrOutput::Off;
    r.paperWhite = choice.paperWhite;
    r.peak = choice.peak;
    r.uiWhite = choice.ui;
    g_display.app->setHdr(r);
}

void hdrPattern(float x, float y, float width, float height) {
    render::HdrRequest r = g_display.app->hdrRequest();
    r.pattern = {width > 0.0f && height > 0.0f, x, y, width, height};
    g_display.app->setHdr(r);
}

const DisplayBridge kDisplayBridge{displayState, displayResolutions, displayApply, hdrStatus, hdrChoice, setHdr, hdrPattern};

// At the start of a frame: what game code asked for last frame.
void applyDisplay(render::AppWindow& app) {
    if (!g_display.pending) return;
    g_display.pending = false;
    const auto mode = static_cast<render::WindowMode>(g_display.mode);
    std::string why;
    if (!app.setWindowMode(mode, g_display.width, g_display.height, &why))
        logWarn("display: {} {}x{} is not possible: {}", render::windowModeName(mode), g_display.width, g_display.height, why);
    if (g_display.background) {
        g_display.backgroundMode = g_display.mode;
        if (mode != render::WindowMode::Windowed) logInfo("display: {} (--background: the frames stay offscreen)", render::windowModeName(mode));
    }
    const bool vsync = g_display.vsync != 0;
    if (vsync != app.vsync() && !app.setVsync(vsync)) logWarn("display: this graphics API cannot change V-Sync while running");
    int w = 0, h = 0;
    app.sizeInPixels(w, h);
    logInfo("display: {}, {}x{}, V-Sync {}", render::windowModeName(mode), w, h, app.vsync() ? "on" : "off");
}

}  // namespace

namespace {

// What a player sees when the game cannot start or stops with an error: the reason, and the log to send to the developers.
struct FailureReport {
    std::filesystem::path log;
    std::string title = "Game";
    bool dialogs = true;  // off with --background
};
FailureReport g_failure;

std::string utf8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

void reportFailure(const std::string& what, const std::string& why) {
    logError("{}: {}", what, why);
    if (!g_failure.dialogs) return;
    std::string text = g_failure.title + ": " + what + ".\n\n" + why;
#ifndef __EMSCRIPTEN__
    if (!g_failure.log.empty()) text += "\n\nThe log has the details. Please send it to the developers of the game:\n" + utf8(g_failure.log);
#endif
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, g_failure.title.c_str(), text.c_str(), nullptr);
}

// What the game runs on: the first thing to know about a log from a player's computer.
void logComputer() {
    logInfo("computer: {}, {} ({} logical cores, {} MB of memory{})", SDL_GetPlatform(), sizeof(void*) == 8 ? "64-bit" : "32-bit", SDL_GetNumLogicalCPUCores(),
            SDL_GetSystemRAM(), SDL_HasAVX2() ? ", AVX2" : "");
}

}  // namespace

// The client from the start to the end. A coroutine: one resumption is one frame (co_await NextFrame{}), so the same
// code runs on the desktop, which resumes it in a loop (main), and in a browser, which resumes it from its animation
// frames (WebMain at the end of this file) because nothing there may wait or loop.
ClientRun runClient(int argc, char** argv) {
    me::profiling::setThreadName("Main");
    SDL_SetMainReady();
    // --background / --automation / --log-file (an AI assistant's tools, docs/design/agent-mode.md): read first, the
    // process and the log are set up before anything else
    bool background = false;
    int backgroundWidth = 1280, backgroundHeight = 720, backgroundFps = 30;
    std::filesystem::path automationFile, logFileArg;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--background") == 0) background = true;
        else if (std::strcmp(argv[i], "--background-size") == 0 && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &backgroundWidth, &backgroundHeight);
        else if (std::strcmp(argv[i], "--background-fps") == 0 && i + 1 < argc) backgroundFps = std::clamp(std::atoi(argv[++i]), 1, 240);
        else if (std::strcmp(argv[i], "--automation") == 0 && i + 1 < argc) automationFile = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(argv[++i])));
        else if (std::strcmp(argv[i], "--log-file") == 0 && i + 1 < argc) logFileArg = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(argv[++i])));
    }
    if (background) prepareBackgroundProcess();
    g_failure.dialogs = !background;
    // a game client has no console: its log goes into client.log next to the game (or the temp folder when the
    // game's folder is read-only), so a player can send it when something goes wrong; --log-file: there instead.
    // Crash reports go next to the log (Crashes/): what crashed, the call stack and a minidump.
    {
        std::error_code ec;
        std::filesystem::path logFile = logFileArg;
        if (logFile.empty() || !setLogFile(utf8(logFile).c_str())) {
            logFile = executableDirectory() / "client.log";
            if (!setLogFile(utf8(logFile).c_str())) {
                logFile = std::filesystem::temp_directory_path(ec) / "client.log";
                setLogFile(utf8(logFile).c_str());
            }
        }
        g_failure.log = logFile;
        g_failure.title = executableName();
        installGameCrashHandler(logFile.parent_path() / "Crashes", g_failure.title, !background);
        logInfo("{} starting in {}", g_failure.title, utf8(executableDirectory()));
        logComputer();
    }
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--crash-test") == 0) {  // checks the crash report: a write through a null pointer
            logInfo("--crash-test: crashing on purpose");
            *static_cast<volatile int*>(nullptr) = 1;
        }
    GameRuntime game;
    std::string error;
#ifdef __EMSCRIPTEN__
    WebMaps webMaps;  // the content packages: the page downloaded them, or does when a map is first entered
    if (!webMaps.start(executableDirectory(), &error)) {
        logError("cannot start: {}", error);
        co_return 1;
    }
#endif
    if (!game.load(executableDirectory(), kContextClient, &error, GameRuntime::managedArgs(argc, argv))) {
        reportFailure("the game cannot start", error);
        co_return 1;
    }
    g_failure.title = game.config().productName();

    const ProjectSettings& project = game.config().settings;
    // the editor's Profiler > Remote (Project Settings > Player > Remote profiler, or --remote-profiler)
    RemoteProfiler remoteProfiler;
    {
        uint16_t port = static_cast<uint16_t>(project.player.remoteProfilerPort);
        std::string bind = "127.0.0.1";
        if (RemoteProfiler::wanted(argc, argv, project.player.remoteProfiler, port, bind)) {
            std::string remoteError;
            if (remoteProfiler.start(port, bind, "", "Client", &remoteError)) {
                std::error_code ec;
                std::filesystem::create_directories(game.directory() / "Saved", ec);
                std::ofstream(game.directory() / "Saved" / "remote-profiler.token", std::ios::binary | std::ios::trunc) << remoteProfiler.token() << "\n";
            } else {
                logWarn("remote profiler: {}", remoteError);
            }
        }
    }
    // the server to join: client.json next to the game (players may edit it), then --connect
    ClientConnectionFile connection;
    connection.port = project.get<NetworkSettings>().port;
    std::string fileError;
    if (readClientConnectionFile(game.directory() / kClientConnectionFile, connection, &fileError))
        logInfo("{}: server {}:{}", kClientConnectionFile, connection.host, connection.port);
    else if (!fileError.empty()) logWarn("{} (ignored)", fileError);
    std::string serverHost = connection.host;
    uint16_t serverPort = connection.port;
    std::string serverUrl;  // --connect ws://..., code:... or a platform's address (steam:...): the whole address (not host:port)
    std::vector<ITransportProvider*> transportProviders;  // networks of platforms (package me.steam)
    game.packages().each<ITransportProvider>([&](ITransportProvider& provider) { transportProviders.push_back(&provider); });
    bool connectArg = false;
    std::string userData;  // --user-data
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--user-data") == 0) userData = argv[i + 1];
    render::AppWindowSettings settings;
    settings.title = game.config().productName();
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    // Project Settings > Player > Icon: on Windows it is in the executable, in a browser the page has it
    std::vector<unsigned char> icon;
    if (std::ifstream file(game.directory() / "icon.png", std::ios::binary); file) icon.assign(std::istreambuf_iterator<char>(file), {});
    settings.icon = icon;
#endif
    settings.fitDisplay = true;
    settings.width = project.player.windowWidth;
    settings.height = project.player.windowHeight;
    settings.windowMode = project.player.fullscreen ? render::WindowMode::Borderless : render::WindowMode::Windowed;
    settings.context.vsync = project.player.vsync;
    setFrameRateLimit(project.player.frameRateLimit);
    render::HdrRequest hdr;
    hdr.output = project.player.hdr ? render::HdrOutput::Auto : render::HdrOutput::Off;
    hdr.paperWhite = project.player.hdrPaperWhite;
    hdr.peak = project.player.hdrPeak;
    hdr.uiWhite = project.player.hdrUi;
    // the player's display settings (C# DisplaySettings) over Project Settings > Player; --no-vsync still wins
    if (DisplayPrefs display; playerDisplay(playerPrefsFile(game, userData), display)) {
        if (display.mode >= 0) settings.windowMode = static_cast<render::WindowMode>(display.mode);
        if (display.width > 0 && display.height > 0) {
            settings.width = display.width;
            settings.height = display.height;
        }
        if (display.vsync >= 0) settings.context.vsync = display.vsync != 0;
        if (display.frameRateLimit >= 0) setFrameRateLimit(display.frameRateLimit);
        if (display.hdr >= 0) hdr.output = display.hdr != 0 ? render::HdrOutput::Auto : render::HdrOutput::Off;
        if (display.hdrPaperWhite >= 0.0f) hdr.paperWhite = display.hdrPaperWhite;
        if (display.hdrPeak >= 0.0f) hdr.peak = display.hdrPeak;
        if (display.hdrUi >= 0.0f) hdr.uiWhite = display.hdrUi;
        logInfo("display: the player's settings: {}, {}x{}, V-Sync {}, frame rate limit {}", render::windowModeName(settings.windowMode), settings.width,
                settings.height, settings.context.vsync ? "on" : "off", frameRateLimit() > 0 ? std::to_string(frameRateLimit()) : "none");
    }
    settings.shaderDirectory = (game.directory() / "shaders").string();
    // the graphics API and tier: the project's settings, then the player's choice, then the command line
    {
        const RenderingSettings& rendering = project.get<RenderingSettings>();
        auto apply = [&](GraphicsApi api, const std::string& source) {
            settings.context.backend = api == GraphicsApi::WebGPU   ? rhi::BackendChoice::WebGPU
                                       : api == GraphicsApi::Vulkan ? rhi::BackendChoice::Vulkan
                                                                    : rhi::BackendChoice::Auto;
            settings.context.backendFallback = true;  // a setting is a preference: the other API still runs when it cannot
            settings.context.choiceSource = source;
        };
        if (rendering.graphicsApi != GraphicsApi::Auto) apply(rendering.graphicsApi, "Project Settings > Rendering > Graphics API");
        if (!rendering.fullTier) {
            settings.context.tier = rhi::TierChoice::Compat;
            settings.context.tierSource = "Project Settings > Rendering > Full tier off";
        }
        if (GraphicsApi api; playerGraphicsApi(playerPrefsFile(game, userData), api))
            apply(api, std::string("the player's setting (graphics.api = ") + graphicsApiName(api) + ")");
    }
    // the persistent pipeline cache: the player's cache folder, never the game's (docs/design/pipeline-cache.md)
    {
        const ShaderWarmupSettings& warm = project.get<RenderingSettings>().shaderWarmup;
        const std::filesystem::path dir = project.player.prefsInGameFolder && userData.empty()
                                              ? game.directory() / "Saved" / "ShaderCache"
                                              : render::gameShaderCacheDir(project.player.company, game.config().productName(),
                                                                           userData.empty() ? std::filesystem::path() : rhi::pipeline_cache::utf8Path(userData));
        settings.context.pipelineCache.directory = rhi::pipeline_cache::pathText(dir);
        settings.context.pipelineCache.contentVersion = project.player.version + "|" + game.config().engineVersion;
        settings.context.pipelineCache.maxBytes = uint64_t{warm.cacheLimitMB} << 20;
        settings.context.pipelineCache.threads = warm.threads;
    }
    bool pipelineWarnings = project.player.debugHudInBuilds;
    std::filesystem::path recordPipelines;
    // 0: waits for the GPU after the input was read, 1: before it, 2: and sleeps until a frame would not stand in the GPU's
    // queue, 3: and hands it over only when the GPU is done with the one before (without: two pictures at once on Windows, then none),
    // 4: and when that one's picture was shown (115 -> 105 FPS on an RTX 3070), 5: when its present is through (as fast as 3),
    // 6: a millisecond later (4 to 6 without vsync only)
    bool lowLatencyKey = false;
    uint32_t presentParts = 0, presentPauseUs = 1000;
#ifdef _WIN32
    int lowLatency = 5;
#else
    int lowLatency = 2;
#endif
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--pipeline-warnings") == 0) pipelineWarnings = true;
        else if (std::strcmp(argv[i], "--record-pipelines") == 0 && i + 1 < argc) recordPipelines = rhi::pipeline_cache::utf8Path(argv[++i]);
        else if (std::strcmp(argv[i], "--connect") == 0 && i + 1 < argc) {
            std::string address = argv[++i];
            if (std::string key = takeServerKey(address); !key.empty()) connection.serverKey = key;  // host:port#key
            // WebSocket (me.net.websocket), a friend's join code, a platform's network: not host:port
            if (address.starts_with("ws://") || address.starts_with("wss://") || address.starts_with("code:") ||
                transportProviderFor(transportProviders, address))
                serverUrl = address;
            else parseHostPort(address, serverHost, serverPort);
            connectArg = true;
        }
        else if (std::strcmp(argv[i], "--validation") == 0) settings.context.validation = true;
        else if (std::strcmp(argv[i], "--no-vsync") == 0) settings.context.vsync = false;
        else if (std::strncmp(argv[i], "--hdr=", 6) == 0) {
            if (!render::hdrOutputFromName(argv[i] + 6, hdr.output)) logWarn("{}: expected off, on, hdr10, scrgb or simulate", argv[i]);
            else if (hdr.output != render::HdrOutput::Off) g_display.hdr = hdr.output;
        }
        else if (std::strcmp(argv[i], "--fps-limit") == 0 && i + 1 < argc) setFrameRateLimit(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--low-latency") == 0 && i + 1 < argc) lowLatency = std::atoi(argv[++i]);  // to compare
        else if (std::strcmp(argv[i], "--low-latency-parts") == 0 && i + 1 < argc) presentParts = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--low-latency-pause") == 0 && i + 1 < argc) presentPauseUs = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--low-latency-key") == 0) lowLatencyKey = true;  // F8 goes through them while the game runs
        else if (std::strcmp(argv[i], "--debug-markers") == 0) settings.context.debugMarkers = true;
        else if (std::strcmp(argv[i], "--frame-capture") == 0) settings.context.frameCapture = settings.context.debugMarkers = true;
        else if (const int used = perf::benchmarkArgument(argc, argv, i)) i += used - 1;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], settings.context, &flagError) && !flagError.empty())
            logWarn("{}", flagError);
    }

    render::AppWindow app;
    if (background) {  // nothing shows: the size of the offscreen frames, no message boxes
        settings.windowMode = render::WindowMode::Windowed;
        settings.width = std::clamp(backgroundWidth, 320, 8192);
        settings.height = std::clamp(backgroundHeight, 240, 8192);
    }
    settings.errorDialogs = false;  // reportFailure shows it, with the place of the log
#ifdef __EMSCRIPTEN__
    // the browser's WebGPU device: its promises are answered between frames (--webgpu-cpu: an adapter drawing on the
    // processor too, for tests in a headless browser)
    for (bool cpu = std::find_if(argv, argv + argc, [](const char* a) { return std::strcmp(a, "--webgpu-cpu") == 0; }) != argv + argc;;) {
        const render::BrowserDeviceState state = render::prepareBrowserDevice(cpu, &error);
        if (state == render::BrowserDeviceState::Ready) break;
        if (state == render::BrowserDeviceState::Failed) {
            logError("cannot start: {}", error);
            co_return 1;
        }
        co_await NextFrame{};
    }
#endif
    // a platform's overlay (Steam) has to be there before the device it draws on
    bool goOn = true;
    game.packages().each<IBeforeGraphics>([&](IBeforeGraphics& package) { goOn = package.beforeGraphics() && goOn; });
    if (!goOn) co_return 0;
    if (!app.init(settings, &error)) {
        reportFailure("the game cannot start", error);
        co_return 1;
    }
    g_display.app = &app;
    app.setHdr(hdr);
    g_display.background = background;
    setDisplayBridge(&kDisplayBridge);
    render::SceneRenderer renderer;
    if (!renderer.init(app.device(), settings.shaderDirectory, &error)) {
        reportFailure("the game cannot start its renderer", error);
        co_return 1;
    }
    renderer.setLabel("Game");

    const RenderingSettings& rendering = project.get<RenderingSettings>();
    renderer.setMeshLoader([&game](uint64_t id, MeshData& out) { return readMesh(game.assets().importedPath(id, ".mesh"), out); });
    renderer.setAssetLoader(render::defaultAssetLoader(game.assets()));
    renderer.setRenderPath(rendering.renderPath);
    renderer.setMaxLights(rendering.maxLights);
    renderer.setLightAssignment(rendering.lightAssignment);
    renderer.setGpuCulling(rendering.gpuCulling);
    renderer.setOcclusionCulling(rendering.occlusionCulling);
    renderer.setDepthPrepass(rendering.depthPrepass);
    renderer.setMeshArena(rendering.meshArenaMB);
    renderer.setMeshMemory(rendering.meshMemoryMB);
    render::applyTextureStreaming(renderer, rendering);
    renderer.setMaterialBatching(rendering.materialBatching);
    renderer.setShadowSettings(rendering.shadows);
    renderer.setFeatures(rendering.features);  // Project Settings > Rendering > Renderer Features
    // pipelines compiled while the game is played: a warning in development builds, recorded on request
    app.device().setPipelineWarnings(pipelineWarnings);
    std::vector<render::SceneRenderer::PipelineRecipe> recorded;
    if (!recordPipelines.empty()) renderer.setRecipeRecorder([&recorded](const render::SceneRenderer::PipelineRecipe& r) { recorded.push_back(r); });
    // the shader warm-up: at the first launch, under every map's loading screen (Project Settings > Rendering > Shader Warmup)
    render::GameWarmup warmup;
    warmup.init({&renderer, &game.maps(), &game.assets(), game.directory() / "Content", game.directory() / "Content" / "PipelineKeys.txt",
                 rendering.shaderWarmup, false, game.directory() / "Content" / "SpawnedPrefabs.txt"});
    if (!background) {
        app.show();
    } else if (!app.setOffscreen(true, settings.width, settings.height, 1.0f)) {
        logWarn("--background: this graphics API cannot draw offscreen: the window is shown without taking the focus");
        app.show(false);
    }
    ClientAutomation automation;  // --automation: the tools' endpoint (nothing without the flag)
    if (!automationFile.empty())
        if (std::string automationError; !automation.start(automationFile, background, &automationError))
            logError("--automation: {}", automationError);
    float viewPixelsW = static_cast<float>(settings.width), viewPixelsH = static_cast<float>(settings.height);

    // The client part of a map (its ClientOnly and Static entities: the camera, the level): the map
    // players start in right away, others when the server moves the player there.
    // A streaming map (an open world): its global part now, the cells around the camera while playing.
    MapScenes clientScenes(game.components(), MapScenes::files(game.maps(), game.directory() / "Content"));
    auto mapPlaced = [&game](ClientHost& client, const std::string& name) {
        const MapDefinition* map = game.maps().find(name);
        if (!map) logError("the server sent this client to the map {}, which this build does not have", name);
        else if (map->streaming.enabled && !map->cells.empty())
            client.setCellStreamer(std::make_unique<CellStreamer>(cellsFromFolder(game.directory() / "Content" / map->cells)));
    };

    InputState input;
    input.clear();
    input.focused = background ? 0 : 1;  // the background: the player's devices never reach it (tools simulate theirs)
    render::InputCollector inputCollector;
    bool toggleProfile = false;
    int debugOverlay = 0;  // F3: 1 graphics, the cells of a streaming map; 2 the graphs of the frame times too; 3 and the GPU's time per effect

    // The session: one client (offline first: it connects once it has somewhere to go and its
    // credential, package me.auth: the player may have to sign in first, in the game's own UI) and,
    // in a local game, the server of this process. The server's part of a map comes from the same
    // Content/ (a build with a local server has the server's code and packages too).
    const std::filesystem::path content = game.directory() / "Content";
    GameSession::Setup setup;
    setup.module = &game.module();
    setup.components = &game.components();
    setup.rpcs = &game.rpcs();
    setup.packages = &game.packages();
    setup.maps = game.maps();
    setup.gameType = project.player.gameType;
    setup.hostCoop = project.player.hostCoop;
    setup.serverLoop = project.get<NetworkSettings>().local.serverLoop;
    if (project.player.allowsHostCoop()) {  // known again in friends' games: the id lives next to the player's prefs
        const std::filesystem::path prefs = playerPrefsFile(game, userData);
        setup.guestId = loadOrCreateGuestId(prefs.empty() ? prefs : prefs.parent_path() / "guest-id.txt");
        setup.guestIdOf = [prefs](int32_t number) {  // the others on this screen: guest-id-2.txt, ... (as prefs-player2.json)
            return loadOrCreateGuestId(prefs.empty() ? prefs : prefs.parent_path() / std::format("guest-id-{}.txt", number + 1));
        };
    }
    setup.localServer = serverSettings(project, true);
#ifdef __EMSCRIPTEN__
    // .NET runs C# only on its own threads in a browser: the local server ticks on this one
    if (setup.serverLoop == LocalServerLoop::Thread) setup.serverLoop = LocalServerLoop::Frame;
    setup.localServer.instanceThreads = 1;
#endif
    setup.localClient = clientSettings(project, true);
    setup.remoteClient = clientSettings(project);
    setup.serverScenes = [&game, content](const std::string& name, const LocalServer::SceneLoader& load) {
        const MapDefinition* map = game.maps().find(name);
        if (!map) return;
        std::vector<std::string> warnings;
        for (const nlohmann::json& scene : loadMapScenes(*map, content, &warnings)) load(scene);
        for (const auto& w : warnings) logWarn("{}: {}", name, w);
    };
    setup.connectRemote = [defaultPort = serverPort, encrypt = project.get<NetworkSettings>().security.encryption,
                           rendezvous = project.get<NetworkSettings>().local.rendezvous, relay = project.get<NetworkSettings>().local.relay,
                           webSocketPort = project.get<NetworkSettings>().webSocket.port](const std::string& address, std::string* err) {
        // WebSocket (package me.net.websocket): always in a browser, elsewhere for ws:// addresses
        std::string rest = address;
        const std::string key = takeServerKey(rest);  // "host:port#<the server's public key>"
        PublicKey serverKey{};
        if (!key.empty() && !fromHex(key, serverKey)) {
            if (err) *err = "the server key after # is not 64 hex digits";
            return std::unique_ptr<ITransport>();
        }
#ifdef __EMSCRIPTEN__
        (void)defaultPort, (void)rendezvous, (void)relay;
        if (rest.starts_with("code:")) {
            if (err) *err = "a game in a browser cannot join a host co-op game (it has no UDP)";
            return std::unique_ptr<ITransport>();
        }
        // a page served over https may only open wss:// (a TLS proxy in front of the server: docs/design/web-builds.md)
        const bool secure = EM_ASM_INT({ return location.protocol === 'https:' ? 1 : 0; }) != 0;
        WebSocketClientSettings settings;
        settings.encrypt = encrypt;
        if (!key.empty()) settings.serverKey = serverKey;
        return connectWebSocket(webSocketUrl(rest, webSocketPort, secure), settings, err);
#else
        (void)webSocketPort;
        if (rest.starts_with("ws://")) {
            WebSocketClientSettings settings;
            settings.encrypt = encrypt;
            if (!key.empty()) settings.serverKey = serverKey;
            return connectWebSocket(rest, settings, err);
        }
        if (address.starts_with("code:")) {  // host co-op over the internet: a friend's game by its code (Session.JoinCode)
            if (rendezvous.empty()) {
                if (err) *err = "joining by a code needs Project Settings > Network > Local game > Rendezvous service";
                return std::unique_ptr<ITransport>();
            }
            EnetClientSettings settings;
            settings.encrypt = encrypt;
            return joinEnet({.rendezvous = rendezvous, .code = address.substr(5), .relay = relay}, settings, err);
        }
        std::string host = rest;
        uint16_t port = defaultPort;
        parseHostPort(rest, host, port);
        EnetClientSettings settings;
        settings.encrypt = encrypt;
        if (!key.empty()) settings.serverKey = serverKey;
        return connectEnet(host, port, settings, err);
#endif
    };
    // Host co-op (Session.OpenToNetwork): friends reach this player's local game over UDP, and over the networks of
    // platforms the player is signed in to.
    const NetworkSettings& network = project.get<NetworkSettings>();
    setup.transportProviders = transportProviders;
    if (network.local.maxFriends != 0)
        setup.providerListen.maxConnections =
            static_cast<uint32_t>(std::min<uint64_t>(uint64_t{network.local.maxFriends} + network.maxPendingConnections, UINT32_MAX));
    setup.providerListen.maxMessageBytes = size_t{network.security.maxMessageKilobytes} * 1024;
    setup.remoteSnapshotBudgetBytes = network.snapshotBudgetBytes;
    setup.listenRemote = [defaultPort = network.port, maxFriends = network.local.maxFriends, pending = network.maxPendingConnections,
                          maxMessage = size_t{network.security.maxMessageKilobytes} * 1024,
                          encrypt = network.security.encryption, mapPort = network.local.mapPort, rendezvous = network.local.rendezvous,
                          relay = network.local.relay, product = project.player.productName](uint16_t port, std::string* err) {
#ifdef __EMSCRIPTEN__
        (void)defaultPort, (void)maxFriends, (void)pending, (void)maxMessage, (void)encrypt, (void)mapPort, (void)rendezvous, (void)relay, (void)product, (void)port;
        if (err) *err = "a game in a browser cannot be opened to the network (a page cannot listen for connections)";
        return std::unique_ptr<ITransport>();
#else
        EnetServerSettings listen;
        listen.rendezvous = rendezvous;  // friends on the internet join with a code (Session.JoinCode)
        listen.relay = relay;
        listen.port = port ? port : defaultPort;
        // Friends share an address (a LAN party behind one router, the rendezvous service's relay): Max friends is the limit.
        listen.maxConnectionsPerAddress = 0;
        listen.maxMessageBytes = maxMessage;
        listen.encrypt = encrypt;  // a new key every time: encrypted, friends cannot verify the host
        // The local server counts the friends (serverSettings) and tells one too many that the game is full; the transport
        // keeps room for them and for the connections still in the handshake.
        listen.maxClients = maxFriends == 0 ? UINT32_MAX : static_cast<uint32_t>(std::min<uint64_t>(uint64_t{maxFriends} + pending, UINT32_MAX));
        auto transport = listenEnet(listen, err);
        if (!transport) return transport;
        logInfo("local game: listening for friends on UDP port {}", listen.port);
        if (!mapPort) return transport;
        // friends on the internet: ask the router to forward the port while the game is open (NAT-PMP, UPnP)
        PortMappingOptions mapping;
        mapping.port = listen.port;
        mapping.description = product.empty() ? std::string("Multi Engine game") : product;
        return withPortMapping(std::move(transport), std::move(mapping));
#endif
    };
#ifdef __EMSCRIPTEN__
    setup.mapReady = [&webMaps](const std::string& map) { return webMaps.ready(map); };
#endif
    setup.input = &input;
    setup.loadingScreen = project.player.loadingScreen;
    setup.clientScenes = &clientScenes;
    setup.mapPlaced = mapPlaced;
    setup.prepareClient = [&game](ClientHost& client) {
        client.setMaps(&game.maps());  // packages find a map's files through it (its navigation mesh)
    };
    GameSession session(std::move(setup));
    setSessionControl(&session);
    // client.json's server key goes with the address (Session.Connect takes "host:port#key" too); a friend's game has none
    const bool toServer = serverUrl.empty() || serverUrl.starts_with("ws://") || serverUrl.starts_with("wss://");
    const std::string address = (serverUrl.empty() ? formatHostPort(serverHost, serverPort) : serverUrl) +
                                (toServer && !connection.serverKey.empty() ? "#" + connection.serverKey : "");
    session.loadingScreen()->present();  // the window shows it: the first map loads behind it
    // The engine's logo over all of that (Project Settings > Player > Start screen). Tools and measurements go straight to the game.
    render::StartScreen startScreen;
    if (!background && !automation.running() && !perf::benchmarkRunning()) startScreen.begin(project.player.startScreen, *session.loadingScreen());
    if (connectArg && session.canConnect()) {
        session.connect(address);
        session.update(0.0f);
    } else {
        if (connectArg) logWarn("--connect: this game has no dedicated server (Project Settings > Player > Game type)");
        session.loadingScreen()->present();  // the start of the game is behind the screen already
        session.begin(project.player.startMode, address);
    }

    const ClientHost* inputOwner = nullptr;  // the client the cursor lock and text input were asked by
    constexpr const char* kLowLatencyNames[] = {"off", "wait before the input", "and sleep", "one frame at a time",
                                                "and after the picture was shown", "and after its present", "and a millisecond later"};
    lowLatency = std::clamp(lowLatency, 0, static_cast<int>(std::size(kLowLatencyNames)) - 1);
    bool holdsPresents = true;  // the driver can do what the mode asks for
    const auto holdPresents = [&] {
        using Hold = render::WindowBackend::PresentHold;
        constexpr Hold kHolds[] = {Hold::None, Hold::Shown, Hold::Released, Hold::Pause};
        if (app.holdPresents({kHolds[std::max(lowLatency - 3, 0)], presentParts, presentPauseUs})) return true;
        app.holdPresents({});
        return false;
    };
    // The steps of a frame and their order are render::ClientFrame's, the same as in the editor's Play mode.
    render::ClientFrame frame;
    frame.configure({&renderer, &game.packages(), "Client", false});
    FrameLimiter limiter;
    FramePacer pacer;
    // from reading the input to the GPU's end of the frame made from it; only known when the GPU is the limit
    const perf::MetricId inputDelay = perf::metric("Input to picture", perf::Unit::Milliseconds, perf::Kind::Value, "Frame");
    int64_t inputAt[rhi::Device::kFramesInFlight] = {};
    for (;;) {
        co_await NextFrame{};  // (the browser: the next animation frame; the desktop: at once)
#ifndef __EMSCRIPTEN__
        // The GPU first, then the input: the other way round every frame shows input that is a wait older.
        // (Frame generators bring a wait of their own, in pollEvents.)
        if (lowLatency > 0 && !render::FrameGeneration::instance().active()) {
            const bool holds = app.holdSubmits(lowLatency > 2);
            double blocked = app.waitForFrame();
            holdsPresents = holdPresents();
            if (holds && lowLatency > 2) blocked += app.held().ms;  // the wait stands before the submit then
            else if (const int64_t read = inputAt[app.device().frameNumber() % rhi::Device::kFramesInFlight]; read != 0 && blocked > 0.05)
                perf::set(inputDelay, static_cast<double>(steadyNs() - read) * 1e-6);
            if (lowLatency > 1) {
                if (const int64_t sleep = pacer.delay(static_cast<int64_t>(blocked * 1e6)); sleep > 0) {
                    ME_PROFILE_WAIT("Wait for GPU (before the input)");
                    const int64_t from = steadyNs();
                    SDL_DelayPrecise(static_cast<Uint64>(sleep));
                    perf::add(perf::Stat::WaitGpu, static_cast<double>(steadyNs() - from) * 1e-6);
                }
            }
        }
#endif
        // the frame rate limit, before the input is read (waiting after it would add to the input's delay)
        int32_t fpsLimit = frameRateLimit();
        if (background) fpsLimit = fpsLimit > 0 ? std::min(fpsLimit, backgroundFps) : backgroundFps;  // the user's own programs keep the machine
        const int64_t waitStart = steadyNs();
        if (const int64_t wait = limiter.remaining(waitStart, fpsLimit); wait > 0) {
#ifdef __EMSCRIPTEN__
            if (wait > 2'000'000) continue;  // a page cannot sleep: this animation frame is left out (they come up to 2 ms early)
#else
            ME_PROFILE_WAIT("Frame limit");
            SDL_DelayPrecise(static_cast<Uint64>(wait));
            perf::add(perf::Stat::WaitFrameLimit, static_cast<double>(steadyNs() - waitStart) * 1e-6);
#endif
        }
        limiter.started(steadyNs(), fpsLimit);
        // (read by the frame whose slot this one takes, and then by this one)
        const int64_t readBefore = std::exchange(inputAt[app.device().frameNumber() % rhi::Device::kFramesInFlight], steadyNs());
        if (!app.pollEvents([&](const SDL_Event& e) {
        if (e.type == SDL_EVENT_QUIT) app.requestQuit();
        inputCollector.handleEvent(e, input);
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED && !background) input.focused = 1;
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {  // everything held goes up: no stuck keys
            input.releaseAll();
            input.focused = 0;
        }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F9 && !e.key.repeat) toggleProfile = true;
        if (lowLatencyKey && e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F8 && !e.key.repeat) {
            lowLatency = (lowLatency + 1) % 7;
            app.holdSubmits(lowLatency > 2);
            holdsPresents = holdPresents();
            logInfo("low latency: {} ({}{})", lowLatency, kLowLatencyNames[lowLatency], holdsPresents ? "" : ": not with this driver");
        }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F3 && !e.key.repeat) debugOverlay = (debugOverlay + 1) % 4;
    }))
            break;
        if (session.quitRequested() || perf::benchmarkFinished()) app.requestQuit();  // Session.Quit, --benchmark done
        // statistics and the profiler's frame, changed asset files (nothing in a build), the clock
        const float dt = frame.begin();
        applyDisplay(app);  // DisplaySettings.Apply of the last frame
        if (toggleProfile) {
            toggleProfile = false;
            if (profiling::Controller* control = profiling::controller()) {
                if (!control->recording()) {
                    control->start("Client", 3600);  // the last minute at 60 FPS
                } else {
                    std::time_t t = std::time(nullptr);
                    char stamp[32];
                    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
                    std::filesystem::path file = game.directory() / "Profiles" / (std::string("client-") + stamp + ".meprof");
                    std::string err;
                    if (control->stop(file, &err)) logInfo("profile written: {}", file.string());
                    else logError("profile: {}", err);
                }
            }
        }

        if (automation.running()) automation.pump(session, viewPixelsW, viewPixelsH, ImGui::GetIO().Framerate);  // before the game: input
        {  // --- network + game code
            ME_PROFILE_SCOPE("Game update");
            if (!background) {
                float mx = 0, my = 0;
                int pw = 0, ph = 0;
                SDL_GetMouseState(&mx, &my);
                SDL_GetWindowSizeInPixels(app.window(), &pw, &ph);
                const float density = SDL_GetWindowPixelDensity(app.window());
                inputCollector.update(input, mx * density, my * density, static_cast<float>(pw), static_cast<float>(ph));
            }
#ifdef __EMSCRIPTEN__
            webMaps.update();  // maps whose files have arrived
#endif
            startScreen.update(dt);
            session.update(dt);  // requests of the game's code, the local server's ticks, then the client
            if (session.client() != inputOwner) {  // another game (back in the menu, a new one): what the last one asked for ends
                inputOwner = session.client();
                input.cursorMode = kCursorFree;
                input.textInput = 0;
            }
            if (!background) {  // never the user's cursor or IME from the background
                inputCollector.applyCursor(app.window(), input);  // what the game asked for (Input.CursorMode: mouse look, confined)
                inputCollector.applyTextInput(app.window(), input);  // a text field of the game's UI has focus
                inputCollector.applyRumble(input);  // what the game asked for (Input.Rumble)
            }
            input.endFrame();
        }
        frame.endUpdate(dt);  // what packages do once a frame, after the worlds: the audio engine's update

        if (app.minimized()) {
#ifndef __EMSCRIPTEN__  // (a browser sends no animation frames to a hidden page)
            SDL_Delay(16);
#endif
            continue;
        }
        ClientHost* host = session.client();  // (another one after a session change)
        const std::string status = session.status() + (host && host->serverPaused() ? "  (paused)" : "");

        // --- UI: the scene fills the window
        app.beginUi();
        ImGuiViewport* vp = ImGui::GetMainViewport();
        uint32_t width = static_cast<uint32_t>(vp->Size.x * vp->FramebufferScale.x);
        uint32_t height = static_cast<uint32_t>(vp->Size.y * vp->FramebufferScale.y);
        viewPixelsW = static_cast<float>(width);  // the simulated pointer's units (InputState::mouseX)
        viewPixelsH = static_cast<float>(height);
        renderer.setHdr(app.hdr());
        renderer.ensureTarget(std::max(width, 1u), std::max(height, 1u));
        const uint64_t texture = app.sceneTexture(renderer.colorView());
        ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), vp->Pos,
                                                 ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y));
        // The corner stays empty in a game build unless the project wants the line, the player pressed F3 or records a profile.
        const profiling::Controller* control = profiling::controller();
        const bool recording = control && control->recording();
        const bool infoLine = project.player.infoLineInBuilds || debugOverlay != 0;
        if (infoLine || recording) {
            ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + 10, vp->Pos.y + 10));
            ImGui::SetNextWindowBgAlpha(debugOverlay != 0 ? 0.8f : 0.45f);  // (much text, also over a bright sky)
            if (debugOverlay != 0) ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.75f, 0.75f, 0.75f, 1));
            ImGui::Begin("##overlay", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
            if (infoLine) {
                // with frame generation: the frames the game draws, and all that the display gets
                std::string shown;
                if (perf::Stats all; upscalingInfo().generatedFrames > 0 && perf::stats(perf::Stat::ShownFps, perf::framesIn(1.0), all))
                    shown = std::format(" drawn, {:.0f} FPS shown", all.average);
                perf::Stats fps;  // over the last second, as all numbers of the overlay
                perf::stats(perf::Stat::Fps, perf::framesIn(1.0), fps);
                ImGui::Text("%s  |  %s  |  %.0f FPS%s", game.config().productName().c_str(), status.c_str(), fps.average, shown.c_str());
                if (host && host->connected() && !host->map().empty()) ImGui::TextDisabled("%s #%u", host->map().c_str(), host->instanceId());
            }
            if (recording)
                ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "REC profiler (F9 stops and saves)");
            if (debugOverlay != 0) {  // F3: what draws the game and why (support asks for this first)
                const GraphicsInfo& g = graphicsInfo();
                ImGui::Separator();
                ImGui::Text("%s, tier %s", g.api.c_str(), g.tier == GraphicsInfo::Tier::Full ? "Full" : "Compat");
                ImGui::Text("%s", g.adapter.c_str());
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
                ImGui::TextDisabled("tier: %s", g.tierReason.c_str());
                ImGui::TextDisabled("API: %s", g.backendReason.c_str());
                if (const render::HdrState& h = app.hdr(); h.active)
                    ImGui::Text("HDR %s: paper white %.0f, peak %.0f, UI %.0f nits", render::hdrOutputName(h.output), h.paperWhite, h.peak, h.uiWhite);
                else if (app.hdrRequest().output != render::HdrOutput::Off) ImGui::TextDisabled("HDR: off, %s", h.reason.c_str());
                ImGui::PopTextWrapPos();
                const FrameStats& stats = lastFrameStats();
                perf::Stats gpu;  // over a second, like the FPS: single frames differ too much to be read
                if (perf::Stats idle; perf::stats(perf::Stat::GpuTotal, perf::framesIn(1.0), gpu) && gpu.average > 0 &&
                                      perf::stats(perf::Stat::GpuIdle, perf::framesIn(1.0), idle))
                    ImGui::TextDisabled("GPU %.1f ms on average, up to %.1f ms, then idle for %.1f ms", gpu.average, gpu.max, idle.average);
                else if (perf::stats(perf::Stat::GpuFrame, perf::framesIn(1.0), gpu) && gpu.average > 0)  // (WebGPU: without the UI)
                    ImGui::TextDisabled("GPU %.1f ms on average, up to %.1f ms", gpu.average, gpu.max);
                if (const UpscalingInfo& up = upscalingInfo(); up.generatedFrames > 0)
                    ImGui::TextDisabled("frame generation: %s, %u new per drawn frame", up.frameGenerator.c_str(), up.generatedFrames);
                else if (!frameGenerationProblem().empty()) ImGui::TextDisabled("frame generation: off, %s", frameGenerationProblem().c_str());
                ImGui::TextDisabled("%u draws, %llu triangles", stats.drawCalls, static_cast<unsigned long long>(stats.triangles));
                if (debugOverlay == 1) ImGui::TextDisabled("F3 again: graphs of the frame times");
                if (debugOverlay == 2) ImGui::TextDisabled("F3 again: what every effect takes on the graphics card");
            }
            ImGui::End();
            if (debugOverlay != 0) ImGui::PopStyleColor();
        }
        if (debugOverlay >= 2) render::drawFrameGraphs(ImGui::GetForegroundDrawList(), ImVec2(vp->Pos.x + 10, vp->Pos.y + vp->Size.y - 10));
        if (debugOverlay == 3)
            render::drawGpuCosts(ImGui::GetForegroundDrawList(), ImVec2(vp->Pos.x + vp->Size.x - 10, vp->Pos.y + vp->Size.y - 10), vp->Size.y - 20,
                                 renderer.graph().label());
        // A game that connects by itself (Start mode: auto) has no menu to say why nothing happens: no server, a lost
        // connection. Not while signing in: the game's login screen is there. With Start mode: menu it is up to the game.
        const bool waitingForServer = session.mode() == SessionMode::Remote && project.player.startMode == StartMode::Auto &&
                                      (!host || (!host->connected() && host->phase() != ClientHost::Phase::Offline));
        if (waitingForServer && !infoLine && !session.loadingScreen()->covers()) {
            ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowBgAlpha(0.45f);
            ImGui::Begin("##connection", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextUnformatted(status.c_str());
            ImGui::End();
        }
        if (debugOverlay != 0 && host && host->cellStreamer())
            render::drawStreamingOverlay(ImGui::GetForegroundDrawList(), ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y), *host->cellStreamer(),
                                         host->streamingCenter());
        // The people on this screen (C#: LocalPlayers), each with a client and a part of the picture.
        struct PlayerView {
            ClientHost* client = nullptr;  // null: none now (the session starts a new one)
            CameraViewport part;
            LoadingScreen* screen = nullptr;
        };
        std::vector<PlayerView> players;
        for (const auto& player : session.localPlayers().all()) {
            ClientHost* client = session.client(player->number);
            if (player->leaving && player->number != 0) continue;
            const ScreenPart part = session.localPlayers().view(player->number);
            players.push_back({client, {part.x, part.y, part.width, part.height}, session.loadingScreen(player->number)});
        }
        // A text in the middle of a player's part.
        auto message = [&](const CameraViewport& part, const std::string& text) {
            if (part.width <= 0.0f || part.height <= 0.0f) return;
            const ImVec2 min(vp->Pos.x + vp->Size.x * part.x, vp->Pos.y + vp->Size.y * part.y);
            const ImVec2 partSize(vp->Size.x * part.width, vp->Size.y * part.height);
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            fg->AddText(ImVec2(min.x + (partSize.x - size.x) * 0.5f, min.y + (partSize.y - size.y) * 0.5f), IM_COL32(200, 200, 200, 255), text.c_str());
        };
        // --- what the active camera entity sees (the game moves it); without one: "No camera"
        ME_PROFILE_SCOPE("Render");
        render::ClientFrame::GameViewInput viewInput;
        viewInput.world = host ? &host->world() : nullptr;
        viewInput.client = host;
        viewInput.aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
        viewInput.rendering = &rendering;
        viewInput.warmup = &warmup;  // its steps within a time budget (docs/design/pipeline-cache.md)
        viewInput.deltaTime = dt;
        for (const PlayerView& player : players) {
            if (&player == &players.front()) viewInput.part = player.part, viewInput.screen = player.screen;
            else viewInput.others.push_back({player.client ? &player.client->world() : nullptr, player.client, player.part, player.screen});
        }
        frame.prepareGameView(viewInput);  // camera, lighting, environment, the cut after a map change
        frame.collectGameItems();
        for (const PlayerView& player : players)
            if (player.client && player.client->connected() && !player.screen->covers() && !frame.hasCamera(player.client))
                message(player.part, "No camera");
        // --- the game's UI (package me.ui) and other overlays of packages, over the scene
        if (host) {
            render::ViewOverlay overlay;
            overlay.draw = ImGui::GetBackgroundDrawList();
            overlay.x = vp->Pos.x;
            overlay.y = vp->Pos.y;
            overlay.width = vp->Size.x;
            overlay.height = vp->Size.y;
            overlay.inputScale = vp->FramebufferScale.x;
            frame.drawGameOverlays(overlay);
        }
        // the loading screens over it: changes of map, what the game's code waits for (Project Settings > Player > Loading screen)
        {
            render::ViewOverlay area;
            area.draw = startScreen.covers() ? nullptr : ImGui::GetForegroundDrawList();
            area.x = vp->Pos.x;
            area.y = vp->Pos.y;
            area.width = vp->Size.x;
            area.height = vp->Size.y;
            frame.drawLoadingScreens(area);
            if (startScreen.shown())
                startScreen.draw({ImGui::GetForegroundDrawList(), vp->Pos.x, vp->Pos.y, vp->Size.x, vp->Size.y, &game.packages(),
                                  warmup.firstLaunchBlocking() ? render::firstLaunchNote() : std::string(), &renderer});
        }
        // The picture: the game's quality level (C#: GraphicsSettings.QualityLevel, ContactShadows, ...) and the
        // scene. While a warm-up blocks, the scene is not drawn except for its warm-up frame (every pipeline that
        // frame needs compiles side by side, docs/design/pipeline-cache.md).
        if (lowLatencyKey)
            ImGui::GetForegroundDrawList()->AddText(
                {12.0f, 12.0f}, IM_COL32(255, 220, 80, 255),
                std::format("F8: low latency {} ({}{})", lowLatency, kLowLatencyNames[lowLatency], holdsPresents ? "" : ": not with this driver")
                    .c_str());
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) {
            if (lowLatency == 0 && readBefore != 0 && app.device().frameTimes().waitGpuMs > 0.05)  // the wait was just now
                perf::set(inputDelay, static_cast<double>(steadyNs() - readBefore) * 1e-6);
            frame.renderGameView(cmd, index);
        });
        if (const auto held = app.held(); held.ms > 0.05)  // (the frame before this one is done just then; it had the next slot)
            if (const int64_t read = inputAt[app.device().frameNumber() % rhi::Device::kFramesInFlight]; read != 0)
                perf::set(inputDelay, static_cast<double>(held.untilNs - read) * 1e-6);
        if (automation.running()) automation.afterFrame(app);  // screenshots read this frame
        if (!recorded.empty() && perf::frames() % 600 == 0) {  // about every 10 s
            if (std::string err; !render::appendPipelineKeys(recordPipelines, recorded, &err)) logWarn("--record-pipelines: {}", err);
            recorded.clear();
        }
        frame.endRender();  // draw calls, triangles, GPU time: statistics, profiler counters, C#'s GraphicsSettings.LastFrame
    }

    automation.stop();
    if (!recorded.empty()) render::appendPipelineKeys(recordPipelines, recorded);
    warmup.shutdown();
    startScreen.end();  // it holds the session's loading screen
    setSessionControl(nullptr);
    session.end();  // the client, then the local server: before the C# runtime and the window go away
    setDisplayBridge(nullptr);
    app.device().waitIdle();
    renderer.shutdown();
    app.shutdown();
    co_return 0;
}

#ifndef __EMSCRIPTEN__
int main(int argc, char** argv) {
    try {
        ClientRun run = runClient(argc, argv);
        while (!run.done()) run.resume();
        return run.result();
    } catch (const std::exception& e) {
        reportFailure("the game stopped because of an error", e.what());
    }
    return 1;
}
#else
// A web game: the browser's .NET runtime starts first (C#: MultiEngine.Interop.WebHost.Run) and calls this with its
// entry point, the game's folder in the page's file system and the command line (one argument per line). Frames are
// the browser's animation frames; this returns at once.
extern "C" EMSCRIPTEN_KEEPALIVE int me_web_main(void* managedInit, const char* gameDirectory, const char* arguments) {
    static std::vector<std::string> args;
    static std::vector<char*> argv;
    args = {"Game"};
    for (std::string_view rest = arguments ? arguments : ""; !rest.empty();) {
        const size_t end = rest.find('\n');
        if (const std::string_view a = rest.substr(0, end); !a.empty()) args.emplace_back(a);
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
    }
    for (std::string& a : args) argv.push_back(a.data());
    std::error_code ec;
    std::filesystem::current_path(gameDirectory ? gameDirectory : "/game", ec);  // the game's folder (executableDirectory)
    if (ec) {
        std::printf("the game's folder %s: %s\n", gameDirectory ? gameDirectory : "", ec.message().c_str());
        return 1;
    }
    DotNetHost::registerFunction("MultiEngine.Interop.Bootstrap, Engine.Managed", "Init", managedInit);
    render::registerWebGpuBackend();  // the only graphics of a browser, whatever the game's settings enable
    static ClientRun run = runClient(static_cast<int>(argv.size()), argv.data());
    emscripten_set_main_loop([] {
        if (!run.done()) run.resume();
        if (run.done()) {
            logInfo("the game ended ({})", run.result());
            emscripten_cancel_main_loop();
        }
    }, 0, false);
    return 0;
}
#endif
