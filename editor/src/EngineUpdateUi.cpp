// Newer releases of the engine in the editor (the check: EngineUpdate.h): the note in the menu bar, the dialog with what
// changed, and what AI assistants get (engineUpdate in project_info, the tool engine_updates).
#include <cstdlib>
#include <ctime>

#include <imgui.h>

#include "DotNetSdk.h"
#include "EditorApp.h"
#include "me/core/EngineVersion.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"

namespace me::editor {
using nlohmann::json;

namespace {

std::string utcTime(int64_t seconds) {  // "2026-12-24T15:04:05Z"
    const std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

}  // namespace

void EditorApp::checkEngineUpdates(std::chrono::seconds maxAge) { engineUpdates_.start(options_.userDir / "engine-releases.json", maxAge); }

const EngineRelease* EditorApp::engineUpdateNews() const {
    const auto& newer = engineUpdates_.newer();
    return newer.empty() || newer.front().version.toString() == settings_.skippedEngineVersion ? nullptr : &newer.front();
}

void EditorApp::pollEngineUpdates() {
    if (!engineUpdates_.update()) return;
    if (!engineUpdates_.error().empty()) logDebug("engine updates: {}", engineUpdates_.error());  // offline: nothing to bother anyone with
    const EngineRelease* release = engineUpdateNews();
    if (!release || engineUpdateLogged_ == release->version.toString()) return;
    engineUpdateLogged_ = release->version.toString();
    logInfo("{}", trf("Multi Engine {} is available (this is {}): Help > Check for Engine Updates shows what changed.", engineUpdateLogged_, kEngineVersion));
}

void EditorApp::openEngineUpdates() {
    checkEngineUpdates(std::chrono::seconds(0));
    openModal(Modal::EngineUpdate);
}

// The project's own packages with C++ code: a release with another package ABI builds them again.
std::vector<std::string> EditorApp::projectNativePackages() const {
    std::vector<std::string> ids;
    if (!projectOpen_) return ids;
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (m.source == PackageSource::Project && (m.nativeRuntime || m.nativeEditor) && packages_.enabled(m.id)) ids.push_back(m.id);
    return ids;
}

void EditorApp::drawEngineUpdate() {
    const float width = ImGui::GetFontSize() * 44.0f;
    ImGui::PushTextWrapPos(width);
    const auto& newer = engineUpdates_.newer();
    if (engineUpdates_.running()) ImGui::TextDisabled("%s", tr("Looking for new versions..."));
    else if (!engineUpdates_.error().empty())
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("Cannot read the releases from GitHub: {}", engineUpdates_.error()).c_str());
    if (newer.empty()) {
        if (!engineUpdates_.running() && engineUpdates_.error().empty())
            ImGui::TextUnformatted(trf("Multi Engine {} is the newest version.", kEngineVersion).c_str());
        ImGui::PopTextWrapPos();
        return;
    }

    const EngineRelease& release = newer.front();
    const std::string version = release.version.toString();
    ImGui::TextUnformatted(trf("Multi Engine {} is available. This is {}.", version, kEngineVersion).c_str());
    const bool installed = !installedEngineDir().empty();
    ui::hint(installed ? tr("Install it in Multi Engine Hub, on the Engines page. This version stays installed, and a project is upgraded "
                            "only when you open it with the new one.")
                       : tr("This engine is built from source: get the new version with git, then Tools > Rebuild Editor from Source."));
    const EngineRequirements& needs = engineUpdates_.list().requirements;
    if (std::atoi(needs.dotnet.c_str()) > kDotNetSdkMajor)
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("It needs .NET SDK {} or newer.", needs.dotnet).c_str());
    if (needs.packageAbi != 0 && needs.packageAbi != kPackageAbiVersion && !projectNativePackages().empty())
        ImGui::TextUnformatted(tr("The C++ packages of this project have to be built again for it."));
    ImGui::PopTextWrapPos();

    ImGui::SeparatorText(tr("What changed"));
    if (ImGui::BeginChild("##changes", ImVec2(width, ImGui::GetTextLineHeightWithSpacing() * 16.0f))) {
        for (const EngineRelease& r : newer) {
            ImGui::TextColored(ui::colorVec(ui::Role::Info), "%s", r.version.toString().c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s", r.date.c_str());
            for (const std::string& change : releaseChanges(r.notes)) {
                ImGui::Bullet();
                ImGui::TextWrapped("%s", change.c_str());
            }
            ImGui::Spacing();
        }
    }
    ImGui::EndChild();

    if (ui::button(tr("Release page"), ui::Icon::None, nullptr, false, 160)) openUrl(release.url);
    ImGui::SameLine();
    if (installed) {
        if (ui::button(tr("Get Multi Engine Hub"), ui::Icon::None, nullptr, false, 200)) openUrl(kHubUrl);
        ImGui::SameLine();
    }
    bool skip = settings_.skippedEngineVersion == version;
    if (ImGui::Checkbox(tr("Do not remind me of this version"), &skip)) {
        settings_.skippedEngineVersion = skip ? version : std::string();
        saveSettings();
    }
}

// ============================================================================ AI assistants

json EditorApp::engineUpdateJson() const {
    const auto& newer = engineUpdates_.newer();
    if (newer.empty()) return nullptr;
    json out{{"newest", newer.front().version.toString()}, {"published", newer.front().date}, {"newerReleases", newer.size()}};
    if (engineUpdateNews())
        out["note"] = "A newer engine release exists. engine_updates lists what changed: when something in it matters for this project or the task, tell "
                      "the user and let them decide.";
    else out["dismissedByUser"] = true;  // the user knows and does not want to hear about it
    return out;
}

void EditorApp::registerEngineUpdateTools() {
    tools_.add({
        .name = "engine_updates",
        .title = "Newer engine releases",
        .description =
            "Releases of the engine newer than this one, newest first, with the list of changes in each, whether the newest needs a newer .NET SDK or a "
            "new build of the project's C++ packages, and how to update. Use it to judge whether updating is worth it for this project (a fix for a "
            "problem you hit, a feature the task needs), then tell the user: updating is their decision, and this tool changes nothing.",
        .input = ToolSchema().boolean("refresh", "Ask GitHub now instead of using an answer up to an hour old (default false)"),
        .readOnly = true,
        .timeoutSeconds = 45,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                auto answer = [this] {
                    const EngineReleaseList& list = engineUpdates_.list();
                    if (list.checkedAt == 0) return ToolResult::error("Cannot read the engine's releases: " + engineUpdates_.error());
                    const auto& newer = engineUpdates_.newer();
                    json out{{"engineVersion", kEngineVersion}, {"upToDate", newer.empty()}, {"checkedAt", utcTime(list.checkedAt)}};
                    if (!engineUpdates_.error().empty()) out["warning"] = "GitHub could not be asked now, this is the last answer: " + engineUpdates_.error();
                    if (newer.empty()) return ToolResult::json(out);
                    json releases = json::array();
                    for (const EngineRelease& r : newer)
                        releases.push_back({{"version", r.version.toString()}, {"published", r.date}, {"url", r.url}, {"changes", releaseChanges(r.notes)}});
                    out["releases"] = std::move(releases);
                    const EngineRequirements& needs = list.requirements;
                    if (!needs.dotnet.empty()) out["needsDotNetSdk"] = {{"newest", needs.dotnet}, {"thisEngine", std::to_string(kDotNetSdkMajor) + ".0"}};
                    if (needs.packageAbi != 0 && needs.packageAbi != kPackageAbiVersion) {
                        const std::vector<std::string> packages = projectNativePackages();
                        if (!packages.empty()) out["cppPackagesToRebuild"] = packages;
                    }
                    if (settings_.skippedEngineVersion == newer.front().version.toString()) out["dismissedByUser"] = true;
                    out["howToUpdate"] =
                        installedEngineDir().empty()
                            ? "This engine is built from source (engineFolder in project_info): the user updates that checkout with git to the release's tag "
                              "(v<version>) or to main, then engine_rebuild."
                            : std::string("The user installs the release in Multi Engine Hub (Engines page; ") + kHubUrl +
                                  "). Versions are installed side by side. Opening the project with the newer one upgrades it, and an older engine "
                                  "may not open it afterwards: commit the project first.";
                    return ToolResult::json(out);
                };
                checkEngineUpdates(args.boolean("refresh", false) ? std::chrono::seconds(0) : kEngineUpdateAge);
                ToolReply reply = call.defer();  // answered by pollEngineUpdates, on the main thread
                engineUpdates_.whenDone([reply, answer] { reply.finish(answer()); });
                return ToolResult();
            },
    });
}

}  // namespace me::editor
