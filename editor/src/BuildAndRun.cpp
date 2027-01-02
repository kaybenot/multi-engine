// Build Settings: packaging the game (server + client) for a platform, starting it, rebuilding
// the editor.
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <future>
#include <map>

#include "BuildSettingsPanel.h"
#include "EditorApp.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"
#include "me/core/Log.h"
#include "me/netcode/NetworkSettings.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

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

    ToolchainStatus get(GamePlatform p, const fs::path& engineDir, bool recheck = false) {
        std::lock_guard lock(mutex);
        if (recheck) done.erase(p);
        if (auto it = done.find(p); it != done.end()) return it->second;
        auto it = pending.find(p);
        if (it == pending.end()) {
            pending.emplace(p, std::async(std::launch::async, [p, engineDir] { return checkToolchain(p, engineDir); }));
            return {};
        }
        if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
        ToolchainStatus s = it->second.get();
        pending.erase(it);
        done[p] = s;
        return s;
    }

    // For a build that was asked for before the panel had the answer (an AI assistant's game_build).
    ToolchainStatus wait(GamePlatform p, const fs::path& engineDir) {
        ToolchainStatus s = get(p, engineDir);
        if (s.checked) return s;
        {
            std::lock_guard lock(mutex);
            if (auto it = pending.find(p); it != pending.end()) it->second.wait();
        }
        return get(p, engineDir);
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
    if (!projectOpen_ || build_.game.job.running()) return;
    windowOpen("BuildSettings") = true;
    const GamePlatform platform = targetPlatform(build_.game.target);
    build_.game.error.clear();
    if (platform != hostPlatform()) {
        const ToolchainStatus toolchain = toolchains().wait(platform, options_.engineDir);
        if (!toolchain.available) {
            build_.game.error = trf("{} builds are not available here: {}", platformInfo(platform).name, toolchain.summary);
            logError("{}", build_.game.error);
            if (!toolchain.help.empty()) logInfo("{}", toolchain.help);
            return;
        }
    }
    if (runAfter && platform != hostPlatform() && platform != GamePlatform::Web) {
        logWarn("{}", trf("Build And Run starts games only for this machine; the {} build is only built.", platformInfo(platform).name));
        runAfter = false;
    }
    // The build takes what is on disk: save first (the windows that edit a file, then the scene), compile changed scripts first.
    if (codeEditor_.hasUnsaved()) logWarn("{}", tr("Scripts with unsaved changes in the code editor are built as they were saved last."));
    auto build = [this, runAfter, scriptsJustBuilt] {
        inspector_.savePrefabFile();
        refreshAssets();  // imports changed models
        if (build_.scripts.job.running() || (!scriptsJustBuilt && scriptsOutdated())) {
            build_.game.afterScripts = true;
            build_.game.runAfter = runAfter;
            if (!build_.scripts.job.running()) startScriptBuild();
            logInfo("{}", tr("Game build waits for the script build..."));
            return;
        }
        GameBuildInput input;
        input.project = project_;
        build_.game.built = build_.game.target;
        input.platform = targetPlatform(build_.game.built);
        input.serverOnly = build_.game.serverOnly;
        input.engineDir = options_.engineDir;
        input.toolchain = toolchains().get(input.platform, options_.engineDir);
        input.runtimeBinDir = options_.binDir;
        input.engineManagedDir = options_.managedDir;
        input.shaderDir = options_.shaderDir;
        input.outputDir = project_.buildsDir();
        if (const AssetInfo* icon = project_.settings.player.icon ? assets_.find(project_.settings.player.icon) : nullptr) input.icon = icon->path;
        input.startScene = maps_.startupScene();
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
        build_.game.runAfter = runAfter;
        build_.game.error.clear();
        if (runAfter) stopGame();  // the old executables are replaced
        logInfo("{}", trf("Building {}...", project_.name));
        build_.game.job.start([this, input] {
            GameBuildOutput output;
            std::string error;
            const bool ok = buildGame(input, output, [](const std::string& line) { logInfo("{}", line); }, &error);
            build_.game.error = error;  // read after the job's result was taken
            return ok;
        });
    };
    runOrAskToSaveDocuments([this, build = std::move(build)] { scenes_.runOrAskToSave(build); });
}

void EditorApp::onGameBuildFinished(bool ok) {
    struct RunWaiters {  // tool calls waiting for the build (game_build)
        EditorApp* app;
        bool ok;
        ~RunWaiters() { app->build_.game.notify(ok); }
    } runWaiters{this, ok};
    if (!ok) {
        logError("{}", trf("Game build failed: {}", build_.game.error));
        build_.game.runAfter = false;
        return;
    }
    const GamePlatform platform = targetPlatform(build_.game.built);
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), platform);
    logInfo("{}", trf("Game built: {}", pathToUtf8(out.folder)));
    if (platform == GamePlatform::Linux && hostPlatform() == GamePlatform::Windows)
        logInfo("{}", tr("Linux: copy the folder to the server, then chmod +x the executables (the .NET 11 runtime must be installed there)."));
    if (platform == GamePlatform::Web)
        logInfo("{}", tr("Web: put the game's folder on a web server. To try it on this computer: Build Settings > Open in the browser."));
    if (platform == GamePlatform::Web && project_.settings.player.webThreads)
        logInfo("{}", tr("Web: threads need a server that sends the COOP and COEP headers (Open in the browser does)."));
    forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::GameBuilt); });
    if (build_.game.runAfter) {
        build_.game.runAfter = false;
        if (platform == GamePlatform::Web) {
            runWebGame();
            return;
        }
        // A singleplayer game has no server to start: its client runs one (at least one client then).
        const bool dedicated = project_.settings.player.hasDedicatedServer();
        if (dedicated) runServer();
        for (int i = 0; i < std::max(settings_.runClients, dedicated ? 0 : 1); ++i)
            runClient(static_cast<size_t>(i) < settings_.runClientGraphics.size() ? settings_.runClientGraphics[static_cast<size_t>(i)] : std::string());
    }
}

// The web build on a small web server of this computer (Engine.Tools serve), which opens the browser.
void EditorApp::runWebGame() {
    const fs::path site = gameBuildPaths(project_, project_.buildsDir(), GamePlatform::Web).clientExe.parent_path();
    std::error_code ec;
    if (!fs::exists(site / "index.html", ec)) {
        logWarn("{}", tr("No game build yet: Build > Build game."));
        return;
    }
    const std::string label = tr("Web server");
    for (RunningGame& g : build_.running)  // (one that runs may serve another build)
        if (g.label == label) g.process->terminate();
    RunningGame game;
    game.label = label;
    game.process = std::make_unique<ChildProcess>();
    game.log = std::make_shared<GameLog>();
    std::vector<std::string> args = {"serve", pathToUtf8(site)};
    if (!build_.game.inBackground && !options_.background) args.push_back("--open");
#ifdef _WIN32
    const fs::path program = options_.engineDir / "bin" / "tools" / "Engine.Tools.exe";
#else
    const fs::path program = "/bin/sh";  // (dotnet is found in PATH)
    args = {"-c", "exec " + engineToolsCommand(options_.engineDir, args)};
#endif
    auto capture = [log = game.log](std::string_view line) {
        logInfo("[web] {}", line);
        std::lock_guard lock(log->mutex);
        log->lines.emplace_back(line);
        while (log->lines.size() > 4000) log->lines.pop_front();
    };
    std::string error;
    if (!game.process->start(program, args, site, false, &error, capture)) {
        logError("{}", trf("Cannot start {}: {}", "Engine.Tools serve", error));
        return;
    }
    build_.addRunning(std::move(game));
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
    for (const RunningGame& g : build_.running)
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
    if (build_.game.inBackground || options_.background) {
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
    build_.addRunning(std::move(game));
}

void EditorApp::runClient(const std::string& graphics) {
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir(), hostPlatform());
    std::error_code ec;
    if (!fs::exists(out.clientExe, ec)) {
        logWarn("{}", tr("No game build yet: Build > Build game."));
        return;
    }
    int clients = 0;
    for (const RunningGame& g : build_.running) clients += g.server ? 0 : 1;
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
    if (build_.game.inBackground || options_.background) {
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
    build_.addRunning(std::move(game));
}

void EditorApp::stopGame() {
    build_.stopRunning();
}

// ============================================================================ window

json BuildSettingsPanel::state() const {
    BuildService& build = context_.build;
    const EditorSettings& settings = context_.settings;
    return json{{"target", build.game.target},
                {"serverOnly", build.game.serverOnly},
                {"runClients", settings.runClients},
                {"graphics", settings.runClientGraphics}};
}

void BuildSettingsPanel::restore(const json& j) {
    BuildService& build = context_.build;
    EditorSettings& settings = context_.settings;
    build.game.target = j.value("target", build.game.target);
    build.game.serverOnly = j.value("serverOnly", build.game.serverOnly);
    settings.runClients = j.value("runClients", settings.runClients);
    settings.runClientGraphics = j.value("graphics", settings.runClientGraphics);
    context_.editor.saveEditorSettings();
}

void BuildSettingsPanel::draw() {
    BuildService& build = context_.build;
    EditorSettings& settings = context_.settings;
    const Project& project = context_.editor.project();
    const NetworkSettings network = context_.editor.projectSettings().get<NetworkSettings>();
    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Build Settings", "BuildSettings").c_str(), &context_.editor.windowOpen("BuildSettings"))) {
        ImGui::End();
        return;
    }
    undoService().bind(undo_);
    const bool building = build.game.busy();
    std::error_code ec;

    // ---- platforms (left) and their status (right)
    ImGui::SeparatorText(tr("Platform"));
    if (ImGui::BeginChild("platforms", ImVec2(180, 130), ImGuiChildFlags_Borders)) {
        const auto& list = gamePlatforms();
        for (size_t i = 0; i < list.size(); ++i) {
            const bool host = list[i].id == hostPlatform();
            std::string label = std::string(list[i].name) + (host ? std::string("  ") + tr("(this PC)") : std::string());
            if (ImGui::Selectable(label.c_str(), build.game.target == static_cast<int>(i))) build.game.target = static_cast<int>(i);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    const GamePlatform platform = targetPlatform(build.game.target);
    const PlatformInfo& info = platformInfo(platform);
    ImGui::BeginGroup();
    ToolchainStatus status = toolchains().get(platform, context_.options.engineDir);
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
    if (platform != hostPlatform() && status.checked && ui::smallButton(tr("Check again"))) toolchains().get(platform, context_.options.engineDir, true);
    ImGui::EndGroup();

    ImGui::SeparatorText(tr("Options"));
    const PlayerSettings& player = context_.editor.projectSettings().player;
    const bool dedicated = player.hasDedicatedServer();
    if (!dedicated) build.game.serverOnly = false;
    ImGui::BeginDisabled(!dedicated);
    ImGui::Checkbox(tr("Dedicated server only"), &build.game.serverOnly);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Builds only <Game>Server (no client, no renderer): what a Linux server machine needs."));
    ImGui::TextDisabled("%s", trf("Game name: {}  |  version {}  (Project Settings > Player)", project.productName(), player.version).c_str());
    const char* typeText = player.gameType == GameType::Singleplayer ? tr("Singleplayer: only the client, which runs the server itself.")
                           : player.gameType == GameType::Both       ? tr("Both: the client with a local server, and a dedicated server.")
                                                                     : tr("Multiplayer: a dedicated server and the client.");
    ImGui::TextDisabled("%s", typeText);
    if (clientContainsServerCode(project) && !build.game.serverOnly) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX());
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s",
                           tr("The server's code (Game.Server.dll, the packages' server parts) goes to the players with the client: anyone can read it. "
                              "Keep secrets (API keys, passwords) out of the code; a dedicated server reads them from its own configuration."));
        ImGui::PopTextWrapPos();
    }

    // ---- build
    ImGui::SeparatorText(tr("Build"));
    GameBuildOutput out = gameBuildPaths(project, project.buildsDir(), platform);
    const fs::path& firstExe = out.serverExe.empty() ? out.clientExe : out.serverExe;  // (a web build has no server)
    const bool built = fs::exists(firstExe, ec) && (build.game.serverOnly || fs::exists(out.clientExe, ec));
    ImGui::TextDisabled("%s", pathToUtf8(out.folder).c_str());
    ImGui::BeginDisabled(building || !status.available);
    if (ui::button(building ? tr("Building...") : tr("Build"), ui::Icon::None, nullptr, false, 120)) host_.buildGame(false);
    ImGui::SameLine();
    ImGui::BeginDisabled(platform != hostPlatform() && platform != GamePlatform::Web);
    if (ui::button(tr("Build And Run (Ctrl+B)"))) host_.buildGame(true);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("Open folder"))) {
        fs::create_directories(project.buildsDir(), ec);
        revealInFileManager(built ? out.folder : project.buildsDir());
    }
    if (platform == GamePlatform::Web) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!built || building);
        if (ui::button(tr("Open in the browser"))) host_.runWebGame();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("Plays the last build from a small web server on this computer (only this computer can reach it)."));
    }
    if (built) ImGui::TextDisabled("%s", trf("Last build: {}", formatFileTime(fs::last_write_time(firstExe, ec))).c_str());

    // ---- run (this machine only)
    ImGui::SeparatorText(tr("Run on this PC"));
    GameBuildOutput local = gameBuildPaths(project, project.buildsDir(), hostPlatform());
    const bool localBuilt = (!dedicated || fs::exists(local.serverExe, ec)) && fs::exists(local.clientExe, ec);
    ImGui::TextDisabled("%s", trf("UDP port {}, {} Hz, view distance {:.0f} m (Project Settings > Network)", network.port,
                                  network.tickRate, network.interestRadius)
                                  .c_str());
    ImGui::SetNextItemWidth(120);
    if (ui::sliderInt(tr("Clients with Build And Run"), &settings.runClients, 0, 8, "%d", 0, 64)) context_.editor.saveEditorSettings();
    // the graphics API of each client: e.g. one on Vulkan and one on WebGPU (Direct3D 11) on the same server
    const bool webgpuPackage = context_.editor.packages().enabled("me.graphics.webgpu");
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
        const int shown = std::max(settings.runClients, 1);
        if (settings.runClientGraphics.size() < static_cast<size_t>(shown)) settings.runClientGraphics.resize(static_cast<size_t>(shown));
        for (int i = 0; i < shown; ++i) {
            ImGui::PushID(i);
            if (graphicsCombo(trf("Client {}", i + 1).c_str(), settings.runClientGraphics[static_cast<size_t>(i)])) context_.editor.saveEditorSettings();
            ImGui::PopID();
        }
        ui::hint(webgpuPackage ? tr("The flags are --rhi / --tier of the game client; F3 in a client shows what it draws with and why.")
                               : tr("WebGPU needs the package Graphics (WebGPU) (Package Manager) and a new build."));
        ImGui::TreePop();
    }
    ImGui::BeginDisabled(!localBuilt || building);
    ImGui::BeginDisabled(!dedicated);
    if (ui::button(tr("Run server"))) host_.runServer();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("+ client"))) host_.runClient(build.game.addClientGraphics);
    ImGui::SameLine();
    graphicsCombo("##addClientGraphics", build.game.addClientGraphics);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(build.running.empty());
    if (ui::button(tr("Stop all"))) build.stopRunning();
    ImGui::EndDisabled();
    for (size_t i = 0; i < build.running.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", build.running[i].label.c_str());
        ImGui::SameLine();
        if (ui::smallButton(tr("stop"))) build.running[i].process->terminate();
        ImGui::PopID();
    }
    if (build.running.empty())
        ui::hint(dedicated ? tr("Nothing running. Clients connect to 127.0.0.1; on other PCs: <Game>.exe --connect <server IP>")
                           : tr("Nothing running. A singleplayer client runs its own server."));
    ImGui::End();
}

}  // namespace me::editor
