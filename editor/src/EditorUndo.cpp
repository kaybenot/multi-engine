// The editor's undo stacks (me/editor/Undo.h): the scene, the project's files, the settings windows, the
// Inspector of a file; Edit > Undo / Redo and the History window.
#include <imgui.h>

#include <algorithm>
#include <fstream>

#include "EditorApp.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/maps/Maps.h"
#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

json& mcpSettings(EditorSettings& settings);  // McpWindow.cpp

namespace {

// A small text file as it is now (null: missing or too big to keep in the history).
json fileState(const fs::path& file) {
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec || size > 1024 * 1024) return nullptr;
    std::ifstream in(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.find('\0') != std::string::npos) return nullptr;  // binary (an image, a model): its importer settings are in the .meta
    return text;
}

void writeFileState(const fs::path& file, const json& state) {
    if (!state.is_string()) return;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const std::string& text = state.get_ref<const std::string&>();
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

}  // namespace

// ============================================================================ the scene

SceneUndo::SceneUndo(EditorApp& app) : UndoStack(tr("Scene")), app_(app) {}

size_t SceneUndo::undoCount() const { return app_.session_ || !app_.projectOpen_ ? 0 : app_.edit_.undoCount(); }
size_t SceneUndo::redoCount() const { return app_.session_ || !app_.projectOpen_ ? 0 : app_.edit_.redoCount(); }
std::string SceneUndo::undoName(size_t i) const { return app_.edit_.undoName(i); }
std::string SceneUndo::redoName(size_t i) const { return app_.edit_.redoName(i); }
bool SceneUndo::undo() { return app_.undoScene(); }
bool SceneUndo::redo() { return app_.redoScene(); }
void SceneUndo::edited(const std::string& what) { app_.edit_.nameStep(what); }
std::string SceneUndo::fingerprint() const { return app_.edit_.save().dump(); }

bool EditorApp::undoScene() {
    if (session_ || !projectOpen_ || !edit_.undo()) return false;
    if (selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    std::erase_if(selection_, [&](EntityId e) { return !edit_.world().alive(e); });
    return true;
}

bool EditorApp::redoScene() {
    if (session_ || !projectOpen_ || !edit_.redo()) return false;
    if (selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    std::erase_if(selection_, [&](EntityId e) { return !edit_.world().alive(e); });
    return true;
}

// ============================================================================ the project's files

FilesUndo::FilesUndo(EditorApp& app) : UndoStack(tr("Project files")), app_(app) {}

void FilesUndo::record(Op op) {
    if (replaying_) return;
    undo_.push_back(std::move(op));
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();  // files of undone creations stay in the trash until the project closes
}

void FilesUndo::clear() {
    undo_.clear();
    redo_.clear();
}

bool FilesUndo::apply(Op& op, bool forward) {
    replaying_ = true;
    bool ok = false;
    std::error_code ec;
    switch (op.kind) {
        case Op::Kind::Move: {
            const fs::path& from = forward ? op.path : op.other;
            const fs::path& to = forward ? op.other : op.path;
            if (from.parent_path() == to.parent_path()) {
                const bool dir = fs::is_directory(from, ec);
                ok = app_.renamePath(from, pathToUtf8(dir ? to.filename() : to.stem()));
            } else {
                ok = app_.movePath(from, to.parent_path());
            }
            break;
        }
        case Op::Kind::Create:  // forward: back from the trash; backward: into it
            ok = forward ? app_.untrashPath(op.other, op.path) : app_.trashPath(op.path, &op.other);
            break;
        case Op::Kind::Delete:
            ok = forward ? app_.trashPath(op.path, &op.other) : app_.untrashPath(op.other, op.path);
            break;
        case Op::Kind::Write: {
            std::ofstream out(op.path, std::ios::binary | std::ios::trunc);
            const std::string& text = forward ? op.after : op.before;
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            ok = static_cast<bool>(out);
            out.close();
            if (!ok) logError("{}", trf("Cannot write {}", pathToUtf8(op.path.filename())));
            app_.refreshAssets();
            if (const AssetInfo* info = app_.assets_.findByPath(op.path)) app_.assetChanged(info->id);
            break;
        }
    }
    replaying_ = false;
    return ok;
}

bool FilesUndo::undo() {
    if (undo_.empty()) return false;
    Op op = std::move(undo_.back());
    undo_.pop_back();
    if (!apply(op, false)) return false;  // logged; the step is dropped (the files changed outside)
    redo_.push_back(std::move(op));
    return true;
}

bool FilesUndo::redo() {
    if (redo_.empty()) return false;
    Op op = std::move(redo_.back());
    redo_.pop_back();
    if (!apply(op, true)) return false;
    undo_.push_back(std::move(op));
    return true;
}

std::string FilesUndo::fingerprint() const {
    std::string out;
    std::error_code ec;
    for (const Op& op : undo_) out += pathToUtf8(op.path) + (fs::exists(op.path, ec) ? "+" : "-") + "\n";
    for (const Op& op : redo_) out += pathToUtf8(op.path) + (fs::exists(op.path, ec) ? "+" : "-") + "\n";
    return out;
}

void EditorApp::recordFileCreated(const fs::path& file) {
    if (!filesUndo_) return;
    filesUndo_->record({FilesUndo::Op::Kind::Create, trf("Create {}", pathToUtf8(file.filename())), file, {}});
}

void EditorApp::recordFileWritten(const fs::path& file, std::string before, std::string after) {
    if (!filesUndo_ || before == after || before.size() + after.size() > 8 * 1024 * 1024) return;
    FilesUndo::Op op{FilesUndo::Op::Kind::Write, trf("Edit {}", pathToUtf8(file.filename())), file, {}};
    op.before = std::move(before);
    op.after = std::move(after);
    filesUndo_->record(std::move(op));
}

void EditorApp::recordFilesCreatedIn(const fs::path& folder, const std::vector<fs::path>& before) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        const fs::path& p = entry.path();
        if (p.extension() == ".meta" || std::find(before.begin(), before.end(), p) != before.end()) continue;
        recordFileCreated(p);
    }
}

// ============================================================================ settings windows

json EditorApp::preferencesState() {
    json j;
    j["language"] = settings_.language;
    j["scriptEditor"] = settings_.scriptEditor;
    j["builtinCodeEditor"] = settings_.builtinCodeEditor;
    j["autoBuildScripts"] = settings_.autoBuildScripts;
    j["showServerMarkers"] = settings_.showServerMarkers;
    j["showEntityIcons"] = settings_.showEntityIcons;
    j["openLastProject"] = settings_.openLastProject;
    j["autosaveSeconds"] = settings_.autosaveSeconds;
    j["compatPreview"] = settings_.compatPreview;
    j["sortImportedFiles"] = settings_.sortImportedFiles;
    j["codeEditor"] = settings_.modules.is_object() ? settings_.modules.value("codeEditor", json()) : json();
    j["mcp"] = mcpSettings(settings_);
    j["theme"] = settings_.theme;
    j["themeDraft"] = ui::themeToJson(themeDraft_);
    j["themeEdited"] = themeEdited_;
    return j;
}

void EditorApp::restorePreferences(const json& j) {
    if (j.value("language", settings_.language) != settings_.language) {
        settings_.language = j.value("language", settings_.language);
        setLanguage(settings_.language);
    }
    settings_.scriptEditor = j.value("scriptEditor", settings_.scriptEditor);
    settings_.builtinCodeEditor = j.value("builtinCodeEditor", settings_.builtinCodeEditor);
    settings_.autoBuildScripts = j.value("autoBuildScripts", settings_.autoBuildScripts);
    settings_.showServerMarkers = j.value("showServerMarkers", settings_.showServerMarkers);
    settings_.showEntityIcons = j.value("showEntityIcons", settings_.showEntityIcons);
    settings_.openLastProject = j.value("openLastProject", settings_.openLastProject);
    settings_.autosaveSeconds = j.value("autosaveSeconds", settings_.autosaveSeconds);
    settings_.compatPreview = j.value("compatPreview", settings_.compatPreview);
    settings_.sortImportedFiles = j.value("sortImportedFiles", settings_.sortImportedFiles);
    if (const json& code = j["codeEditor"]; code.is_object() && code != settings_.modules.value("codeEditor", json())) {
        settings_.modules["codeEditor"] = code;
        codeEditor_.applySettings(code);
    }
    if (const json& mcp = j["mcp"]; mcp.is_object() && mcp != mcpSettings(settings_)) {
        const json before = mcpSettings(settings_);
        mcpSettings(settings_) = mcp;
        // the server restarts only when what it listens on changed (assistants stay connected otherwise)
        if (before.value("enabled", true) != mcp.value("enabled", true) || before.value("port", 0) != mcp.value("port", 0)) startMcpServer();
        else applyMcpOptions();
    }
    settings_.theme = j.value("theme", settings_.theme);
    if (j.contains("themeDraft")) ui::themeFromJson(j["themeDraft"], themeDraft_);
    themeEdited_ = j.value("themeEdited", false);
    ui::applyTheme(themeDraft_, dpiScale_);
    saveSettings();
}

json EditorApp::projectSettingsState() {
    json j = project_.settings.toJson();
    j.erase("Packages");  // enabling / installing packages is an action (Package Manager), not undone
    json maps = json::array();
    for (const MapDefinition& m : projectMaps().maps()) {
        json one = m.toJson();
        one["$id"] = m.id;
        maps.push_back(std::move(one));
    }
    const MapDefinition* def = projectMaps().defaultMap();
    return json{{"settings", std::move(j)}, {"maps", std::move(maps)}, {"defaultMap", def ? def->name : std::string()}};
}

void EditorApp::restoreProjectSettings(const json& state) {
    if (state["maps"] != projectSettingsState()["maps"]) {
        std::vector<MapDefinition> maps;
        for (const json& one : state["maps"]) {
            MapDefinition m;
            std::string error;
            if (!m.fromJson(one, &error)) {
                logWarn("{}", error);
                continue;
            }
            m.id = one.value("$id", AssetId(0));
            maps.push_back(std::move(m));
        }
        std::string error;
        if (!saveMaps(maps, state.value("defaultMap", std::string()), &error)) logError("{}", error);
    }
    // exactly as captured: fromJson merges (keys and sections it is not given stay), undo must also take away what an
    // edit added (a section written for the first time)
    const json& all = state["settings"];
    const json known = ProjectSettings().toJson();  // the sections the engine knows (Player, ...): fromJson loads them
    auto& sections = project_.settings.sections;
    for (auto it = sections.begin(); it != sections.end();) {
        if (!known.contains(it->first) && !all.contains(it->first) && it->first != "Packages") it = sections.erase(it);
        else ++it;
    }
    for (const auto& [name, j] : all.items())
        if (!known.contains(name)) sections[name] = j;
    project_.settings.fromJson(all);
    saveProjectSettings();
    projectSettingsDirty_ = false;
    mapsPage_.loaded = false;
}

json EditorApp::playSettingsState() const {
    return json{{"clients", playSettings_.clientCount},
                {"startMaps", playSettings_.clientStartMaps},
                {"latency", playSettings_.network.latencyMs},
                {"jitter", playSettings_.network.jitterMs},
                {"loss", playSettings_.network.lossPercent},
                {"timeScale", timeScale_},
                {"streamingOverlay", streamingOverlay_},
                {"autoBuildScripts", settings_.autoBuildScripts}};
}

void EditorApp::restorePlaySettings(const json& j) {
    playSettings_.clientCount = j.value("clients", playSettings_.clientCount);
    playSettings_.clientStartMaps = j.value("startMaps", playSettings_.clientStartMaps);
    playSettings_.network = {.latencyMs = j.value("latency", 0.0), .jitterMs = j.value("jitter", 0.0), .lossPercent = j.value("loss", 0.0)};
    if (session_) session_->setNetworkConditions(playSettings_.network);
    timeScale_ = j.value("timeScale", timeScale_);
    streamingOverlay_ = j.value("streamingOverlay", streamingOverlay_);
    if (j.value("autoBuildScripts", settings_.autoBuildScripts) != settings_.autoBuildScripts) {
        settings_.autoBuildScripts = !settings_.autoBuildScripts;
        saveSettings();
    }
}

json EditorApp::buildSettingsState() const {
    return json{{"target", buildTarget_}, {"serverOnly", serverOnlyBuild_}, {"runClients", settings_.runClients}, {"graphics", settings_.runClientGraphics}};
}

void EditorApp::restoreBuildSettings(const json& j) {
    buildTarget_ = j.value("target", buildTarget_);
    serverOnlyBuild_ = j.value("serverOnly", serverOnlyBuild_);
    settings_.runClients = j.value("runClients", settings_.runClients);
    settings_.runClientGraphics = j.value("graphics", settings_.runClientGraphics);
    saveSettings();
}

SnapshotUndo& EditorApp::assetUndo(const fs::path& file) {
    auto it = assetUndo_.find(file);
    if (it != assetUndo_.end()) return *it->second;
    if (assetUndo_.size() >= 32) assetUndo_.erase(assetUndo_.begin());  // the history of files looked at long ago
    fs::path meta = file;
    meta += ".meta";
    auto stack = std::make_unique<SnapshotUndo>(
        trf("Inspector: {}", pathToUtf8(file.filename())),
        [file, meta] { return json{{"file", fileState(file)}, {"meta", fileState(meta)}}; },
        [this, file, meta](const json& state) {
            writeFileState(file, state["file"]);
            writeFileState(meta, state["meta"]);
            refreshAssets();  // reimports what changed; the Inspector reads the file again
        });
    SnapshotUndo& ref = *stack;
    assetUndo_[file] = std::move(stack);
    return ref;
}

void EditorApp::setupUndo() {
    sceneUndo_ = std::make_unique<SceneUndo>(*this);
    undoService().setScene(sceneUndo_.get());
    filesUndo_ = std::make_unique<FilesUndo>(*this);
    settingsUndo_ = std::make_unique<SnapshotUndo>(
        tr("Project Settings"), [this] { return projectSettingsState(); }, [this](const json& s) { restoreProjectSettings(s); });
    preferencesUndo_ = std::make_unique<SnapshotUndo>(
        tr("Preferences"), [this] { return preferencesState(); }, [this](const json& s) { restorePreferences(s); });
    playUndo_ = std::make_unique<SnapshotUndo>(
        tr("Play settings"), [this] { return playSettingsState(); }, [this](const json& s) { restorePlaySettings(s); });
    buildUndo_ = std::make_unique<SnapshotUndo>(
        tr("Build Settings"), [this] { return buildSettingsState(); }, [this](const json& s) { restoreBuildSettings(s); });
    prefsUndo_ = std::make_unique<SnapshotUndo>(
        tr("Prefs"), [this] { return json{{"file", prefsFile_}, {"values", prefsValues_}}; },
        [this](const json& s) { restorePrefsValues(s); });
    undoService().setShared("projectSettings", settingsUndo_.get());
    undoService().setShared("preferences", preferencesUndo_.get());
}

SnapshotUndo& EditorApp::managedUndo(const std::string& window) {
    auto& slot = managedUndo_[window];
    if (!slot) {
        // the state is whatever text the window returns (C#: EditorWindow.CaptureUndoState / RestoreUndoState)
        auto ask = [this, window](json request) -> json {
#ifndef ME_WITH_DOTNET
            (void)this;
            return nullptr;
#else
            if (!managedModule_) return nullptr;
            request["window"] = window;
            const json answer = json::parse(managedModule_->packageRequest("me.editor.ui", request.dump()), nullptr, false);
            if (!answer.is_object() || !answer.value("ok", false)) {
                logWarn("undo of {}: {}", window, answer.is_object() ? answer.value("error", std::string()) : std::string("no answer"));
                return nullptr;
            }
            return answer.value("state", json());
#endif
        };
        const size_t dot = window.rfind('.');
        slot = std::make_unique<SnapshotUndo>(
            dot == std::string::npos ? window : window.substr(dot + 1), [ask] { return ask(json{{"op", "undoCapture"}}); },
            [ask](const json& state) { ask(json{{"op", "undoRestore"}, {"state", state}}); });
    }
    return *slot;
}

// ============================================================================ menu and history

void EditorApp::drawUndoMenuItems() {
    UndoStack* stack = undoService().current();
    const bool canUndo = stack && stack->canUndo(), canRedo = stack && stack->canRedo();
    const std::string undoLabel = (canUndo ? trf("Undo {}", stack->undoName()) : std::string(tr("Undo"))) + "###undo";
    const std::string redoLabel = (canRedo ? trf("Redo {}", stack->redoName()) : std::string(tr("Redo"))) + "###redo";
    if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, canUndo)) undoService().undo();
    if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Y", false, canRedo)) undoService().redo();
    if (ImGui::MenuItem(tr("History"), nullptr, windowOpen("UndoHistory"))) {
        bool& open = windowOpen("UndoHistory");
        open = !open;
        if (open) focusWindow("UndoHistory");
    }
}

void EditorApp::drawUndoHistory() {
    ImGui::SetNextWindowSize(ImVec2(320, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("History", "UndoHistory").c_str(), &windowOpen("UndoHistory"))) {
        ImGui::End();
        return;
    }
    undoService().passFocus();  // shows the steps of the window focused before; Ctrl+Z goes there
    UndoStack* stack = undoService().current();
    if (!stack) {
        ui::emptyState(tr("Nothing to undo"), nullptr, ui::Icon::Info);
        ImGui::End();
        return;
    }
    ImGui::TextDisabled("%s", stack->title().c_str());
    ImGui::Separator();
    const size_t undos = stack->undoCount(), redos = stack->redoCount();
    int jump = 0;  // < 0: undo that many steps, > 0: redo
    if (ImGui::BeginChild("steps")) {
        if (ImGui::Selectable(tr("(start)"), undos == 0)) jump = -static_cast<int>(undos);
        for (size_t k = undos; k-- > 0;) {  // the oldest first
            ImGui::PushID(static_cast<int>(k));
            if (ImGui::Selectable(stack->undoName(k).c_str(), k == 0)) jump = -static_cast<int>(k);
            ImGui::PopID();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        for (size_t i = 0; i < redos; ++i) {
            ImGui::PushID(static_cast<int>(100000 + i));
            if (ImGui::Selectable(stack->redoName(i).c_str(), false)) jump = static_cast<int>(i) + 1;
            ImGui::PopID();
        }
        ImGui::PopStyleColor();
        if (undos == 0 && redos == 0) ImGui::TextDisabled("%s", tr("No steps yet."));
    }
    ImGui::EndChild();
    for (; jump < 0; ++jump)
        if (!stack->undo()) break;
    for (; jump > 0; --jump)
        if (!stack->redo()) break;
    ImGui::End();
}

}  // namespace me::editor
