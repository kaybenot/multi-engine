#include "EffectsUi.h"

#include <algorithm>
#include <cstring>
#include <map>

#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor::audioui {

using namespace me::audio;

namespace {

const PluginInfo* infoOf(const EffectElement& e) {
    const PluginFactory* f = findPlugin(e.plugin);
    return f ? f->info : nullptr;
}

ui::ValueSpec specOf(const ParamInfo& p) {
    ui::ValueSpec s;
    s.min = p.min;
    s.max = p.max;
    s.defaultValue = p.defaultValue;
    s.scale = p.scale == ParamScale::Log ? ui::ValueScale::Log : p.scale == ParamScale::Decibel ? ui::ValueScale::Decibel : ui::ValueScale::Linear;
    s.unit = p.unit ? p.unit : "";
    s.integer = p.type == ParamType::Integer;
    return s;
}

const char* categoryOrder[] = {"Filter", "Dynamics", "Space", "Modulation", "Distortion", "Pitch", "Utility", "Meter", "Spatial"};

}  // namespace

std::string elementName(const EffectElement& e) {
    if (const PluginInfo* info = infoOf(e)) return tr(info->name);
    return trf("Missing: {}", e.plugin);
}

EffectElement newElement(const std::vector<EffectElement>& chain, const PluginInfo& info) {
    EffectElement e;
    e.plugin = info.id;
    for (int n = 1;; ++n) {
        const std::string id = "fx" + std::to_string(n);
        if (std::none_of(chain.begin(), chain.end(), [&](const EffectElement& o) { return o.id == id; })) {
            e.id = id;
            break;
        }
    }
    for (int i = 0; i < info.paramCount; ++i) e.params.emplace_back(info.params[i].id, info.params[i].defaultValue);
    return e;
}

std::string pluginMenu(bool allowSpatial) {
    std::map<std::string, std::vector<PluginFactory>> byCategory;
    for (const PluginFactory& f : plugins()) {
        if (f.info->kind != PluginKind::Effect || (f.info->flags & kPluginHidden)) continue;
        if ((f.info->flags & kPluginSpatial) && !allowSpatial) continue;
        byCategory[f.info->category ? f.info->category : "Utility"].push_back(f);
    }
    std::string chosen;
    std::vector<std::string> order(std::begin(categoryOrder), std::end(categoryOrder));
    for (const auto& [category, list] : byCategory)
        if (std::find(order.begin(), order.end(), category) == order.end()) order.push_back(category);
    for (const std::string& category : order) {
        auto it = byCategory.find(category);
        if (it == byCategory.end()) continue;
        if (!ImGui::BeginMenu(tr(category.c_str()))) continue;
        for (const PluginFactory& f : it->second) {
            if (ImGui::MenuItem(tr(f.info->name))) chosen = f.info->id;
            if (f.info->description && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(f.info->description));
        }
        ImGui::EndMenu();
    }
    return chosen;
}

bool effectControls(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool wide) {
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    const char* group = nullptr;
    int inRow = 0;
    const int perRow = wide ? 6 : 3;
    for (int i = 0; i < info.paramCount; ++i) {
        const ParamInfo& p = info.params[i];
        if (p.group && (!group || std::strcmp(group, p.group) != 0)) {
            group = p.group;
            ImGui::TextDisabled("%s", tr(p.group));
            inRow = 0;
        }
        float value = e.param(p.id, p.defaultValue);
        ImGui::PushID(p.id);
        if (p.type == ParamType::Toggle) {
            if (inRow > 0) ImGui::NewLine();
            bool on = value > 0.5f;
            if (ImGui::Checkbox(tr(p.name), &on)) {
                e.setParam(p.id, on ? 1.0f : 0.0f);
                changed = true;
            }
            inRow = 0;
        } else if (p.type == ParamType::Choice && p.choices && p.choiceCount > 0) {
            if (inRow > 0) ImGui::NewLine();
            int index = std::clamp(static_cast<int>(value + 0.5f), 0, p.choiceCount - 1);
            ImGui::SetNextItemWidth(fs * 8);
            if (ImGui::BeginCombo(tr(p.name), tr(p.choices[index]))) {
                for (int k = 0; k < p.choiceCount; ++k)
                    if (ImGui::Selectable(tr(p.choices[k]), k == index)) {
                        e.setParam(p.id, static_cast<float>(k));
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            inRow = 0;
        } else {
            if (inRow > 0 && inRow < perRow) ImGui::SameLine();
            if (inRow >= perRow) inRow = 0;
            if (ui::knob(tr(p.name), &value, specOf(p))) {
                e.setParam(p.id, value);
                changed = true;
            }
            ++inRow;
        }
        ImGui::PopID();
    }
    // a sidechain: what keys it
    if ((info.flags & kPluginSidechain) && !ctx.sidechainValues.empty()) {
        ImGui::NewLine();
        ImGui::SetNextItemWidth(fs * 9);
        auto label = [&](const std::string& v) -> std::string {
            for (size_t k = 0; k < ctx.sidechainValues.size(); ++k)
                if (ctx.sidechainValues[k] == v) return k < ctx.sidechainLabels.size() ? ctx.sidechainLabels[k] : v;
            return v;
        };
        if (ImGui::BeginCombo(tr("Driven by"), e.sidechain.empty() ? tr("its own level") : label(e.sidechain).c_str())) {
            if (ImGui::Selectable(tr("its own level"), e.sidechain.empty())) e.sidechain.clear(), changed = true;
            for (size_t k = 0; k < ctx.sidechainValues.size(); ++k)
                if (ImGui::Selectable(label(ctx.sidechainValues[k]).c_str(), ctx.sidechainValues[k] == e.sidechain)) e.sidechain = ctx.sidechainValues[k], changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Ducking: it gets quieter while another bus or track is loud (music under dialogue: put a compressor on Music, driven by Dialogue)."));
    }
    if (ctx.readout && (std::strcmp(info.id, "me.compressor") == 0 || std::strcmp(info.id, "me.limiter") == 0)) {
        const float gr = ctx.readout(e.id, 0);
        ImGui::TextDisabled("%s", trf("Gain reduction {:.1f} dB", gr).c_str());
    }
    return changed;
}

bool chainList(const char* id, std::vector<EffectElement>& chain, const ChainContext& ctx, float width) {
    bool changed = false;
    int remove = -1, moveUp = -1;
    ImGui::PushID(id);
    for (int i = 0; i < static_cast<int>(chain.size()); ++i) {
        EffectElement& e = chain[static_cast<size_t>(i)];
        const PluginInfo* info = infoOf(e);
        ImGui::PushID(e.id.c_str());
        if (e.bypass || !info) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
        const bool clicked = ui::button(elementName(e).c_str(), info ? ui::Icon::None : ui::Icon::Warning, nullptr, false, width);
        if (e.bypass || !info) ImGui::PopStyleVar();
        if (clicked && info) ImGui::OpenPopup("effect");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", info ? tr("Click: its settings. Right-click: move, bypass, remove.")
                                         : tr("Its plugin is not here (a package that is off?): it passes the sound through and keeps its settings."));
        if (ImGui::BeginPopupContextItem("effectMenu")) {
            if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed = true;
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) moveUp = i;
            if (ImGui::MenuItem(tr("Move down"), nullptr, false, i + 1 < static_cast<int>(chain.size()))) moveUp = i + 1;
            if (ImGui::MenuItem(tr("Remove"))) remove = i;
            ImGui::EndPopup();
        }
        if (info && ImGui::BeginPopup("effect")) {
            ImGui::TextUnformatted(tr(info->name));
            ImGui::SameLine();
            changed |= ImGui::Checkbox(tr("Bypass"), &e.bypass);
            changed |= effectControls(e, *info, ctx, false);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (moveUp > 0) {
        std::swap(chain[static_cast<size_t>(moveUp)], chain[static_cast<size_t>(moveUp - 1)]);
        changed = true;
    }
    if (remove >= 0) {
        chain.erase(chain.begin() + remove);
        changed = true;
    }
    if (ui::button(tr("+ Effect"), ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("addEffect");
    if (ImGui::BeginPopup("addEffect")) {
        const std::string chosen = pluginMenu(ctx.allowSpatial);
        if (!chosen.empty())
            if (const PluginFactory* f = findPlugin(chosen)) {
                chain.push_back(newElement(chain, *f->info));
                changed = true;
            }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool chainRack(const char* id, std::vector<EffectElement>& chain, const ChainContext& ctx) {
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    int remove = -1, moveFrom = -1, moveTo = -1;
    ImGui::PushID(id);
    const float height = std::max(fs * 9.0f, ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize - 4.0f);
    if (ImGui::BeginChild("rack", ImVec2(0, height + ImGui::GetStyle().ScrollbarSize), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        for (int i = 0; i < static_cast<int>(chain.size()); ++i) {
            EffectElement& e = chain[static_cast<size_t>(i)];
            const PluginInfo* info = infoOf(e);
            int knobs = 0;
            if (info)
                for (int p = 0; p < info->paramCount; ++p) knobs += info->params[p].type == ParamType::Float || info->params[p].type == ParamType::Integer;
            const float width = fs * (info && knobs >= 3 ? 17.5f : 12.0f);
            ImGui::PushID(e.id.c_str());
            if (i > 0) ImGui::SameLine();
            if (ImGui::BeginChild("device", ImVec2(width, height), ImGuiChildFlags_Borders)) {
                // the title: drag it to move the device
                if (ui::iconButton("bypass", e.bypass ? ui::Icon::EyeOff : ui::Icon::Eye, e.bypass ? tr("Bypassed: click to turn it on") : tr("On: click to bypass"), !e.bypass))
                    e.bypass = !e.bypass, changed = true;
                ImGui::SameLine();
                ImGui::Selectable(elementName(e).c_str(), false, ImGuiSelectableFlags_None, ImVec2(std::max(fs, ImGui::GetContentRegionAvail().x - fs * 1.8f), 0));
                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("ME_AUDIO_EFFECT", &i, sizeof(int));
                    ImGui::TextUnformatted(elementName(e).c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_AUDIO_EFFECT"); p && p->DataSize == sizeof(int)) {
                        std::memcpy(&moveFrom, p->Data, sizeof(int));
                        moveTo = i;
                    }
                    ImGui::EndDragDropTarget();
                }
                if (ImGui::IsItemHovered() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left) && info && info->description)
                    ImGui::SetTooltip("%s", tr(info->description));
                ImGui::SameLine();
                if (ui::iconButton("menu", ui::Icon::Dots, tr("Move, remove"))) ImGui::OpenPopup("deviceMenu");
                if (ImGui::BeginPopup("deviceMenu")) {
                    if (ImGui::MenuItem(tr("Move left"), nullptr, false, i > 0)) moveFrom = i, moveTo = i - 1;
                    if (ImGui::MenuItem(tr("Move right"), nullptr, false, i + 1 < static_cast<int>(chain.size()))) moveFrom = i, moveTo = i + 1;
                    if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed = true;
                    if (ImGui::MenuItem(tr("Remove"))) remove = i;
                    ImGui::EndPopup();
                }
                ImGui::Separator();
                if (!info) {
                    ui::helpBox(trf("The plugin {} is not here (a package that is off?). The sound goes past it; its settings stay in the file.", e.plugin).c_str(), 1);
                } else {
                    if (e.bypass) ImGui::BeginDisabled();
                    changed |= effectControls(e, *info, ctx, false);
                    if (e.bypass) ImGui::EndDisabled();
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
        if (!chain.empty()) ImGui::SameLine();
        if (ui::button(tr("+ Effect"), ui::Icon::Plus, tr("Add an effect at the end of the chain"))) ImGui::OpenPopup("addEffect");
        if (ImGui::BeginPopup("addEffect")) {
            const std::string chosen = pluginMenu(ctx.allowSpatial);
            if (!chosen.empty())
                if (const PluginFactory* f = findPlugin(chosen)) {
                    chain.push_back(newElement(chain, *f->info));
                    changed = true;
                }
            ImGui::EndPopup();
        }
        if (chain.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", tr("No effects: + Effect adds one (EQ, compressor, reverb ...)."));
        }
    }
    ImGui::EndChild();
    if (moveFrom >= 0 && moveTo >= 0 && moveFrom != moveTo && moveFrom < static_cast<int>(chain.size()) && moveTo < static_cast<int>(chain.size())) {
        EffectElement moved = chain[static_cast<size_t>(moveFrom)];
        chain.erase(chain.begin() + moveFrom);
        chain.insert(chain.begin() + moveTo, std::move(moved));
        changed = true;
    }
    if (remove >= 0) {
        chain.erase(chain.begin() + remove);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::audioui
