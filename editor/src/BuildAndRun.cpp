// Build & Run: packaging the game (server + client), starting it, rebuilding the editor.
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>

#include "EditorApp.h"
#include "ModelImporter.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

void EditorApp::startGameBuild(bool runAfter, bool scriptsJustBuilt) {
    if (!projectOpen_ || gameBuildState_ == 1) return;
    showBuild_ = true;
    // The build takes what is on disk: save first, compile changed scripts first.
    runOrAskToSave([this, runAfter, scriptsJustBuilt] {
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
        input.runtimeBinDir = options_.binDir;
        input.engineManagedDir = options_.managedDir;
        input.shaderDir = options_.shaderDir;
        input.outputDir = project_.buildsDir();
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
    if (!ok) {
        logError("{}", trf("Game build failed: {}", gameBuildError_));
        runAfterBuild_ = false;
        return;
    }
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir());
    logInfo("{}", trf("Game built: {}", pathToUtf8(out.clientExe.parent_path().parent_path())));
    git_.refresh();
    if (runAfterBuild_) {
        runAfterBuild_ = false;
        runServer();
        for (int i = 0; i < settings_.runClients; ++i) runClient();
    }
}

void EditorApp::runServer() {
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir());
    std::error_code ec;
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
    if (!game.process->start(out.serverExe, {}, out.serverExe.parent_path(), true, &error)) {
        logError("{}", trf("Cannot start {}: {}", pathToUtf8(out.serverExe.filename()), error));
        return;
    }
    logInfo("{}", trf("Server started (UDP port {}).", project_.port));
    running_.push_back(std::move(game));
}

void EditorApp::runClient() {
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir());
    std::error_code ec;
    if (!fs::exists(out.clientExe, ec)) {
        logWarn("{}", tr("No game build yet: Build > Build game."));
        return;
    }
    int clients = 0;
    for (const RunningGame& g : running_) clients += g.server ? 0 : 1;
    RunningGame game;
    game.label = trf("Client {}", clients + 1);
    game.process = std::make_unique<ChildProcess>();
    std::string error;
    std::vector<std::string> args = {"--connect", std::format("127.0.0.1:{}", project_.port)};
    if (!game.process->start(out.clientExe, args, out.clientExe.parent_path(), false, &error)) {
        logError("{}", trf("Cannot start {}: {}", pathToUtf8(out.clientExe.filename()), error));
        return;
    }
    running_.push_back(std::move(game));
}

void EditorApp::stopGame() {
    for (RunningGame& g : running_) g.process->terminate();
    running_.clear();
}

void EditorApp::rebuildEditorFromSource() {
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
            << "echo Waiting for the editor to close...\r\n"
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

void EditorApp::drawBuildWindow() {
    if (!ImGui::Begin(windowTitle("Build & run", "Build").c_str(), &showBuild_)) {
        ImGui::End();
        return;
    }
    const bool building = gameBuildState_ == 1 || buildAfterScripts_;
    GameBuildOutput out = gameBuildPaths(project_, project_.buildsDir());
    std::error_code ec;
    const bool built = fs::exists(out.serverExe, ec) && fs::exists(out.clientExe, ec);

    ImGui::SeparatorText(tr("Game build"));
    ImGui::TextDisabled("%s", pathToUtf8(out.clientExe.parent_path().parent_path()).c_str());
    ImGui::BeginDisabled(building);
    if (ImGui::Button(building ? tr("Building...") : tr("Build (Ctrl+Shift+B)"))) startGameBuild(false);
    ImGui::SameLine();
    if (ImGui::Button(tr("Build and run (F7)"))) startGameBuild(true);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Open folder"))) {
        fs::create_directories(project_.buildsDir(), ec);
        revealInFileManager(built ? out.clientExe.parent_path().parent_path() : project_.buildsDir());
    }
    if (built) {
        ImGui::TextDisabled("%s", trf("Last build: {}", formatFileTime(fs::last_write_time(out.clientExe, ec))).c_str());
    }

    ImGui::SeparatorText(tr("Server"));
    int port = project_.port;
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputInt(tr("UDP port"), &port, 0) && port > 0 && port < 65536) project_.port = static_cast<uint16_t>(port);
    if (ImGui::IsItemDeactivatedAfterEdit()) project_.save();
    ImGui::TextDisabled("%s", trf("Tick rate {} Hz, view distance {:.0f} m (Play settings)", project_.tickRate, project_.interestRadius).c_str());

    ImGui::SeparatorText(tr("Run"));
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderInt(tr("Clients with Build and run"), &settings_.runClients, 0, 8)) saveSettings();
    ImGui::BeginDisabled(!built || building);
    if (ImGui::Button(tr("Run server"))) runServer();
    ImGui::SameLine();
    if (ImGui::Button(tr("+ client"))) runClient();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(running_.empty());
    if (ImGui::Button(tr("Stop all"))) stopGame();
    ImGui::EndDisabled();
    for (size_t i = 0; i < running_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", running_[i].label.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("stop"))) running_[i].process->terminate();
        ImGui::PopID();
    }
    if (running_.empty()) ImGui::TextDisabled("%s", tr("Nothing running. Clients connect to 127.0.0.1; on other PCs: <Game>.exe --connect <server IP>"));
    ImGui::End();
}

}  // namespace me::editor
