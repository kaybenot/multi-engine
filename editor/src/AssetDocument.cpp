#include "me/editor/AssetDocument.h"

#include <imgui.h>
#include <imgui_internal.h>  // GetActiveID

#include <cstdio>

#include "me/core/Log.h"
#include "me/editor/I18n.h"

namespace me::editor {

void AssetDocument::opened() {
    undo_.reset(binding_.snapshot ? binding_.snapshot() : nlohmann::json());
    dirty_ = false;
}

void AssetDocument::endFrame() {
    if (!undo_.pending() || !binding_.snapshot) return;
    const ImGuiIO& io = ImGui::GetIO();
    for (bool down : io.MouseDown)
        if (down) return;  // a drag is still going: one step when it ends
    if (ImGui::GetActiveID() != 0 && ImGui::IsAnyItemActive()) return;  // typing into a field
    undo_.commit(binding_.snapshot());
    dirty_ = true;
}

bool AssetDocument::save() {
    if (!binding_.save) return false;
    if (undo_.pending() && binding_.snapshot) undo_.commit(binding_.snapshot());
    std::string error;
    if (!binding_.save(&error)) {
        logError("{}", error.empty() ? std::string(tr("Cannot save the file.")) : error);
        return false;
    }
    dirty_ = false;
    return true;
}

bool AssetDocument::undo() {
    if (!binding_.snapshot || !binding_.restore) return false;
    nlohmann::json doc = binding_.snapshot();
    if (!undo_.undo(doc)) return false;
    binding_.restore(doc);
    dirty_ = true;
    return true;
}

bool AssetDocument::redo() {
    if (!binding_.snapshot || !binding_.restore) return false;
    nlohmann::json doc = binding_.snapshot();
    if (!undo_.redo(doc)) return false;
    binding_.restore(doc);
    dirty_ = true;
    return true;
}

std::string AssetDocument::title(const char* translatedTitle, const char* id) const {
    return std::string(translatedTitle) + (dirty() ? " *" : "") + "###" + id;
}

void AssetDocument::handleShortcuts() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) save();
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
}

void AssetDocument::guard(std::function<void()> then) {
    if (!dirty()) {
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
    ImGui::TextUnformatted(tr("The file has unsaved changes."));
    ImGui::Spacing();
    auto finish = [&](bool proceed) {
        std::function<void()> then = std::move(pending_);
        pending_ = nullptr;
        ImGui::CloseCurrentPopup();
        if (proceed && then) then();
    };
    if (ImGui::Button(tr("Save"))) {
        if (save()) finish(true);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Don't save"))) {
        dirty_ = false;
        undo_.reset(binding_.snapshot ? binding_.snapshot() : nlohmann::json());
        finish(true);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"))) finish(false);
    ImGui::EndPopup();
}

}  // namespace me::editor
