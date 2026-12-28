// Building C++ from the editor: Tools > Build Tools and the tools build_environment, engine_rebuild, packages_build.
//
// What can be built without leaving the editor:
//   - C++ of project packages (PackageBuild.cpp): compiled against the engine's SDK and loaded at once, unless the
//     package's library is in use already (then it waits for the next start: a loaded library is never replaced);
//   - the engine itself (its packages, the editor): the running editor's files cannot be overwritten, so the editor
//     writes a script that waits for it to close, runs build.bat in the asked configuration and starts the editor
//     again with the same project. The build's output goes to a log in the user folder; the editor that comes back
//     reads the result (readEngineRebuildResult) and puts the compiler's errors into the Console, so a failed build is
//     not a closed editor and a console window to read: the previous build starts again and says what went wrong.
//
// The build tools (compiler, CMake, Ninja, .NET SDK, the engine's SDK) are looked up the way build.bat and
// scripts/build-package.bat find them, so "found" here means those scripts will work.
#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>

#include <imgui.h>

#include "EditorApp.h"
#include "DotNetSdk.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

// The first output line of a command that ended with 0 ("" otherwise): where.exe / which / --version.
std::string firstLineOf(const std::string& command) {
    std::string first;
    const int rc = runCaptured(command, [&](std::string_view line) {
        if (first.empty() && !line.empty()) first = std::string(line);
    });
    while (!first.empty() && (first.back() == '\r' || first.back() == '\n' || first.back() == ' ')) first.pop_back();
    return rc == 0 ? first : std::string();
}

std::string onPath(const char* program) {
#ifdef _WIN32
    return firstLineOf(std::string("where.exe ") + program);
#else
    return firstLineOf(std::string("which ") + program);
#endif
}

// Build logs come in the console's code page: what is not ASCII becomes '?', so a line is always valid UTF-8.
std::string asciiOnly(std::string_view line) {
    std::string out(line);
    for (char& c : out)
        if (static_cast<unsigned char>(c) >= 0x80 || (static_cast<unsigned char>(c) < 0x20 && c != '\t')) c = '?';
    return out;
}

bool isErrorLine(std::string_view line) {
    return line.find(": error") != std::string_view::npos || line.find("error MSB") != std::string_view::npos ||
           line.find("CMake Error") != std::string_view::npos || line.find("FAILED:") != std::string_view::npos ||
           line.find("ERROR:") != std::string_view::npos;
}

}  // namespace

// ============================================================================ the build tools on this computer

bool EditorApp::engineHasSources() const {
    std::error_code ec;
#ifdef _WIN32
    const char* script = "build.bat";
#else
    const char* script = "build.sh";
#endif
    return installedEngineDir().empty() && fs::exists(options_.engineDir / script, ec);
}

void EditorApp::checkBuildEnvironment() {
    BuildEnvironment env;
    env.checked = true;
    std::error_code ec;
#ifdef _WIN32
    // the compiler: in this process's environment already, or a Visual Studio / Build Tools with the C++ tools
    // (the scripts call its vcvars64.bat)
    std::string vs;
    std::string cl = onPath("cl");
    if (cl.empty()) {
        std::string programFiles = "C:\\Program Files (x86)";
        if (const char* pf = std::getenv("ProgramFiles(x86)"); pf && *pf) programFiles = pf;
        const fs::path vswhere = fs::path(programFiles) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        if (fs::exists(vswhere, ec))
            vs = firstLineOf(quoted(vswhere) + " -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath");
    }
    env.compiler = !cl.empty() || !vs.empty();
    env.tools.push_back({"MSVC (C++)", !cl.empty() ? cl : !vs.empty() ? vs
                                           : "not found: install \"Build Tools for Visual Studio 2022\" with the workload \"Desktop development with C++\" "
                                             "(winget install Microsoft.VisualStudio.2022.BuildTools)",
                         env.compiler});
    // CMake and Ninja: the ones Visual Studio brings are preferred by the scripts
    fs::path vsCmake, vsNinja;
    if (!vs.empty()) {
        const fs::path base = fs::path(vs) / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake";
        if (fs::exists(base / "CMake" / "bin" / "cmake.exe", ec)) vsCmake = base / "CMake" / "bin" / "cmake.exe";
        if (fs::exists(base / "Ninja" / "ninja.exe", ec)) vsNinja = base / "Ninja" / "ninja.exe";
    }
    const std::string cmake = !vsCmake.empty() ? pathToUtf8(vsCmake) : onPath("cmake");
    const std::string ninja = !vsNinja.empty() ? pathToUtf8(vsNinja) : onPath("ninja");
#else
    const std::string cxx = onPath("c++");
    env.compiler = !cxx.empty();
    env.tools.push_back({"C++ compiler", env.compiler ? cxx : "not found: install g++ 13+ or clang 17+", env.compiler});
    const std::string cmake = onPath("cmake");
    const std::string ninja = onPath("ninja");
#endif
    env.cmake = !cmake.empty();
    env.tools.push_back({"CMake", env.cmake ? cmake : "not found: install CMake 3.20 or newer (Visual Studio's C++ tools bring one)", env.cmake});
    env.tools.push_back({"Ninja", !ninja.empty() ? ninja : "not found: builds work without it, only slower", !ninja.empty(), false});
    const DotNetSdks sdks = findDotNetSdks();
    env.dotnet = sdks.enough();
    env.tools.push_back({".NET SDK", env.dotnet ? sdks.newest : dotNetSdkProblem(sdks) + " " + dotNetSdkUrl(), env.dotnet});
    const fs::path sdk = sdkCmakeDir();
    env.sdk = !sdk.empty();
    env.tools.push_back({"Engine SDK", env.sdk ? pathToUtf8(sdk.parent_path())
                                               : "not found: build the engine once (build.bat installs it into build\\<Config>\\sdk); packages with C++ need it",
                         env.sdk});
    buildEnv_ = std::move(env);
}

// ============================================================================ the engine's own rebuild

std::string EditorApp::engineRebuildBlocker() {
    if (!engineHasSources()) return "This is an installed engine without sources: there is nothing to rebuild.";
    if (!buildEnv_.checked) checkBuildEnvironment();
    std::string missing;
    for (const BuildEnvironment::Tool& t : buildEnv_.tools)
        if (t.needed && !t.found && t.name != "Engine SDK") missing += (missing.empty() ? "" : ", ") + t.name;
    if (!missing.empty()) return "Build tools are missing (" + missing + "): see build_environment / Tools > Build Tools.";
#ifndef _WIN32
    // Linux / macOS: a running program's files can be replaced, so other editors do not block the build
    return {};
#else
    // the build overwrites files every editor of this engine keeps open, so the script waits for all of them
    std::string others;
    std::error_code ec;
    if (!options_.sharedUserDir.empty()) {
        for (const auto& entry : fs::directory_iterator(options_.sharedUserDir / "instances", ec)) {
            if (entry.path().extension() != ".json") continue;
            int pid = 0;
            try { pid = std::stoi(entry.path().stem().string()); } catch (...) { continue; }
            if (pid == currentProcessId() || !processRunning(pid)) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const json j = json::parse(in, nullptr, false);
            const std::string project = j.is_object() ? j.value("project", std::string()) : std::string();
            others += (others.empty() ? "" : "; ") + ("process " + std::to_string(pid) + (project.empty() ? "" : " with " + project));
        }
    }
    if (!others.empty()) return "Another editor is running (" + others + "): the build would wait until it closes. Close it first (editor_quit).";
    return {};
#endif
}

void EditorApp::rebuildEngine(const std::string& config) {
#ifdef _WIN32
    // The running editor.exe cannot be overwritten, so: write a small script that waits for this editor to close, runs
    // build.bat (engine + editor) and starts the editor again with the same project; then quit. The script's output
    // is the log the next editor reads; a failed build starts this very build again, which then shows the errors.
    const bool debug = config == "Debug";
    const char* name = debug ? "Debug" : "Release";
    const fs::path script = options_.userDir / "rebuild-editor.bat";
    const fs::path log = options_.userDir / "rebuild-editor.log";
    const fs::path result = options_.userDir / "rebuild-editor.result";
    const fs::path built = options_.engineDir / "build" / name / "bin";
    std::error_code ec;
    fs::create_directories(options_.userDir, ec);
    fs::remove(result, ec);
    std::string args;
    if (projectOpen_) args += " --project " + quoted(project_.root);
    // an assistant's editor in the background comes back the same way: no window, its own user folder
    if (options_.background) args += " --background --user-dir " + quoted(options_.userDir);
    if (options_.background && options_.quitIdleMinutes >= 0)
        args += std::format(" --background-quit {:g}:{:g}", options_.quitIdleMinutes, agent_.quitLimits.disconnected);
    {
        std::ofstream out(script, std::ios::binary | std::ios::trunc);
        out << "@echo off\r\n"
            << "title Multi Engine - rebuilding the engine (" << name << ")\r\n"
            << "cd /d " << quoted(fs::path(options_.engineDir).make_preferred()) << "\r\n"
            // every editor.exe: the build overwrites the engine's files, which another editor keeps open too
            << "echo Waiting for the editor to close...\r\n"
            << ":wait\r\n"
            << "tasklist /FI \"IMAGENAME eq editor.exe\" 2>nul | find /I \"editor.exe\" >nul && (ping -n 2 127.0.0.1 >nul & goto wait)\r\n"
            << "echo Building the engine (" << name << "): a few minutes. The log: " << pathToUtf8(log) << "\r\n"
            << "call " << quoted((options_.engineDir / "build.bat").make_preferred()) << " " << (debug ? "debug" : "release") << " > " << quoted(log)
            << " 2>&1\r\n"
            << "set \"RC=%errorlevel%\"\r\n"
            << "> " << quoted(result) << " echo %RC% " << name << "\r\n"
            // the editor that comes back: the new build, or after a failure the one that ran (its files are whole:
            // what did not compile was not linked)
            << "set \"EXE=" << pathToUtf8((built / "editor.exe").make_preferred()) << "\"\r\n"
            << "if not exist \"%EXE%\" set \"EXE=" << pathToUtf8((built / name / "editor.exe").make_preferred()) << "\"\r\n"
            << "if not \"%RC%\"==\"0\" set \"EXE=" << pathToUtf8((options_.binDir / "editor.exe").make_preferred()) << "\"\r\n"
            << "if not \"%RC%\"==\"0\" (echo. & echo The build FAILED. The errors: & findstr /c:\": error\" /c:\"ERROR:\" /c:\"FAILED:\" " << quoted(log)
            << " & echo. & echo The editor starts again as it was built before and shows them in its Console.)\r\n"
            << "start \"\" \"%EXE%\"" << args << "\r\n"
            << "if not \"%RC%\"==\"0\" ping -n 15 127.0.0.1 >nul\r\n";
    }
    // on screen: a console window that says what happens; in the background nothing shows
    if (options_.background) launchDetached(quoted(script));
    else launchDetached("start \"Multi Engine build\" " + quoted(script));
    logInfo("{}", trf("Rebuilding the engine ({}): the editor closes now and starts again when the build is done.", name));
    quitAfter_ = 0.3f;  // an answer to engine_rebuild goes out first
#else
    // Linux / macOS: the same with a shell script and build.sh (bash: macOS's sh is no bash)
    const bool debug = config == "Debug";
    const char* name = debug ? "Debug" : "Release";
    const fs::path script = options_.userDir / "rebuild-editor.sh";
    const fs::path log = options_.userDir / "rebuild-editor.log";
    const fs::path result = options_.userDir / "rebuild-editor.result";
#ifdef __APPLE__
    const char* os = "macos";
#else
    const char* os = "linux";
#endif
    const fs::path built = options_.engineDir / "build" / (std::string(os) + "-" + (debug ? "debug" : "release")) / "bin";
    std::error_code ec;
    fs::create_directories(options_.userDir, ec);
    fs::remove(result, ec);
    std::string args;
    if (projectOpen_) args += " --project " + quoted(project_.root);
    if (options_.background) args += " --background --user-dir " + quoted(options_.userDir);
    if (options_.background && options_.quitIdleMinutes >= 0)
        args += std::format(" --background-quit {:g}:{:g}", options_.quitIdleMinutes, agent_.quitLimits.disconnected);
    {
        std::ofstream out(script, std::ios::binary | std::ios::trunc);
        out << "#!/usr/bin/env bash\n"
            << "cd " << quoted(options_.engineDir) << " || exit 1\n"
            << "while kill -0 " << currentProcessId() << " 2>/dev/null; do sleep 0.5; done  # this editor closes first\n"
            << "bash ./build.sh " << (debug ? "debug" : "release") << " > " << quoted(log) << " 2>&1\n"
            << "RC=$?\n"
            << "echo \"$RC " << name << "\" > " << quoted(result) << "\n"
            // after a failure the editor that ran comes back (what did not compile was not linked) and shows the errors
            << "EXE=" << quoted(built / "editor") << "\n"
            << "if [ \"$RC\" != 0 ] || [ ! -x \"$EXE\" ]; then EXE=" << quoted(options_.binDir / "editor") << "; fi\n"
            << "exec \"$EXE\"" << args << "\n";
    }
    launchDetached("bash " + quoted(script));
    logInfo("{}", trf("Rebuilding the engine ({}): the editor closes now and starts again when the build is done.", name));
    quitAfter_ = 0.3f;  // an answer to engine_rebuild goes out first
#endif
}

void EditorApp::readEngineRebuildResult() {
    const fs::path result = options_.userDir / "rebuild-editor.result";
    std::error_code ec;
    if (!fs::exists(result, ec)) return;
    EngineRebuild r;
    r.happened = true;
    r.log = options_.userDir / "rebuild-editor.log";
    {
        std::ifstream in(result);
        int code = 1;
        in >> code >> r.config;
        r.ok = in && code == 0;
    }
    // local time without std::chrono::clock_cast / zoned_time, which Apple's libc++ lacks
    r.finished = formatFileTime(fs::last_write_time(result, ec));
    fs::remove(result, ec);  // told once
    if (!r.ok) {
        std::ifstream in(r.log, std::ios::binary);
        std::string line;
        std::vector<std::string> tail;  // when no line looks like an error: how the log ends
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find_first_not_of(" \t") == std::string::npos) continue;
            line = asciiOnly(line);
            tail.push_back(line);
            if (tail.size() > 6) tail.erase(tail.begin());
            if (isErrorLine(line) && r.errors.size() < 60 && std::find(r.errors.begin(), r.errors.end(), line) == r.errors.end()) r.errors.push_back(line);
        }
        if (r.errors.empty()) r.errors = std::move(tail);
    }
    lastRebuild_ = std::move(r);
    if (lastRebuild_.ok) {
        logInfo("{}", trf("The engine was rebuilt ({}).", lastRebuild_.config));
        if (lastRebuild_.config != buildConfig())
            logWarn("{}", trf("The rebuild was a {} one, this editor is a {} build.", lastRebuild_.config, buildConfig()));
    } else {
        for (const std::string& e : lastRebuild_.errors) logError("{}", e);
        logError("{}", trf("The engine rebuild ({}) failed: this editor is the build from before. The whole log: {}", lastRebuild_.config,
                           pathToUtf8(lastRebuild_.log)));
    }
}

json EditorApp::engineRebuildJson() const {
    if (!lastRebuild_.happened) return nullptr;
    json out{{"ok", lastRebuild_.ok}, {"config", lastRebuild_.config}, {"finished", lastRebuild_.finished}, {"log", pathToUtf8(lastRebuild_.log)}};
    if (!lastRebuild_.ok) {
        out["errors"] = lastRebuild_.errors;
        out["note"] = "The build failed: this editor is the engine as it was built before. Fix the errors and call engine_rebuild again.";
    }
    return out;
}

void EditorApp::saveOrRefuseUnsaved(const std::string& unsaved) {
    const bool sceneDirty = projectOpen_ && edit_.dirty();
    const bool scriptsDirty = codeEditor_.hasUnsaved();
    const std::vector<AssetDocument*> documents = AssetDocument::allUnsaved();
    if ((sceneDirty || scriptsDirty || !documents.empty()) && unsaved != "save" && unsaved != "discard") {
        std::string what = sceneDirty ? "the scene" : "";
        auto add = [&](const std::string& name) { what += (what.empty() ? "" : ", ") + name; };
        if (scriptsDirty) add("scripts in the code editor");
        for (const AssetDocument* d : documents) add("the window " + d->name());
        throw ToolError("Unsaved changes (" + what + "): call again with unsaved = 'save' or 'discard'.");
    }
    if (unsaved == "save") {
        if (sceneDirty && (edit_.file().empty() || !scenes_.save())) throw ToolError("The scene could not be saved: save it with scene_save first.");
        if (scriptsDirty && !codeEditor_.saveAll()) throw ToolError("Scripts in the code editor could not be saved.");
        for (AssetDocument* d : documents)
            if (!d->save()) throw ToolError("The window " + d->name() + " could not be saved (see console_read).");
    }
}

void EditorApp::saveOrDiscardBeforeQuit(const std::string& unsaved) {
    saveOrRefuseUnsaved(unsaved);
    if (projectOpen_ && edit_.dirty()) edit_.resetHistory();  // discarded: nothing to recover next time
    if (play_.running()) stopPlay();
}

// ============================================================================ Tools > Build Tools

void EditorApp::drawBuildTools() {
    if (ImGui::IsWindowAppearing() || !buildEnv_.checked) checkBuildEnvironment();
    ImGui::TextUnformatted(trf("This editor: {} build", buildConfig()).c_str());
    ImGui::TextUnformatted(trf("Engine: {}", pathToUtf8(options_.engineDir)).c_str());

    ImGui::SeparatorText(tr("Build tools on this computer"));
    for (const BuildEnvironment::Tool& t : buildEnv_.tools) {
        const ui::Role role = t.found ? ui::Role::Good : t.needed ? ui::Role::Bad : ui::Role::TextDim;
        ImGui::TextColored(ui::colorVec(role), "%s %s", t.found ? "+" : "-", t.name.c_str());
        ImGui::SameLine(170.0f * preferences_.dpiScale());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 560.0f * preferences_.dpiScale());
        ImGui::TextDisabled("%s", t.detail.c_str());
        ImGui::PopTextWrapPos();
    }
    if (ui::smallButton(tr("Check again"))) checkBuildEnvironment();

    ImGui::SeparatorText(tr("Engine"));
    if (!engineHasSources()) {
        ui::hint(tr("An installed engine has no sources: there is nothing to rebuild."));
    } else {
        ui::hint(tr("Closes the editor, compiles the engine and the editor (build.bat) and starts it again with this project. "
                    "Compiler errors are shown in the Console when it is back."));
        const std::string blocker = engineRebuildBlocker();
        ImGui::BeginDisabled(!blocker.empty());
        for (const char* config : {"Release", "Debug"}) {
            if (config != std::string_view("Release")) ImGui::SameLine();
            if (ui::button(trf("Rebuild and restart ({})", config).c_str(), ui::Icon::None, nullptr, false, 230)) {
                ImGui::CloseCurrentPopup();
                runOrAskToSaveAll([this, config] { rebuildEngine(config); });
            }
        }
        ImGui::EndDisabled();
        if (!blocker.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", blocker.c_str());
        if (lastRebuild_.happened) {
            ImGui::TextColored(ui::colorVec(lastRebuild_.ok ? ui::Role::Good : ui::Role::Bad), "%s",
                               (lastRebuild_.ok ? trf("Last rebuild ({}, {}): done", lastRebuild_.config, lastRebuild_.finished)
                                                : trf("Last rebuild ({}, {}): failed, see the Console", lastRebuild_.config, lastRebuild_.finished))
                                   .c_str());
            ImGui::SameLine();
            if (ui::smallButton(tr("Open the log"))) openWithDefaultApp(lastRebuild_.log);
        }
    }

    if (projectOpen_) {
        ImGui::SeparatorText(tr("C++ of the project's packages"));
        int native = 0, outdated = 0;
        for (const PackageManifest& m : PackageCatalog::instance().packages()) {
            if (!hasNativeSource(m)) continue;
            ++native;
            const bool old = nativePackageOutdated(m);
            if (old) ++outdated;
            ImGui::BulletText("%s", m.id.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s", old ? tr("C++ code changed: not built yet") : tr("C++ code built"));
        }
        if (native == 0) {
            ui::hint(tr("No package of this project has C++ code (Packages/<id>/Native)."));
        } else {
            ImGui::BeginDisabled(build_.packages.job.running() || outdated == 0 || !buildEnv_.sdk);
            if (ui::button(tr("Build changed packages"), ui::Icon::None, nullptr, false, 230)) buildOutdatedPackages();
            ImGui::EndDisabled();
            if (build_.packages.job.running()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", tr("Building C++ of packages..."));
            }
            ui::hint(tr("A package whose library is in use is loaded after the editor restarts; a new one at once."));
        }
    }
    ImGui::Spacing();
}

// ============================================================================ tools

void EditorApp::registerBuildTools() {
    tools_.add({
        .name = "build_environment",
        .title = "Build tools and the last engine rebuild",
        .description =
            "What building C++ from this editor needs and whether it is there: the editor's own build (Debug / Release), the "
            "engine folder and whether it has sources, the compiler, CMake, Ninja, the .NET SDK and the engine's SDK (each: "
            "found, and where or what to install), the project's packages with C++ (built / changed / loaded), and the result "
            "of the last engine_rebuild (ok, or the compiler's errors). Call it before engine_rebuild / packages_build when a "
            "build fails for no clear reason.",
        .readOnly = true,
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                checkBuildEnvironment();
                json found = json::array();
                for (const BuildEnvironment::Tool& t : buildEnv_.tools)
                    found.push_back({{"name", t.name}, {"found", t.found}, {"needed", t.needed}, {"detail", t.detail}});
                json out{{"editorBuild", buildConfig()},
                         {"engineFolder", pathToUtf8(options_.engineDir)},
                         {"engineSources", engineHasSources()},
                         {"tools", std::move(found)},
                         {"lastEngineRebuild", engineRebuildJson()}};
                const std::string blocker = engineRebuildBlocker();
                out["canRebuildEngine"] = blocker.empty();
                if (!blocker.empty()) out["whyNot"] = blocker;
                if (projectOpen_) {
                    json packages = json::array();
                    for (const PackageManifest& m : PackageCatalog::instance().packages())
                        if (hasNativeSource(m))
                            packages.push_back({{"id", m.id}, {"changed", nativePackageOutdated(m)}, {"loaded", PackageCatalog::instance().isLoaded(m)}});
                    out["nativePackages"] = std::move(packages);
                    out["packagesBuilding"] = build_.packages.job.running();
                }
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "engine_rebuild",
        .title = "Rebuild the engine and restart the editor",
        .description =
            "After changing the engine's C++ or C# (its packages, the editor, the core): compiles the engine and brings the editor "
            "back, without anyone closing it by hand. The editor closes (a loaded library cannot be replaced while it runs), "
            "build.bat runs in the asked configuration (default: this editor's) and the editor starts again with the same project "
            "- on the same MCP address for the user's editor; an editor in the background comes back in the background (find it "
            "with editor_start). Takes a few minutes: the connection drops, so wait and reconnect, then read 'engineRebuild' of "
            "project_info (or build_environment): ok, or the compiler's errors - after a failed build the editor that comes back is "
            "the previous build. Refused while another editor runs (the build would wait for it) or build tools are missing. "
            "Only the engine: the game's C# is scripts_build, C++ of project packages packages_build.",
        .input = ToolSchema()
                     .choice("config", "Release or Debug (default: the configuration of this editor)", {"Release", "Debug"})
                     .choice("unsaved", "If there are unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"})
                     .boolean("userAsked", "The user agreed to 'discard' (needed only for an editor on their screen)"),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string config = args.string("config", buildConfig());
                if (config != "Release" && config != "Debug") throw ToolError("config is 'Release' or 'Debug'.");
                checkBuildEnvironment();
                if (const std::string blocker = engineRebuildBlocker(); !blocker.empty()) throw ToolError(blocker);
                if (build_.anyRunning()) throw ToolError("A build is running (scripts, the game or packages): wait for it (editor_wait until = tasksDone).");
                if (usersEditor() && args.string("unsaved", "fail") == "discard" && !args.boolean("userAsked", false))
                    throw ToolError("This is the user's own editor: its unsaved changes may be theirs. Use unsaved = 'save', or userAsked = true when the "
                                    "user agreed to lose them.");
                saveOrDiscardBeforeQuit(args.string("unsaved", "fail"));
                rebuildEngine(config);
                return ToolResult::json({{"restarting", true},
                                         {"config", config},
                                         {"log", pathToUtf8(options_.userDir / "rebuild-editor.log")},
                                         {"next", "The editor closes now, builds the engine and starts again with this project (a few minutes). "
                                                  "Reconnect, then call project_info: 'engineRebuild' says whether the build passed, with the "
                                                  "compiler's errors when it did not."}});
            },
    });

    tools_.add({
        .name = "packages_build",
        .title = "Build C++ of project packages",
        .description =
            "Compiles the C++ code of the project's packages (Packages/<id>/Native, against the engine's SDK, in this editor's "
            "configuration) and waits for the result: success, or the compiler's errors and warnings. Without 'packages' it "
            "builds those whose code changed. A package that was not loaded yet is loaded at once; one whose library is in "
            "use is built next to it and loaded at the next start of the editor (needsRestart: true - a loaded library is "
            "never replaced). Engine packages (me.*) are not built here: engine_rebuild.",
        .input = ToolSchema()
                     .stringArray("packages", "Package ids (default: every project package whose C++ changed)")
                     .boolean("wait", "Wait for the result (default true)"),
        .timeoutSeconds = 900,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                if (sdkCmakeDir().empty())
                    throw ToolError("Packages with C++ need the engine's SDK: build the engine once (build.bat installs it into build/<Config>/sdk); see build_environment.");
                if (!build_.packages.job.running()) {
                    std::vector<std::string> ids = args.strings("packages");
                    if (ids.empty()) {
                        for (const PackageManifest& m : PackageCatalog::instance().packages())
                            if (nativePackageOutdated(m)) ids.push_back(m.id);
                        if (ids.empty()) return ToolResult::json({{"ok", true}, {"built", json::array()}, {"note", "No project package has changed C++ code."}});
                    } else {
                        for (const std::string& id : ids) {
                            const PackageManifest* m = PackageCatalog::instance().find(id);
                            if (!m) throw ToolError("No package '" + id + "' (packages_list shows them).");
                            if (!hasNativeSource(*m))
                                throw ToolError(id + (m->source == PackageSource::Project ? " has no C++ code (Packages/<id>/Native/CMakeLists.txt)."
                                                                                           : " is an engine package: engine_rebuild builds those."));
                        }
                    }
                    if (!startPackageBuild(ids)) throw ToolError("The build could not start (see console_read).");
                }
                if (!args.boolean("wait", true)) return ToolResult::text("Building...");
                ToolReply reply = call.defer();
                build_.packages.waiters.push_back([this, reply](bool ok) {
                    std::vector<std::string> errors, warnings;
                    for (const std::string& raw : build_.packages.messages()) {
                        std::string line = asciiOnly(raw);
                        auto& list = line.find(": warning") != std::string::npos ? warnings : errors;
                        if (std::find(list.begin(), list.end(), line) == list.end()) list.push_back(std::move(line));
                    }
                    if (warnings.size() > 30) warnings.resize(30);
                    json out{{"ok", ok}, {"built", build_.packages.building}, {"errors", errors}, {"needsRestart", build_.packages.needsRestart.load()}};
                    if (!warnings.empty()) out["warnings"] = warnings;
                    if (ok && build_.packages.needsRestart)
                        out["note"] = "A package in use was rebuilt next to its loaded library: it is loaded when the editor starts again "
                                      "(editor_quit, then start the editor; or engine_rebuild when the engine changed too).";
                    ToolResult r = ToolResult::json(out);
                    r.isError = !ok;
                    reply.finish(std::move(r));
                });
                return ToolResult{};
            },
    });
}

}  // namespace me::editor
