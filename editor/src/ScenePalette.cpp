// The Scene view's tool palette (me/editor/SceneTools.h): the strip of tools on the left of the view, the active tool's
// options at its top right, switching tools, keys.
#include "ScenePalette.h"

#include <algorithm>
#include <cmath>

#include <imgui.h>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor {

// ============================================================================ tools

EditorScenePalette::Entry* EditorScenePalette::find(const std::string& id) {
    for (Entry& e : tools_)
        if (e.tool->id == id) return &e;
    return nullptr;
}

bool EditorScenePalette::available(const Entry& e) {
    if (!e.tool->available) return true;
    bool ok = false;
    call(e, "Scene tool", [&] { ok = e.tool->available(); });
    return ok;
}

void EditorScenePalette::call(const Entry& e, const char* what, const std::function<void()>& fn) {
    if (!fn) return;
    // the entry may go away while its callback runs (a package removing its own tool): keep the tool alive
    const std::shared_ptr<PaletteTool> keep = e.tool;
    const std::string owner = e.owner;
    ++inCallback_;
    const bool ok = guard_ ? guard_(what, fn) : (fn(), true);
    --inCallback_;
    if (!ok && std::find(faultedOwners_.begin(), faultedOwners_.end(), owner) == faultedOwners_.end()) faultedOwners_.push_back(owner);
    if (inCallback_ == 0) finishCalls();
}

void EditorScenePalette::finishCalls() {
    while (!faultedOwners_.empty()) {
        const std::string owner = faultedOwners_.back();
        faultedOwners_.pop_back();
        removeOwner(owner, false);
        if (faulted_) faulted_(owner);
    }
    if (hasPending_) {
        hasPending_ = false;
        const std::string id = pending_;
        if (id.empty()) activateDefault();
        else activate(id);
    }
}

void EditorScenePalette::add(PaletteTool tool) {
    if (tool.id.empty()) return;
    auto shared = std::make_shared<PaletteTool>(std::move(tool));
    if (Entry* e = find(shared->id)) {
        e->tool = std::move(shared);
        e->owner = owner_;
        return;
    }
    tools_.push_back({std::move(shared), owner_});
}

void EditorScenePalette::remove(const std::string& id) {
    if (id == active_) {
        if (Entry* e = find(id)) call(*e, "Scene tool", e->tool->deactivate);
        active_.clear();
    }
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(), [&](const Entry& e) { return e.tool->id == id; }), tools_.end());
    if (active_.empty() && inCallback_ == 0) activateDefault();
}

void EditorScenePalette::removeOwner(const std::string& owner, bool deactivate) {
    if (Entry* e = find(active_); e && e->owner == owner) {
        if (deactivate) call(*e, "Scene tool", e->tool->deactivate);
        active_.clear();
    }
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(), [&](const Entry& e) { return e.owner == owner; }), tools_.end());
    if (active_.empty() && inCallback_ == 0) activateDefault();
}

bool EditorScenePalette::editorToolActive() const {
    for (const Entry& e : tools_)
        if (e.tool->id == active_) return e.owner == "editor";
    return active_.empty();
}

bool EditorScenePalette::activate(const std::string& id) {
    Entry* e = find(id);
    if (!e || !available(*e)) return false;
    if (inCallback_ > 0) {  // from a tool's own callback: after it returned
        pending_ = id;
        hasPending_ = true;
        return true;
    }
    switchTo(id);
    return true;
}

void EditorScenePalette::activateDefault() {
    if (inCallback_ > 0) {
        pending_.clear();
        hasPending_ = true;
        return;
    }
    Entry* e = find(default_);
    switchTo(e && available(*e) ? default_ : std::string());
}

void EditorScenePalette::switchTo(const std::string& id) {
    if (id == active_) return;
    const std::string previous = active_;
    active_ = id;
    ++inCallback_;  // a switch asked for by these callbacks waits until both ran
    if (Entry* old = find(previous)) call(*old, "Scene tool", old->tool->deactivate);
    if (Entry* now = find(id); now && active_ == id) call(*now, "Scene tool", now->tool->activate);
    --inCallback_;
    finishCalls();
}

void EditorScenePalette::update() {
    Entry* e = find(active_);
    if (!e || !available(*e)) {
        if (!active_.empty() || !default_.empty()) activateDefault();
    }
}

void EditorScenePalette::runScene(SceneToolInput& view) {
    view.activeTool = active_;
    Entry* e = find(active_);
    if (!e || !e->tool->scene) return;
    const std::shared_ptr<PaletteTool> tool = e->tool;
    call(*e, "Scene tool", [&] { tool->scene(view); });
}

void EditorScenePalette::keys(const SceneToolInput& view) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl || io.KeyAlt || io.KeySuper) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !view.escapeHandled) {
        activateDefault();
        return;
    }
    if (view.captureKeyboard) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
        activateDefault();
        return;
    }
    // a copy: a switch may add or remove tools
    std::vector<std::pair<std::string, ImGuiKey>> keyed;
    for (const Entry& e : tools_)
        if (e.tool->key != ImGuiKey_None) keyed.emplace_back(e.tool->id, e.tool->key);
    for (const auto& [id, key] : keyed)
        if (ImGui::IsKeyPressed(key, false)) {
            activate(id);
            return;
        }
}

// ============================================================================ drawing

namespace {

// A text of a tool in its owner's language domain (the editor's: "").
const char* text(const std::string& owner, const std::string& english) {
    return english.empty() ? "" : trIn(owner == "editor" ? "" : owner.c_str(), english.c_str());
}

std::string tooltipOf(const PaletteTool& t, const std::string& owner, bool enabled) {
    std::string s = text(owner, t.label);
    if (!t.shortcut.empty()) s += "  (" + t.shortcut + ")";
    if (!t.tooltip.empty()) s += std::string("\n") + text(owner, t.tooltip);
    if (!enabled && !t.unavailableHint.empty()) s += std::string("\n\n") + text(owner, t.unavailableHint);
    return s;
}

bool toolButton(const PaletteTool& t, const std::string& owner, const char* id, bool active, bool enabled, float size, const std::string& tip) {
    ImGui::BeginDisabled(!enabled);
    // drawn by hand on an invisible button: the icon is the package's own (PaletteTool::drawIcon), not a ui::Icon
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const ImVec2 max(pos.x + size, pos.y + size);
    const float rounding = ImGui::GetStyle().FrameRounding;
    if (active) ImGui::GetWindowDrawList()->AddRectFilled(pos, max, ui::accentColor(ImGui::IsItemHovered() ? 1.0f : 0.85f), rounding);
    else if (ImGui::IsItemHovered()) ImGui::GetWindowDrawList()->AddRectFilled(pos, max, ImGui::GetColorU32(ImGuiCol_ButtonHovered), rounding);
    ui::logItemText(text(owner, t.label));
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, enabled ? 1.0f : 0.45f);
    const ImVec2 center(pos.x + size * 0.5f, pos.y + size * 0.5f);
    const float iconSize = std::min(size * 0.62f, ImGui::GetFontSize() * 1.25f);
    if (t.drawIcon) t.drawIcon(ImGui::GetWindowDrawList(), center, iconSize, color);
    else ui::drawIcon(ImGui::GetWindowDrawList(), t.icon, center, iconSize, color);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tip.c_str());
    return clicked && enabled;
}

// A panel over the scene view: a child window at `pos` (its own size from the last frame aligns it).
void beginPanel(const char* id, ImVec2 pos) {
    ImGui::SetCursorScreenPos(ImVec2(std::floor(pos.x), std::floor(pos.y)));
    ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
    bg.w = 0.95f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::rounding(ui::Shape::Card));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 2));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
}
void endPanel() {
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

}  // namespace

float EditorScenePalette::draw(ImVec2 origin, ImVec2 size) {
    if (tools_.empty()) return 0.0f;
    const float button = std::floor(ImGui::GetFontSize() * 1.75f);
    // groups in the order their first tool was added (the editor's Transform first)
    std::vector<std::string> groups;
    for (const Entry& e : tools_)
        if (std::find(groups.begin(), groups.end(), e.tool->group) == groups.end()) groups.push_back(e.tool->group);
    struct Item {
        std::shared_ptr<PaletteTool> tool;
        std::string owner;
        bool enabled;
    };
    std::vector<std::vector<Item>> items(groups.size());
    std::vector<size_t> groupSizes(groups.size(), 0);
    size_t rows = 0;
    ++inCallback_;  // a tool failing in `available` is removed after this loop, not under it
    for (size_t g = 0; g < groups.size(); ++g) {
        bool any = false;
        for (const Entry& e : tools_) {
            if (e.tool->group != groups[g]) continue;
            const bool ok = available(e);
            any |= ok;
            ++groupSizes[g];
            items[g].push_back({e.tool, e.owner, ok});
        }
        if (!any) items[g].resize(1);  // a group with nothing to use: one greyed out button
        rows += items[g].size();
    }
    --inCallback_;
    finishCalls();
    // one column while it fits the view's height, more columns in a small view
    const float step = button + 2.0f;
    const size_t fit = static_cast<size_t>(std::max(1.0f, (size.y - 24.0f - static_cast<float>(groups.size()) * 6.0f) / step));
    const int cols = static_cast<int>(std::clamp<size_t>((rows + fit - 1) / fit, 1, 4));

    // where the user clicked: switched after the panel is drawn (a switch may change the list)
    std::string clicked;
    ImGui::PushID("##scenePalette");
    beginPanel("##scenePalette", ImVec2(origin.x + 6.0f, origin.y + 6.0f));
    for (size_t g = 0; g < groups.size(); ++g) {
        if (g > 0) {  // a thin line between groups
            ImGui::Dummy(ImVec2(button * static_cast<float>(cols), 3.0f));
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x + 3, (a.y + b.y) * 0.5f), ImVec2(b.x - 3, (a.y + b.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Separator));
        }
        const bool collapsed = items[g].size() == 1 && !items[g][0].enabled && groupSizes[g] > 1;
        for (size_t i = 0; i < items[g].size(); ++i) {
            const Item& it = items[g][i];
            if (i % static_cast<size_t>(cols)) ImGui::SameLine();
            ImGui::PushID(it.tool->id.c_str());
            const std::string tip = collapsed ? std::string(text(it.owner, groups[g])) + "\n" + text(it.owner, it.tool->unavailableHint)
                                              : tooltipOf(*it.tool, it.owner, it.enabled);
            if (toolButton(*it.tool, it.owner, "##tool", it.tool->id == active_, it.enabled, button, tip)) clicked = it.tool->id;
            ImGui::PopID();
        }
    }
    const float width = ImGui::GetWindowSize().x + 6.0f;
    endPanel();

    optionsWidth_ = 0.0f;
    if (Entry* e = find(active_); e && e->tool->options) drawOptions(*e, origin, size);
    ImGui::PopID();
    if (!clicked.empty()) {
        if (clicked == active_) activateDefault();  // a second click on the active tool puts it away
        else activate(clicked);
    }
    return width;
}

void EditorScenePalette::drawOptions(Entry& e, ImVec2 origin, ImVec2 size) {
    const std::shared_ptr<PaletteTool> tool = e.tool;  // the entry may move while the options run (tools added)
    const std::string owner = e.owner;
    const float fs = ImGui::GetFontSize();
    const float width = std::floor(std::clamp(fs * 19.0f, std::min(fs * 12.0f, size.x * 0.5f), std::max(fs * 12.0f, size.x * 0.45f)));
    optionsWidth_ = width + 6.0f;
    bool open = std::find(collapsedOptions_.begin(), collapsedOptions_.end(), tool->id) == collapsedOptions_.end();
    ImGui::SetCursorScreenPos(ImVec2(std::floor(origin.x + size.x - width - 6.0f), std::floor(origin.y + 6.0f)));
    ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
    bg.w = 0.95f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::rounding(ui::Shape::Card));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 5));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, std::max(fs * 4.0f, size.y - 12.0f)));
    if (ImGui::BeginChild("##sceneToolOptions", ImVec2(width, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders, ImGuiWindowFlags_NoSavedSettings)) {
        // the title: which tool these options are for; a click folds them away
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##optionsTitle", false, 0, ImVec2(0, fs * 1.3f))) open = !open;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", open ? tr("Hide the tool's options") : tr("Show the tool's options"));
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float h = fs * 1.3f;
        ui::drawIcon(d, open ? ui::Icon::ChevronDown : ui::Icon::ChevronRight, ImVec2(at.x + fs * 0.5f, at.y + h * 0.5f), fs * 0.8f,
                     ImGui::GetColorU32(ImGuiCol_TextDisabled));
        const ImVec2 iconAt(at.x + fs * 1.6f, at.y + h * 0.5f);
        if (tool->drawIcon) tool->drawIcon(d, iconAt, fs, ui::accentColor());
        else ui::drawIcon(d, tool->icon, iconAt, fs, ui::accentColor());
        const char* label = text(owner, tool->label);
        d->AddText(ImVec2(at.x + fs * 2.5f, at.y + (h - fs) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), label);
        ui::logItemText(label);
        if (open) {
            ImGui::Separator();
            ImGui::PushID(tool->id.c_str());
            call(e, "Scene tool options", tool->options);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    const auto it = std::find(collapsedOptions_.begin(), collapsedOptions_.end(), tool->id);
    if (open && it != collapsedOptions_.end()) collapsedOptions_.erase(it);
    if (!open && it == collapsedOptions_.end()) collapsedOptions_.push_back(tool->id);
}

}  // namespace me::editor
