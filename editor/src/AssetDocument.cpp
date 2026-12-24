#include "me/editor/EditorUi.h"
#include "me/editor/AssetDocument.h"

#include <imgui.h>
#include <imgui_internal.h>  // GetActiveID

#include <cstdio>
#include <map>

#include "me/core/Log.h"
#include "me/editor/I18n.h"

namespace me::editor {

namespace {
std::vector<AssetDocument*>& documents() {
    static auto* list = new std::vector<AssetDocument*>();  // never destroyed: windows of packages may outlive the editor
    return *list;
}

struct Recovery {
    std::string kind;
    std::function<std::filesystem::path()> file;
    std::function<void(const std::filesystem::path&, const nlohmann::json&)> open;
};
std::map<const AssetDocument*, Recovery>& recoveries() {
    static auto* map = new std::map<const AssetDocument*, Recovery>();
    return *map;
}
}  // namespace

AssetDocument::AssetDocument() { documents().push_back(this); }

AssetDocument::~AssetDocument() {
    std::erase(documents(), this);
    recoveries().erase(this);
}

void AssetDocument::recoverable(std::string kind, std::function<std::filesystem::path()> file,
                                std::function<void(const std::filesystem::path&, const nlohmann::json&)> open) {
    recoveries()[this] = {std::move(kind), std::move(file), std::move(open)};
}

const std::string& AssetDocument::recoveryKind() const {
    static const std::string none;
    const auto it = recoveries().find(this);
    return it == recoveries().end() ? none : it->second.kind;
}

std::filesystem::path AssetDocument::recoveryFile() const {
    const auto it = recoveries().find(this);
    return it == recoveries().end() || !it->second.file ? std::filesystem::path() : it->second.file();
}

bool AssetDocument::openForRecovery(const std::filesystem::path& file, const nlohmann::json& snapshot) {
    const auto it = recoveries().find(this);
    if (it == recoveries().end() || !it->second.open) return false;
    it->second.open(file, snapshot);
    return true;
}

void AssetDocument::restoreCopy(const nlohmann::json& snapshot, const std::string& step) {
    undo_.commit();
    if (binding_.restore) binding_.restore(snapshot);
    undo_.changed(step);
    undo_.commit();
}

const std::vector<AssetDocument*>& AssetDocument::all() { return documents(); }

std::vector<AssetDocument*> AssetDocument::allUnsaved() {
    std::vector<AssetDocument*> out;
    for (AssetDocument* d : documents())
        if (d->unsaved()) out.push_back(d);
    return out;
}

bool AssetDocument::unsaved() {
    undo_.commit();
    return dirty();
}

void AssetDocument::opened() {
    undo_.reset();
    savedRevision_ = undo_.revision();
    dirty_ = false;
}

bool AssetDocument::save() {
    if (!binding_.save) return false;
    undo_.commit();
    std::string error;
    if (!binding_.save(&error)) {
        logError("{}", error.empty() ? std::string(tr("Cannot save the file.")) : error);
        return false;
    }
    savedRevision_ = undo_.revision();
    dirty_ = false;
    return true;
}

std::string AssetDocument::title(const char* translatedTitle, const char* id) const {
    return std::string(translatedTitle) + (dirty() ? " *" : "") + "###" + id;
}

void AssetDocument::handleShortcuts() {
    if (const ImGuiWindow* w = ImGui::GetCurrentWindowRead()) {  // the history's name: the window's visible title
        std::string name = w->Name;
        if (const size_t hash = name.find("###"); hash != std::string::npos) name.resize(hash);
        if (name.size() > 2 && name.compare(name.size() - 2, 2, " *") == 0) name.resize(name.size() - 2);
        undo_.setTitle(name);
    }
    undoService().bind(undo_);  // Ctrl+Z / Ctrl+Y: the editor's undo service, here
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) save();
}

void AssetDocument::guard(std::function<void()> then) {
    if (!unsaved()) {
        if (then) then();
        return;
    }
    pending_ = std::move(then);
    ask_ = true;
}

void AssetDocument::drawGuard() {
    // one popup per document (several asset windows draw their guards in the same parent window)
    char id[48];
    std::snprintf(id, sizeof(id), "##unsavedAsset%p", static_cast<const void*>(this));
    if (ask_) {
        ImGui::OpenPopup(id);
        ask_ = false;
    }
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) return;
    ImGui::TextUnformatted(trf("{}: the open file has unsaved changes.", name()).c_str());
    ImGui::Spacing();
    auto finish = [&](bool proceed) {
        std::function<void()> then = std::move(pending_);
        pending_ = nullptr;
        ImGui::CloseCurrentPopup();
        if (proceed && then) then();
    };
    if (ui::button(tr("Save"))) {
        if (save()) finish(true);
    }
    ImGui::SameLine();
    if (ui::button(tr("Don't save"))) {
        dirty_ = false;
        undo_.reset();
        savedRevision_ = undo_.revision();
        finish(true);
    }
    ImGui::SameLine();
    if (ui::button(tr("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) finish(false);
    ImGui::EndPopup();
}

}  // namespace me::editor
