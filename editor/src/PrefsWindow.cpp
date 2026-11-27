// Window > Analysis > Prefs: the local settings (Prefs in C#) of play mode.
//
// Every play world keeps its prefs in its own file, Saved/Prefs/Server.json and
// Saved/Prefs/Client0.json, Client1.json, ... (so the clients of one play session do not share
// settings). The window shows one file as a key / value table and edits it. Changes are written
// to the file at once (atomically); a running world picks them up within two seconds, unless it
// changed the same prefs itself meanwhile (then its own state wins and is written back).
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

#include "EditorApp.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

fs::path prefsFolder(const Project& project) { return project.root / "Saved" / "Prefs"; }

std::vector<std::string> prefsFiles(const Project& project) {
    std::vector<std::string> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(prefsFolder(project), ec))
        if (entry.is_regular_file() && entry.path().extension() == ".json") files.push_back(pathToUtf8(entry.path().filename()));
    // Server first, then the clients in order
    std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
        bool sa = a.rfind("Server", 0) == 0, sb = b.rfind("Server", 0) == 0;
        if (sa != sb) return sa;
        if (a.size() != b.size()) return a.size() < b.size();  // Client2 before Client10
        return a < b;
    });
    return files;
}

bool writeAtomically(const fs::path& file, const std::string& text, std::string& error) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = fs::path(file).concat(".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            error = "cannot write " + pathToUtf8(temp);
            return false;
        }
    }
    fs::rename(temp, file, ec);  // replaces the old file in one step
    if (ec) {
        error = pathToUtf8(file) + ": " + ec.message();
        return false;
    }
    return true;
}

}  // namespace

// Undo / redo in the Prefs window: the values of the file as they were.
void EditorApp::restorePrefsValues(const json& state) {
    const std::string file = state.value("file", std::string());
    if (file.empty() || !state.contains("values")) return;
    const fs::path path = prefsFolder(project_) / pathFromUtf8(file);
    std::string error;
    if (!writeAtomically(path, state["values"].dump(2) + "\n", error)) logError("{}", error);
    if (file == prefsFile_) {
        prefsValues_ = state["values"];
        std::error_code ec;
        prefsTime_ = fs::last_write_time(path, ec);
        prefsEditKey_.clear();
    }
}

void EditorApp::drawPrefsWindow() {
    ImGui::SetNextWindowSize(ImVec2(720, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Prefs", "Prefs").c_str(), &windowOpen("Prefs"))) {
        ImGui::End();
        return;
    }
    undoService().bind(*prefsUndo_);
    const fs::path folder = prefsFolder(project_);
    const std::vector<std::string> files = prefsFiles(project_);
    if (files.empty()) {
        ImGui::TextWrapped("%s", tr("No prefs yet. Prefs are the local settings of a world (Prefs.Set / Prefs.Get / Prefs.Section in C#): "
                                    "volume, key bindings, the last server. In play mode the server and every client keep their own "
                                    "file in Saved/Prefs; this window shows and edits them."));
        ui::hint(tr("In a game build a client keeps them in the player's user folder (or in Saved/ next to the game, see Project Settings > Player)."));
        ImGui::End();
        return;
    }
    if (std::find(files.begin(), files.end(), prefsFile_) == files.end()) {
        prefsFile_ = files.front();
        prefsTime_ = {};
    }
    const fs::path file = folder / pathFromUtf8(prefsFile_);

    // ---- toolbar
    ImGui::SetNextItemWidth(200);
    if (ImGui::BeginCombo("##file", fs::path(prefsFile_).stem().string().c_str())) {
        for (const std::string& f : files)
            if (ImGui::Selectable(fs::path(f).stem().string().c_str(), f == prefsFile_)) {
                prefsFile_ = f;
                prefsTime_ = {};
                prefsEditKey_.clear();
                prefsUndo_->forget();  // another file: its own history (from when it is loaded)
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The world whose prefs are shown: the server or one of the play mode clients."));
    ImGui::SameLine();
    if (ui::button(tr("Show in Explorer"))) revealInFileManager(file);
    ImGui::SameLine();
    if (ui::button(tr("Delete all"))) ImGui::OpenPopup("##prefsClear");
    if (ImGui::BeginPopup("##prefsClear")) {
        ImGui::TextUnformatted(trf("Remove every value of {}?", fs::path(prefsFile_).stem().string()).c_str());
        if (ui::button(tr("Delete all"))) {
            if (!writeAtomically(file, "{}\n", prefsError_)) logError("{}", prefsError_);
            prefsTime_ = {};
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui::button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Edits are saved to the file at once. A world that is playing picks them up within two seconds."));

    // ---- reload the file when it changed (a playing world saves its prefs about a second after a change)
    prefsCheckTimer_ -= ImGui::GetIO().DeltaTime;
    std::error_code ec;
    if (prefsCheckTimer_ <= 0) {
        prefsCheckTimer_ = 0.5f;
        const auto time = fs::last_write_time(file, ec);
        if (!ec && time != prefsTime_) {
            prefsTime_ = time;
            std::ifstream in(file, std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            try {
                prefsValues_ = json::parse(text);
                if (!prefsValues_.is_object()) prefsValues_ = json::object();
                prefsError_.clear();
            } catch (const json::exception& e) {
                prefsValues_ = json::object();
                prefsError_ = e.what();
            }
            prefsUndo_->reset();  // changed outside (a playing world saved it): the history starts here
        }
    }
    if (!prefsError_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", prefsError_.c_str());

    auto save = [&] {
        std::string error;
        if (!writeAtomically(file, prefsValues_.dump(2) + "\n", error)) logError("{}", error);
        prefsTime_ = fs::last_write_time(file, ec);
    };

    // ---- values
    std::string removeKey;
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginTable("##prefs", 3, flags, ImVec2(0, -footer))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Key"), ImGuiTableColumnFlags_WidthFixed, 200);
        ImGui::TableSetupColumn(tr("Value (JSON)"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight() * 2.5f);
        ImGui::TableHeadersRow();
        for (auto& [key, value] : prefsValues_.items()) {
            ImGui::PushID(key.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(key.c_str());
            ImGui::TableNextColumn();
            if (prefsEditKey_ == key) {
                ImGui::SetNextItemWidth(-1);
                if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive()) ImGui::SetKeyboardFocusHere();
                bool commit = ImGui::InputText("##edit", prefsEditBuffer_.data(), prefsEditBuffer_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
                if (ImGui::IsKeyPressed(ImGuiKey_Escape)) prefsEditKey_.clear();
                if (commit) {
                    try {
                        value = json::parse(prefsEditBuffer_.data());
                        save();
                        prefsEditKey_.clear();
                    } catch (const json::exception&) {
                        // keep editing: text values need quotes ("text")
                        logWarn("{}", trf("Prefs: '{}' is not valid JSON (text needs quotes: \"text\")", prefsEditBuffer_.data()));
                    }
                }
            } else {
                const std::string text = value.dump();
                ImGui::TextUnformatted(text.c_str());
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    prefsEditKey_ = key;
                    prefsEditBuffer_.assign(text.begin(), text.end());
                    prefsEditBuffer_.resize(std::max<size_t>(text.size() + 1024, 4096), '\0');
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Double-click to edit"));
            }
            ImGui::TableNextColumn();
            if (ui::smallButton("X")) removeKey = key;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Delete this value"));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!removeKey.empty()) {
        prefsValues_.erase(removeKey);
        save();
    }

    // ---- add a value
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##newKey", tr("key"), prefsNewKey_, sizeof(prefsNewKey_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - 90));
    bool add = ImGui::InputTextWithHint("##newValue", tr("value as JSON: 0.5, true, \"text\", [1, 2]"), prefsNewValue_, sizeof(prefsNewValue_),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    add |= ui::button(tr("Add"));
    if (add && prefsNewKey_[0]) {
        try {
            prefsValues_[prefsNewKey_] = json::parse(prefsNewValue_[0] ? prefsNewValue_ : "null");
            save();
            prefsNewKey_[0] = prefsNewValue_[0] = 0;
        } catch (const json::exception&) {
            logWarn("{}", trf("Prefs: '{}' is not valid JSON (text needs quotes: \"text\")", prefsNewValue_));
        }
    }
    ImGui::End();
}

}  // namespace me::editor
