// Build Settings: packaging the game (server + client) for a platform, starting it, rebuilding
// the editor.
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <future>
#include <map>

#include "EditorApp.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"
#include "me/core/Log.h"
#include "me/netcode/NetworkSettings.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

// The graphics a client of Build And Run can be started with (docs/design/rhi.md §7): command-line flags.
struct ClientGraphics {
    const char* flags;
    const char* label;
    bool webgpu;
};
constexpr ClientGraphics kClientGraphics[] = {
    {"", "As the game (Auto)", false},
    {"--rhi=vulkan", "Vulkan", false},
    {"--rhi=vulkan --tier=compat", "Vulkan, Compat tier", false},
    {"--rhi=webgpu", "WebGPU (Direct3D 12)", true},
    {"--rhi=webgpu-d3d11", "WebGPU (Direct3D 11)", true},
    {"--rhi=webgpu-vulkan", "WebGPU (Vulkan)", true},
    {"--rhi=webgpu-warp", "WebGPU (WARP, on the CPU)", true},
};

const ClientGraphics& clientGraphics(const std::string& flags) {
    for (const ClientGraphics& g : kClientGraphics)
        if (flags == g.flags) return g;
    return kClientGraphics[0];
}

// Toolchain checks run once per platform on a worker (WSL can take seconds to start).
struct ToolchainCache {
    std::mutex mutex;
    std::map<GamePlatform, ToolchainStatus> done;
    std::map<GamePlatform, std::future<ToolchainStatus>> pending;

    ToolchainStatus get(GamePlatform p, bool recheck = false) {
        std::lock_guard lock(mutex);
        if (recheck) done.erase(p);
        if (auto it = done.find(p); it != done.end()) return it->second;
        auto it = pending.find(p);
        if (it == pending.end()) {
            pending.emplace(p, std::async(std::launch::async, [p] { return checkToolchain(p); }));
            return {};
        }
        if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
        ToolchainStatus s = it->second.get();
        pending.erase(it);
        done[p] = s;
        return s;
    }
};

ToolchainCache& toolchains() {
    static ToolchainCache* cache = new ToolchainCache();  // checks may still run at exit
    return *cache;
}

GamePlatform targetPlatform(int index) {
    const auto& list = gamePlatforms();
    return list[static_cast<size_t>(std::clamp(index, 0, static_cast<int>(list.size()) - 1))].id;
}

}  // namespace

void EditorApp::startGameBuild(bool runAfter, bool scriptsJustBuilt) {
    if (!projectOpen_ || gameBuildState_ == 1) return;
    windowOpen("BuildSettings") = true;
    const GamePlatform platform = targetPlatform(buildTarget_);
    const ToolchainStatus toolchain = toolchains().get(platform);
    if (platform != hostPlatform() && !toolchain.available) {
        logError("{}", trf("{} builds are not available here: {}", platformInfo(platform).name, toolchain.checked ? toolchain.summary : tr("still checking...")));
        return;
    }
    if (runAfter && platform != hostPlatform()) {
        logWarn("{}", trf("Build And Run starts games only for this machine; the {} build is only built.", platformInfo(platform).name));
        runAfter = false;
    }
    // The build takes what is on disk: save first, compile changed scripts first.
    scenes_.runOrAskToSave([this, runAfter, scriptsJustBuilt] {
        savePrefabIfChanged();
        refreshAssets();  // imports changed models
        if (buildState_ == 1 || (!scriptsJustBuilt && scriptsOutdated())) {
            buildAfterScripts_ = true;
            runAfterBuild_ = runAfter;
            if (buildState_ != 1) startScriptBuild();
            logInfo("{}", tr("Game build waits for the script build..."));
            return;
        }
        if (gameBuildThread_.joinable()) gameBuildThread_.join();
        GameBuildInput input;
        input.project = project_;
        input.platform = targetPlatform(buildTarget_);
        input.serverOnly = serverOnlyBuild_;
        input.engineDir = options_.engineDir;
        input.toolchain = toolchains().get(input.platform);
        input.runtimeBinDir = options_.binDir;
        input.engineManagedDir = options_.managedDir;
        input.shaderDir = options_.shaderDir;
        input.outputDir = project_.buildsDir();
        input.startScene = startupScenePath();
        input.packageRequest = [this](const std::string& package, const std::string& json) { return packageRequest(package, json); };
        // the packages loaded now take part (their list does not change while a game builds)
        std::vector<EditorPackage*> builders;
        for (ActivePackage& m : editorPackages_)
            if (!m.faulted && m.module) builders.push_back(m.module.get());
        const std::filesystem::path projectRoot = project_.root;
        input.packageContent = [builders, projectRoot](const std::filesystem::path& content, bool client, bool server, int& files, std::string* error) {
            for (EditorPackage* package : builders) {
                EditorPackage::BuildContent build;
                build.projectRoot = projectRoot;
                build.content = content;
                build.client = client;
                build.server = server;
                build.log = [](const std::string& line) { logInfo("{}", line); };
                if (!package->buildContent(build, error)) return false;
                files += build.files;
            }
            return true;
        };
        runAfterBuild_ = runAfter;
        gameBuildState_ = 1;
        gameBuildError_.clear();
        if (runAfter) stopGame();  // the old executables are replaced
        logInfo("{}", trf("Building {}...", project_.name));
        gameBuildThread_ = std::thread([this, input] {
            GameBuildOutput output;
            std::string error;
            bool ok = buildGame(input, output, [](const std::string& line) { logInfo("{}", line); }, &error);
            gameBuildError_ = error;
            gameBuildState_ = ok ? 2 : 3;
        });
    });
}

void EditorApp::onGameBuildFinished(bool ok) {
    struct RunWaiters {  // tool calls waiting for the build (game_build)
        EditorApp* app;
        bool ok;
        ~RunWaiters() {
            auto waiters = std::move(app->afterGameBuild_);
            app->afterGameBuild_.clear();
            for (auto& w : waiters) w(ok);
        }
    } runWaiters{this, ok};
    if (!ok) {
        logError("{}", trf("Game build failed: {}", gameBuildError_));
        runAfterBuild_ = false;
        return;
    }
    const GamePlatform platform = targetPlatform(buildTarget_);
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), platform);
    logInfo("{}", trf("Game built: {}", pathToUtf8(out.folder)));
    if (platform == GamePlatform::Linux && hostPlatform() == GamePlatform::Windows)
        logInfo("{}", tr("Linux: copy the folder to the server, then chmod +x the executables (the .NET 8 runtime must be installed there)."));
    forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::GameBuilt); });
    if (runAfterBuild_) {
        runAfterBuild_ = false;
        // A singleplayer game has no server to start: its client runs one (at least one client then).
        const bool dedicated = project_.settings.player.hasDedicatedServer();
        if (dedicated) runServer();
        for (int i = 0; i < std::max(settings_.runClients, dedicated ? 0 : 1); ++i)
            runClient(static_cast<size_t>(i) < settings_.runClientGraphics.size() ? settings_.runClientGraphics[static_cast<size_t>(i)] : std::string());
    }
}

void EditorApp::runServer() {
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), hostPlatform());
    std::error_code ec;
    if (out.serverExe.empty()) {
        logWarn("{}", tr("A singleplayer game has no dedicated server: its client runs the server (Project Settings > Player > Game type)."));
        return;
    }
    if (!fs::exists(out.serverExe, ec)) {
        logWarn("{}", tr("No game build yet: Build > Build game."));
        return;
    }
    for (const RunningGame& g : running_)
        if (g.server) {
            logWarn("{}", tr("The server is already running."));
            return;
        }
    RunningGame game;
    game.label = tr("Server");
    game.server = true;
    game.process = std::make_unique<ChildProcess>();
    std::string error;
    // the background: no console window, its output kept for game_log (docs/design/agent-mode.md)
    std::function<void(std::string_view)> capture;
    if (gameInBackground_ || options_.background) {
        game.log = std::make_shared<GameLog>();
        capture = [log = game.log](std::string_view line) {
            std::lock_guard lock(log->mutex);
            log->lines.emplace_back(line);
            while (log->lines.size() > 4000) log->lines.pop_front();
        };
    }
    if (!game.process->start(out.serverExe, {}, out.serverExe.parent_path(), !capture, &error, capture)) {
        logError("{}", trf("Cannot start {}: {}", pathToUtf8(out.serverExe.filename()), error));
        return;
    }
    logInfo("{}", trf("Server started (UDP port {}).", project_.settings.get<NetworkSettings>().port));
    running_.push_back(std::move(game));
}

void EditorApp::runClient(const std::string& graphics) {
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), hostPlatform());
    std::error_code ec;
    if (!fs::exists(out.clientExe, ec)) {
        logWarn("{}", tr("No game build yet: Build > Build game."));
        return;
    }
    int clients = 0;
    for (const RunningGame& g : running_) clients += g.server ? 0 : 1;
    RunningGame game;
    game.label = graphics.empty() ? trf("Client {}", clients + 1) : trf("Client {} ({})", clients + 1, tr(clientGraphics(graphics).label));
    game.process = std::make_unique<ChildProcess>();
    std::string error;
    // Multiplayer: to the server started here. Singleplayer / both: as a player starts it (Player >
    // Start mode: a local game or the game's menu).
    std::vector<std::string> args;
    if (project_.settings.player.gameType == GameType::Multiplayer)
        args = {"--connect", std::format("127.0.0.1:{}", project_.settings.get<NetworkSettings>().port)};
    for (size_t from = 0; from < graphics.size();) {  // "--rhi=vulkan --tier=compat" -> two arguments
        const size_t space = graphics.find(' ', from);
        const std::string arg = graphics.substr(from, space == std::string::npos ? std::string::npos : space - from);
        if (!arg.empty()) args.push_back(arg);
        if (space == std::string::npos) break;
        from = space + 1;
    }
    // the background: no window (offscreen frames), silent, an automation endpoint for build_client_*, its own log file
    if (gameInBackground_ || options_.background) {
        const fs::path folder = project_.libraryDir() / "Automation" / "clients";
        std::error_code mk;
        fs::create_directories(folder, mk);
        game.clientIndex = clients;
        game.automationFile = folder / ("client" + std::to_string(clients) + ".json");
        game.logFile = folder / ("client" + std::to_string(clients) + ".log");
        fs::remove(game.automationFile, mk);
        args.insert(args.end(), {"--background", "--automation", pathToUtf8(game.automationFile), "--log-file", pathToUtf8(game.logFile)});
        game.log = std::make_shared<GameLog>();
    }
    std::function<void(std::string_view)> capture;
    if (game.log)
        capture = [log = game.log](std::string_view line) {
            std::lock_guard lock(log->mutex);
            log->lines.emplace_back(line);
            while (log->lines.size() > 4000) log->lines.pop_front();
        };
    if (!game.process->start(out.clientExe, args, out.clientExe.parent_path(), false, &error, capture)) {
        logError("{}", trf("Cannot start {}: {}", pathToUtf8(out.clientExe.filename()), error));
        return;
    }
    if (game.clientIndex >= 0) {
        std::lock_guard lock(clientEndpointsMutex_);
        clientEndpoints_[game.clientIndex] = game.automationFile;
    }
    running_.push_back(std::move(game));
}

void EditorApp::stopGame() {
    for (RunningGame& g : running_) g.process->terminate();
    running_.clear();
    std::lock_guard lock(clientEndpointsMutex_);
    clientEndpoints_.clear();
}

void EditorApp::rebuildEditorFromSource() {
    if (options_.background) {  // a console window would pop up, and the agent's editor would close
        blockedAction("Rebuild the editor from source (it opens a console window): close the editor with editor_quit, then run build.bat");
        return;
    }
    // The running editor.exe cannot be overwritten, so: write a small script that waits for
    // this editor to close, runs build.bat (engine + editor) and starts the new editor with
    // the same project; then quit.
#ifdef _WIN32
    fs::path script = options_.userDir / "rebuild-editor.bat";
    std::error_code ec;
    fs::create_directories(options_.userDir, ec);
    {
        std::ofstream out(script, std::ios::binary | std::ios::trunc);
        out << "@echo off\r\n"
            << "title Multi Engine - rebuilding the editor\r\n"
            << "cd /d " << quoted(options_.engineDir) << "\r\n"
            // every editor.exe: the build overwrites the editor's files, which another editor (e.g. one an AI assistant
            // runs in the background) keeps open too
            << "echo Waiting for every editor to close (also one in the background: editor_quit)...\r\n"
            << ":wait\r\n"
            << "tasklist /FI \"IMAGENAME eq editor.exe\" 2>nul | find /I \"editor.exe\" >nul && (timeout /t 1 /nobreak >nul & goto wait)\r\n"
            << "call build.bat editor" << (projectOpen_ ? " --project " + quoted(project_.root) : std::string()) << "\r\n"
            << "if errorlevel 1 (echo. & echo Build failed - see above. & pause)\r\n";
    }
    launchDetached("start \"Multi Engine build\" " + quoted(script));
    logInfo("{}", tr("Rebuilding the editor: it closes now and starts again when the build is done."));
    quit_ = true;
#else
    logInfo("{}", tr("Rebuild the editor with CMake in the engine folder (cmake --build)."));
#endif
}

// ============================================================================ window

void EditorApp::drawBuildSettings() {
    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Build Settings", "BuildSettings").c_str(), &windowOpen("BuildSettings"))) {
        ImGui::End();
        return;
    }
    undoService().bind(*buildUndo_);
    const bool building = gameBuildState_ == 1 || buildAfterScripts_;
    std::error_code ec;

    // ---- platforms (left) and their status (right)
    ImGui::SeparatorText(tr("Platform"));
    if (ImGui::BeginChild("platforms", ImVec2(180, 130), ImGuiChildFlags_Borders)) {
        const auto& list = gamePlatforms();
        for (size_t i = 0; i < list.size(); ++i) {
            const bool host = list[i].id == hostPlatform();
            std::string label = std::string(list[i].name) + (host ? std::string("  ") + tr("(this PC)") : std::string());
            if (ImGui::Selectable(label.c_str(), buildTarget_ == static_cast<int>(i))) buildTarget_ = static_cast<int>(i);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    const GamePlatform platform = targetPlatform(buildTarget_);
    const PlatformInfo& info = platformInfo(platform);
    ImGui::BeginGroup();
    ToolchainStatus status = toolchains().get(platform);
    ImGui::Text("%s", info.name);
    if (!status.checked) {
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Checking the tools for this platform..."));
    } else if (status.available) {
        ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("Ready"));
        ImGui::TextDisabled("%s", status.summary.c_str());
    } else {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Not available on this machine"));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 420);
        ImGui::TextDisabled("%s", status.summary.c_str());
        if (!status.help.empty()) ImGui::TextWrapped("%s", status.help.c_str());
        ImGui::PopTextWrapPos();
    }
    if (platform != hostPlatform() && status.checked && ui::smallButton(tr("Check again"))) toolchains().get(platform, true);
    ImGui::EndGroup();

    ImGui::SeparatorText(tr("Options"));
    const PlayerSettings& player = project_.settings.player;
    const bool dedicated = player.hasDedicatedServer();
    if (!dedicated) serverOnlyBuild_ = false;
    ImGui::BeginDisabled(!dedicated);
    ImGui::Checkbox(tr("Dedicated server only"), &serverOnlyBuild_);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Builds only <Game>Server (no client, no renderer): what a Linux server machine needs."));
    ImGui::TextDisabled("%s", trf("Game name: {}  |  version {}  (Project Settings > Player)", project_.productName(), player.version).c_str());
    const char* typeText = player.gameType == GameType::Singleplayer ? tr("Singleplayer: only the client, which runs the server itself.")
                           : player.gameType == GameType::Both       ? tr("Both: the client with a local server, and a dedicated server.")
                                                                     : tr("Multiplayer: a dedicated server and the client.");
    ImGui::TextDisabled("%s", typeText);
    if (clientContainsServerCode(project_) && !serverOnlyBuild_) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX());
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s",
                           tr("The server's code (Game.Server.dll, the packages' server parts) goes to the players with the client: anyone can read it. "
                              "Keep secrets (API keys, passwords) out of the code; a dedicated server reads them from its own configuration."));
        ImGui::PopTextWrapPos();
    }

    // ---- build
    ImGui::SeparatorText(tr("Build"));
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), platform);
    const fs::path& firstExe = dedicated ? out.serverExe : out.clientExe;
    const bool built = fs::exists(firstExe, ec) && (serverOnlyBuild_ || fs::exists(out.clientExe, ec));
    ImGui::TextDisabled("%s", pathToUtf8(out.folder).c_str());
    ImGui::BeginDisabled(building || !status.available);
    if (ui::button(building ? tr("Building...") : tr("Build"), ui::Icon::None, nullptr, false, 120)) startGameBuild(false);
    ImGui::SameLine();
    ImGui::BeginDisabled(platform != hostPlatform());
    if (ui::button(tr("Build And Run (Ctrl+B)"))) startGameBuild(true);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("Open folder"))) {
        fs::create_directories(project_.buildsDir(), ec);
        revealInFileManager(built ? out.folder : project_.buildsDir());
    }
    if (built) ImGui::TextDisabled("%s", trf("Last build: {}", formatFileTime(fs::last_write_time(firstExe, ec))).c_str());

    // ---- run (this machine only)
    ImGui::SeparatorText(tr("Run on this PC"));
    GameBuildOutput local = gameBuildPaths(project_, project_.buildsDir(), hostPlatform());
    const bool localBuilt = (!dedicated || fs::exists(local.serverExe, ec)) && fs::exists(local.clientExe, ec);
    ImGui::TextDisabled("%s", trf("UDP port {}, {} Hz, view distance {:.0f} m (Project Settings > Network)", project_.settings.get<NetworkSettings>().port,
                                  project_.settings.get<NetworkSettings>().tickRate, project_.settings.get<NetworkSettings>().interestRadius)
                                  .c_str());
    ImGui::SetNextItemWidth(120);
    if (ui::sliderInt(tr("Clients with Build And Run"), &settings_.runClients, 0, 8, "%d", 0, 64)) saveSettings();
    // the graphics API of each client: e.g. one on Vulkan and one on WebGPU (Direct3D 11) on the same server
    const bool webgpuPackage = packages_.enabled("me.graphics.webgpu");
    auto graphicsCombo = [&](const char* id, std::string& flags) {
        bool changed = false;
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo(id, tr(clientGraphics(flags).label))) {
            for (const ClientGraphics& g : kClientGraphics) {
                ImGui::BeginDisabled(g.webgpu && !webgpuPackage);
                if (ImGui::Selectable(tr(g.label), flags == g.flags)) {
                    flags = g.flags;
                    changed = true;
                }
                ImGui::EndDisabled();
            }
            ImGui::EndCombo();
        }
        return changed;
    };
    if (ImGui::TreeNode(tr("Graphics of the clients"))) {
        const int shown = std::max(settings_.runClients, 1);
        if (settings_.runClientGraphics.size() < static_cast<size_t>(shown)) settings_.runClientGraphics.resize(static_cast<size_t>(shown));
        for (int i = 0; i < shown; ++i) {
            ImGui::PushID(i);
            if (graphicsCombo(trf("Client {}", i + 1).c_str(), settings_.runClientGraphics[static_cast<size_t>(i)])) saveSettings();
            ImGui::PopID();
        }
        ui::hint(webgpuPackage ? tr("The flags are --rhi / --tier of the game client; F3 in a client shows what it draws with and why.")
                               : tr("WebGPU needs the package Graphics (WebGPU) (Package Manager) and a new build."));
        ImGui::TreePop();
    }
    ImGui::BeginDisabled(!localBuilt || building);
    ImGui::BeginDisabled(!dedicated);
    if (ui::button(tr("Run server"))) runServer();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("+ client"))) runClient(addClientGraphics_);
    ImGui::SameLine();
    graphicsCombo("##addClientGraphics", addClientGraphics_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(running_.empty());
    if (ui::button(tr("Stop all"))) stopGame();
    ImGui::EndDisabled();
    for (size_t i = 0; i < running_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", running_[i].label.c_str());
        ImGui::SameLine();
        if (ui::smallButton(tr("stop"))) running_[i].process->terminate();
        ImGui::PopID();
    }
    if (running_.empty())
        ui::hint(dedicated ? tr("Nothing running. Clients connect to 127.0.0.1; on other PCs: <Game>.exe --connect <server IP>")
                           : tr("Nothing running. A singleplayer client runs its own server."));
    ImGui::End();
}

}  // namespace me::editor
