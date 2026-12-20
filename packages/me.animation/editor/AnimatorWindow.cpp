#include "AnimatorWindow.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/world/World.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;

namespace {
constexpr float kStateW = 150.0f, kStateH = 46.0f;
constexpr const char* kOpLabels[] = {">", "<", "==", "!=", "true", "false", "trigger"};

bool inputString(const char* label, std::string& value) {
    char buf[64];
    std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    ImGui::InputText(label, buf, sizeof(buf));
    if (!ImGui::IsItemDeactivatedAfterEdit() || value == buf) return false;
    value = buf;
    return true;
}

float distanceToSegment(ImVec2 p, ImVec2 a, ImVec2 b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float x = a.x + dx * t - p.x, y = a.y + dy * t - p.y;
    return std::sqrt(x * x + y * y);
}
}  // namespace

AnimatorWindow::AnimatorWindow() {
    doc_.bind({
        .snapshot = [this] { return c_.toJson(); },
        .restore = [this](const nlohmann::json& j) {
            AnimatorController::fromJson(j, c_);
            layer_ = std::min(layer_, static_cast<int>(c_.layers.size()));
            layerForced_ = true;
            selectedState_ = selectedTransition_ = -1;
        },
        .save = [this](std::string* error) { return writeAnimatorController(path_, c_, error); },
    });
}

void AnimatorWindow::open(const fs::path& file) {
    if (file == path_ && loaded_) return;
    doc_.guard([this, file] { load(file); });
}

void AnimatorWindow::drawWindow(EditorContext& context, bool& open) {
    ImGui::SetNextWindowSize(ImVec2(1000, 560), ImGuiCond_FirstUseEver);
    const bool visible = ImGui::Begin(doc_.title(tr("Animator"), "Animator").c_str(), &open);
    if (visible) {
        doc_.handleShortcuts();
        draw(context);
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first (the window stays meanwhile)
        open = true;
        doc_.guard([&open] { open = false; });
    }
    doc_.endFrame();
    doc_.drawGuard();
}

void AnimatorWindow::load(const fs::path& file) {
    path_ = file;
    std::string error;
    loaded_ = readAnimatorController(path_, c_, &error);
    error_ = error;
    layer_ = 0;
    selectedState_ = selectedTransition_ = -1;
    linkingFrom_ = dragging_ = -2;
    // "Any State" above the states, the view centered on all of them
    float minX = 0, minY = 0, maxX = 0, maxY = 0;
    for (size_t i = 0; i < m().states.size(); ++i) {
        const AnimatorStateDef& st = m().states[i];
        minX = i ? std::min(minX, st.x) : st.x;
        maxX = i ? std::max(maxX, st.x) : st.x;
        minY = i ? std::min(minY, st.y) : st.y;
        maxY = i ? std::max(maxY, st.y) : st.y;
    }
    anyX_ = minX;
    anyY_ = minY - 110.0f;
    panX_ = -(minX + maxX) * 0.5f;
    panY_ = -(anyY_ + maxY) * 0.5f;
    doc_.opened();
}

void AnimatorWindow::reloadIfShowing(const fs::path& file) {
    if (!path_.empty() && file == path_ && !doc_.dirty()) load(file);  // changed by a tool; unsaved edits win
}

int AnimatorWindow::addState(const std::string& base, float x, float y) {
    std::string name = base;
    for (int i = 2; m().findState(name) >= 0; ++i) name = base + " " + std::to_string(i);
    AnimatorStateDef s;
    s.name = name;
    s.hash = nameHash(name);
    s.x = x;
    s.y = y;
    m().states.push_back(std::move(s));
    return static_cast<int>(m().states.size()) - 1;
}

void AnimatorWindow::removeState(int index) {
    m().transitions.erase(std::remove_if(m().transitions.begin(), m().transitions.end(), [&](const AnimatorTransition& t) { return t.from == index || t.to == index; }),
                         m().transitions.end());
    for (AnimatorTransition& t : m().transitions) {
        if (t.from > index) --t.from;
        if (t.to > index) --t.to;
    }
    m().states.erase(m().states.begin() + index);
    if (m().defaultState == index) m().defaultState = 0;
    else if (m().defaultState > index) --m().defaultState;
    selectedState_ = selectedTransition_ = -1;
}

void AnimatorWindow::draw(EditorContext& context) {
    if (path_.empty()) {
        ::me::editor::ui::hint(tr("Double-click an .animator file (Project panel) to edit it here."));
        return;
    }
    if (!loaded_) {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
        return;
    }
    ImGui::TextUnformatted(pathToUtf8(path_.filename()).c_str());
    ImGui::SameLine();
    ::me::editor::ui::hint(tr("(right-click the graph: new state; right-click a state: transition, default, delete)"));
    drawLayerTabs();
    const float side = 300.0f;
    ImGui::BeginChild("##left", ImVec2(side, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    drawParameters();
    if (layer_ > 0) drawLayerSettings();
    ImGui::Spacing();
    drawSelection(context);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##graph", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawGraph(context);
    ImGui::EndChild();
}

namespace {
const char* presetLabel(const std::string& preset) {  // what the mask menu shows (translated by the caller)
    static const std::pair<const char*, const char*> kLabels[] = {{"upperBody", "Upper body"}, {"lowerBody", "Lower body"}, {"head", "Head"},
                                                                 {"arms", "Arms"},           {"leftArm", "Left arm"},     {"rightArm", "Right arm"},
                                                                 {"legs", "Legs"}};
    for (const auto& [id, label] : kLabels)
        if (preset == id) return label;
    return preset.c_str();
}
}  // namespace

void AnimatorWindow::drawLayerTabs() {
    if (!ImGui::BeginTabBar("##layers")) return;
    for (int l = 0; l < c_.layerCount(); ++l) {
        const std::string label = (l == 0 ? std::string(tr("Base")) : c_.layers[static_cast<size_t>(l) - 1].name) + "###layer" + std::to_string(l);
        // a tab chosen by code (a new layer, undo) is selected once; afterwards clicks decide
        const bool force = layerForced_ && l == layer_;
        if (ImGui::BeginTabItem(label.c_str(), nullptr, force ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (!layerForced_ && layer_ != l) layer_ = l, selectedState_ = selectedTransition_ = -1, linkingFrom_ = -2;
            ImGui::EndTabItem();
        }
    }
    layerForced_ = false;
    if (c_.layerCount() < AnimatorController::kMaxLayers && ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing)) {
        AnimatorLayer layer;
        layer.name = "Layer " + std::to_string(c_.layers.size() + 1);
        for (int i = 2; c_.findLayer(layer.name) >= 0; ++i) layer.name = "Layer " + std::to_string(c_.layers.size() + i);
        AnimatorStateDef empty;  // a layer starts in a state that plays nothing (its weight then does nothing)
        empty.name = "Empty";
        empty.hash = nameHash(empty.name);
        layer.machine.states.push_back(empty);
        c_.layers.push_back(std::move(layer));
        c_.shareParameters();
        layer_ = c_.layerCount() - 1;
        layerForced_ = true;
        selectedState_ = selectedTransition_ = -1;
        doc_.changed(tr("Add Layer"));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A layer: a state machine of its own over the base (an upper-body attack while walking, breathing on top)."));
    ImGui::EndTabBar();
}

void AnimatorWindow::drawLayerSettings() {
    AnimatorLayer& l = c_.layers[static_cast<size_t>(layer_) - 1];
    ImGui::SeparatorText(tr("Layer"));
    bool changed = false;
    ImGui::SetNextItemWidth(160);
    if (inputString(tr("Name"), l.name)) changed = true;
    int blend = static_cast<int>(l.blend);
    const char* blends[] = {tr("Override"), tr("Additive")};
    ImGui::SetNextItemWidth(160);
    if (ImGui::Combo(tr("Blend"), &blend, blends, 2)) l.blend = static_cast<LayerBlend>(blend), changed = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Override: the layer's pose replaces the bones of its mask (by its weight). Additive: its clips' change from their first frame (or additive clips) is added to what plays under it."));
    ImGui::SetNextItemWidth(160);
    ImGui::SliderFloat(tr("Weight"), &l.weight, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    // the weight parameter: none or one of the controller's
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo(tr("Weight parameter"), l.weightParameter.empty() ? tr("(none)") : l.weightParameter.c_str())) {
        if (ImGui::Selectable(tr("(none)"), l.weightParameter.empty())) l.weightParameter.clear(), changed = true;
        for (const AnimatorParameter& p : c_.parameters)
            if (p.type == ParameterType::Float && ImGui::Selectable(p.name.c_str(), p.name == l.weightParameter)) l.weightParameter = p.name, changed = true;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The weight times this parameter (Animation.SetFloat): the layer fades in and out with it. Animation.SetLayerWeight sets the weight itself."));
    // the mask
    size_t presetCount = 0;
    const char* const* presets = boneMaskPresets(presetCount);
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo(tr("Mask"), l.mask.preset.empty() ? tr("(all bones)") : tr(presetLabel(l.mask.preset)))) {
        if (ImGui::Selectable(tr("(all bones)"), l.mask.preset.empty())) l.mask.preset.clear(), changed = true;
        for (size_t i = 0; i < presetCount; ++i)
            if (ImGui::Selectable(tr(presetLabel(presets[i])), l.mask.preset == presets[i])) l.mask.preset = presets[i], changed = true;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("A part of a humanoid (bones found by name: Mixamo, UE, Rigify, VRM, ...); add bones below for other skeletons."));
    auto boneList = [&](const char* label, std::vector<std::string>& bones) {
        std::string joined;
        for (const std::string& b : bones) joined += (joined.empty() ? "" : ", ") + b;
        ImGui::SetNextItemWidth(160);
        if (inputString(label, joined)) {
            bones.clear();
            size_t at = 0;
            while (at <= joined.size()) {
                size_t end = joined.find(',', at);
                if (end == std::string::npos) end = joined.size();
                std::string b = joined.substr(at, end - at);
                b.erase(0, b.find_first_not_of(' '));
                b.erase(b.find_last_not_of(' ') + 1);
                if (!b.empty()) bones.push_back(b);
                at = end + 1;
            }
            changed = true;
        }
    };
    boneList(tr("Bones"), l.mask.bones);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Bone names (comma separated), each with the bones below it."));
    boneList(tr("Except"), l.mask.exclude);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Bones (with the bones below them) the layer leaves alone."));
    if (ui::button(tr("Delete Layer"))) {
        c_.layers.erase(c_.layers.begin() + (layer_ - 1));
        layer_ = std::min(layer_, static_cast<int>(c_.layers.size()));
        layerForced_ = true;
        selectedState_ = selectedTransition_ = -1;
        doc_.changed(tr("Delete Layer"));
        return;
    }
    ::me::editor::ui::hint(tr("Game code: Animation.SetLayerWeight(entity, \"Name\", weight), Animation.IsInState(entity, \"State\", layer)."));
    if (changed) c_.shareParameters(), doc_.changed();
}

void AnimatorWindow::drawParameters() {
    ImGui::SeparatorText(tr("Parameters"));
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < c_.parameters.size(); ++i) {
        AnimatorParameter& p = c_.parameters[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(110);
        if (inputString("##name", p.name)) {
            p.hash = nameHash(p.name);
            changed = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70);
        int type = static_cast<int>(p.type);
        const char* types[] = {"float", "bool", "trigger"};
        if (ImGui::Combo("##type", &type, types, 3)) p.type = static_cast<ParameterType>(type), changed = true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(55);
        if (p.type == ParameterType::Float) {
            ImGui::DragFloat("##def", &p.defaultValue, 0.01f, 0, 0, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
        } else if (p.type == ParameterType::Bool) {
            bool v = p.defaultValue != 0.0f;
            if (ImGui::Checkbox("##def", &v)) p.defaultValue = v ? 1.0f : 0.0f, changed = true;
        } else {
            ImGui::Dummy(ImVec2(55, 1));
        }
        ImGui::SameLine();
        if (ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) c_.parameters.erase(c_.parameters.begin() + remove), changed = true;
    if (ui::smallButton(tr("+ Parameter"))) {
        AnimatorParameter p;
        p.name = "Parameter";
        for (int i = 2; c_.findParameter(nameHash(p.name)); ++i) p.name = "Parameter " + std::to_string(i);
        p.hash = nameHash(p.name);
        c_.parameters.push_back(p);
        changed = true;
    }
    if (c_.parameters.size() > static_cast<size_t>(me::AnimationParameters::kSlots))
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("An entity holds at most 8 parameters."));
    if (changed) c_.shareParameters(), doc_.changed();
}

bool AnimatorWindow::drawMotionPicker(EditorContext& context, AnimatorStateDef& s) {
    bool changed = false;
    AssetDatabase& assets = context.assets();
    const std::string label = s.motion ? assets.displayName(s.motion) : tr("(none: bind pose)");
    if (ImGui::BeginCombo(tr("Motion"), label.c_str())) {
        std::vector<const AssetInfo*> list;
        for (const AssetInfo* info : assets.all())
            if (info->type == AssetType::Model || (info->type == AssetType::Animation && info->path.extension() == ".blendtree")) list.push_back(info);
        std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
        for (const AssetInfo* info : list) {
            if (info->type == AssetType::Model) {
                auto set = AnimationAssets::instance().clips(info->id, true);
                if (!set || set->clips.empty()) continue;
                for (const AnimationClip& clip : set->clips) {
                    const std::string row = info->relative + "  :  " + clip.name;
                    if (ImGui::Selectable(row.c_str(), s.motion == info->id && s.clip == clip.name)) s.motion = info->id, s.clip = clip.name, changed = true;
                }
            } else if (ImGui::Selectable((info->relative + "  [" + tr("blend tree") + "]").c_str(), s.motion == info->id)) {
                s.motion = info->id;
                s.clip.clear();
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            if (const AssetInfo* info = assets.find(id)) {
                s.motion = id;
                s.clip.clear();
                if (info->type == AssetType::Model)
                    if (auto set = AnimationAssets::instance().clips(id, true); set && !set->clips.empty()) s.clip = set->clips.front().name;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    return changed;
}

void AnimatorWindow::drawSelection(EditorContext& context) {
    bool changed = false;
    if (selectedState_ >= 0 && static_cast<size_t>(selectedState_) < m().states.size()) {
        AnimatorStateDef& s = m().states[static_cast<size_t>(selectedState_)];
        ImGui::SeparatorText(tr("State"));
        std::string name = s.name;
        if (inputString(tr("Name"), name) && !name.empty() && m().findState(name) < 0) {
            s.name = name;
            s.hash = nameHash(name);
            changed = true;
        }
        changed |= drawMotionPicker(context, s);
        ImGui::DragFloat(tr("Speed"), &s.speed, 0.01f, -4.0f, 4.0f, "%.2f");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        changed |= ImGui::Checkbox(tr("Loop"), &s.loop);
        if (m().defaultState != selectedState_ && ui::button(tr("Set as default state"))) m().defaultState = selectedState_, changed = true;
        ImGui::SeparatorText(tr("Events"));
        int remove = -1;
        for (size_t i = 0; i < s.events.size(); ++i) {
            AnimatorEventDef& ev = s.events[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(90);
            changed |= inputString("##n", ev.name);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80);
            ImGui::SliderFloat("##t", &ev.time, 0.0f, 1.0f, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SameLine();
            changed |= ImGui::Checkbox(tr("server"), &ev.server);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("On: a gameplay event, emitted on the server (damage, ...). Off: cosmetic, emitted on clients (footsteps, sounds)."));
            ImGui::SameLine();
            if (ui::smallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) s.events.erase(s.events.begin() + remove), changed = true;
        if (ui::smallButton(tr("+ Event"))) s.events.push_back({"Event", 0.5f, true}), changed = true;
    } else if (selectedTransition_ >= 0 && static_cast<size_t>(selectedTransition_) < m().transitions.size()) {
        AnimatorTransition& t = m().transitions[static_cast<size_t>(selectedTransition_)];
        ImGui::SeparatorText(tr("Transition"));
        ImGui::Text("%s -> %s", t.from < 0 ? tr("Any State") : m().states[static_cast<size_t>(t.from)].name.c_str(), m().states[static_cast<size_t>(t.to)].name.c_str());
        bool hasExit = t.exitTime >= 0.0f;
        if (ImGui::Checkbox(tr("Exit time"), &hasExit)) t.exitTime = hasExit ? 1.0f : -1.0f, changed = true;
        if (hasExit) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90);
            ImGui::DragFloat("##exit", &t.exitTime, 0.01f, 0.0f, 10.0f, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
        }
        ImGui::DragFloat(tr("Fade (s)"), &t.duration, 0.01f, 0.0f, 5.0f, "%.2f");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        int blend = t.crossFade ? 1 : 0;
        const char* blends[] = {tr("Inertialized"), tr("Cross-fade")};
        if (ImGui::Combo(tr("Blend"), &blend, blends, 2)) t.crossFade = blend == 1, changed = true;
        ImGui::SetItemTooltip("%s", tr("Inertialized: only the new state plays and the difference from the pose on screen fades out. "
                                       "Cross-fade: both states play and are mixed."));
        ImGui::SeparatorText(tr("Conditions"));
        int remove = -1;
        for (size_t i = 0; i < t.conditions.size(); ++i) {
            AnimatorCondition& cond = t.conditions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(100);
            if (ImGui::BeginCombo("##p", cond.parameter.empty() ? "-" : cond.parameter.c_str())) {
                for (const AnimatorParameter& p : c_.parameters)
                    if (ImGui::Selectable(p.name.c_str(), p.hash == cond.hash)) {
                        cond.parameter = p.name;
                        cond.hash = p.hash;
                        if (p.type == ParameterType::Trigger) cond.op = ConditionOp::Triggered;
                        else if (p.type == ParameterType::Bool) cond.op = ConditionOp::True;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70);
            int op = static_cast<int>(cond.op);
            if (ImGui::Combo("##op", &op, kOpLabels, 7)) cond.op = static_cast<ConditionOp>(op), changed = true;
            if (cond.op <= ConditionOp::NotEqual) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(60);
                ImGui::DragFloat("##v", &cond.value, 0.01f, 0, 0, "%.2f");
                changed |= ImGui::IsItemDeactivatedAfterEdit();
            }
            ImGui::SameLine();
            if (ui::smallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) t.conditions.erase(t.conditions.begin() + remove), changed = true;
        if (ui::smallButton(tr("+ Condition"))) {
            AnimatorCondition cond;
            if (!c_.parameters.empty()) cond.parameter = c_.parameters.front().name, cond.hash = c_.parameters.front().hash;
            t.conditions.push_back(cond);
            changed = true;
        }
        if (t.conditions.empty() && t.exitTime < 0.0f) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No condition and no exit time: it is never taken."));
        ImGui::Spacing();
        if (ui::button(tr("Delete transition"))) {
            m().transitions.erase(m().transitions.begin() + selectedTransition_);
            selectedTransition_ = -1;
            changed = true;
        }
    } else {
        ImGui::TextDisabled("%s", tr("Select a state or a transition."));
    }
    if (changed) doc_.changed();
}

void AnimatorWindow::drawGraph(EditorContext& context) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool canvasHovered = ImGui::IsItemHovered();
    const ImVec2 center(origin.x + size.x * 0.5f + panX_, origin.y + size.y * 0.5f + panY_);
    auto toScreen = [&](float x, float y) { return ImVec2(center.x + x, center.y + y); };
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    dl->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    // grid
    for (float gx = std::fmod(center.x - origin.x, 40.0f); gx < size.x; gx += 40.0f)
        dl->AddLine(ImVec2(origin.x + gx, origin.y), ImVec2(origin.x + gx, origin.y + size.y), ui::color(ui::Role::Grid, 0.5f));
    for (float gy = std::fmod(center.y - origin.y, 40.0f); gy < size.y; gy += 40.0f)
        dl->AddLine(ImVec2(origin.x, origin.y + gy), ImVec2(origin.x + size.x, origin.y + gy), ui::color(ui::Role::Grid, 0.5f));
    if (canvasHovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        panX_ += ImGui::GetIO().MouseDelta.x;
        panY_ += ImGui::GetIO().MouseDelta.y;
    }

    // the selected entity in play mode: which state it is in (this client's machine)
    int liveState = -1, liveNext = -1;
    float liveTime = 0.0f;
    if (World* world = context.viewedWorld(); world && context.playSession()) {
        const EntityId e = context.selectedEntity();
        const ComponentId id = world->registry().idOf(kAnimatorName);
        const auto* a = id != kInvalidComponent && e != kInvalidEntity ? static_cast<const Animator*>(world->get(id, e)) : nullptr;
        const AssetInfo* info = a ? context.assets().find(a->controller) : nullptr;
        if (info && info->path == path_)
            if (const AnimationSystem* sys = AnimationSystem::forWorld(*world))
                if (const MachineState* ms = sys->machine(e, layer_)) liveState = ms->state, liveNext = ms->next, liveTime = ms->time;
        if (info && info->path == path_ && liveState < 0) {  // e.g. the server world: its replicated state
            if (layer_ == 0) {
                liveState = m().findStateHash(a->state);
            } else if (const ComponentId lid = world->registry().idOf(kAnimatorLayersName); lid != kInvalidComponent) {
                if (const auto* l = static_cast<const AnimatorLayers*>(world->get(lid, e))) liveState = m().findStateHash(l->state(layer_));
            }
        }
    }

    auto rectOf = [&](int s) {
        const ImVec2 p = s < 0 ? toScreen(anyX_, anyY_) : toScreen(m().states[static_cast<size_t>(s)].x, m().states[static_cast<size_t>(s)].y);
        return std::pair{ImVec2(p.x - kStateW * 0.5f, p.y - kStateH * 0.5f), ImVec2(p.x + kStateW * 0.5f, p.y + kStateH * 0.5f)};
    };
    auto centerOf = [&](int s) {
        auto [a, b] = rectOf(s);
        return ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    };
    auto hit = [&](int s) {
        auto [a, b] = rectOf(s);
        return mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y;
    };

    // transitions
    int hoveredTransition = -1;
    for (size_t i = 0; i < m().transitions.size(); ++i) {
        const AnimatorTransition& t = m().transitions[i];
        ImVec2 a = centerOf(t.from), b = centerOf(t.to);
        // two arrows between the same states: side by side
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::max(std::sqrt(dx * dx + dy * dy), 1.0f);
        const ImVec2 n(-dy / len * 6.0f, dx / len * 6.0f);
        a = ImVec2(a.x + n.x, a.y + n.y);
        b = ImVec2(b.x + n.x, b.y + n.y);
        const bool selected = selectedTransition_ == static_cast<int>(i);
        if (canvasHovered && distanceToSegment(mouse, a, b) < 5.0f) hoveredTransition = static_cast<int>(i);
        const ImU32 col = selected ? ui::color(ui::Role::Highlight) : hoveredTransition == static_cast<int>(i) ? ui::color(ui::Role::Text) : ui::color(ui::Role::TextDim);
        dl->AddLine(a, b, col, selected ? 2.5f : 1.5f);
        const ImVec2 m((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), d(dx / len, dy / len);
        dl->AddTriangleFilled(ImVec2(m.x + d.x * 8, m.y + d.y * 8), ImVec2(m.x - d.x * 4 + d.y * 6, m.y - d.y * 4 - d.x * 6),
                              ImVec2(m.x - d.x * 4 - d.y * 6, m.y - d.y * 4 + d.x * 6), col);
    }
    if (linkingFrom_ >= -1) dl->AddLine(centerOf(linkingFrom_), mouse, ui::color(ui::Role::Highlight), 2.0f);

    // states (+ "Any State")
    int hoveredState = -2;
    for (int s = -1; s < static_cast<int>(m().states.size()); ++s) {
        auto [a, b] = rectOf(s);
        const bool isDefault = s == m().defaultState;
        const bool selected = s >= 0 && s == selectedState_;
        const bool fadingTo = s >= 0 && s == liveNext;
        if (canvasHovered && hit(s)) hoveredState = s;
        ImU32 fill = s < 0 ? ui::hueFill(ui::Hue::Blue) : isDefault ? ui::hueFill(ui::Hue::Orange) : ui::hueFill(ui::Hue::Gray);
        if (s >= 0 && s == liveState) fill = ui::hueFill(ui::Hue::Green);
        dl->AddRectFilled(a, b, fill, ::me::editor::ui::rounding(::me::editor::ui::Shape::Node));
        dl->AddRect(a, b, selected ? ui::color(ui::Role::Highlight) : fadingTo ? ui::color(ui::Role::Good) : ui::color(ui::Role::Outline), ::me::editor::ui::rounding(::me::editor::ui::Shape::Node),
                    selected || fadingTo ? 2.5f : 1.0f);
        const char* text = s < 0 ? tr("Any State") : m().states[static_cast<size_t>(s)].name.c_str();
        const ImVec2 ts = ImGui::CalcTextSize(text);
        dl->AddText(ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f - (s >= 0 ? 6 : 0)), ui::color(ui::Role::OnFill), text);
        if (s >= 0) {
            const AnimatorStateDef& st = m().states[static_cast<size_t>(s)];
            const std::string motion = st.motion ? (st.clip.empty() ? context.assets().displayName(st.motion) : st.clip) : std::string("-");
            const ImVec2 ms = ImGui::CalcTextSize(motion.c_str());
            dl->AddText(ImVec2((a.x + b.x - ms.x) * 0.5f, (a.y + b.y) * 0.5f + 3), ui::color(ui::Role::OnFill, 0.8f), motion.c_str());
            if (s == liveState) {  // progress through the cycle
                const float f = st.loop ? liveTime - std::floor(liveTime) : std::min(liveTime, 1.0f);
                dl->AddRectFilled(ImVec2(a.x + 4, b.y - 5), ImVec2(a.x + 4 + (kStateW - 8) * f, b.y - 2), ui::color(ui::Role::OnFill));
            }
        }
    }

    // interaction
    bool changed = false;
    if (canvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (linkingFrom_ >= -1) {
            if (hoveredState >= 0 && hoveredState != linkingFrom_) {
                AnimatorTransition t;
                t.from = linkingFrom_;
                t.to = hoveredState;
                t.exitTime = linkingFrom_ >= 0 ? 1.0f : -1.0f;
                m().transitions.push_back(t);
                selectedTransition_ = static_cast<int>(m().transitions.size()) - 1;
                selectedState_ = -1;
                changed = true;
            }
            linkingFrom_ = -2;
        } else if (hoveredState >= -1) {
            dragging_ = hoveredState;
            selectedState_ = hoveredState >= 0 ? hoveredState : -1;
            selectedTransition_ = -1;
        } else if (hoveredTransition >= 0) {
            selectedTransition_ = hoveredTransition;
            selectedState_ = -1;
        } else {
            selectedState_ = selectedTransition_ = -1;
        }
    }
    if (dragging_ >= -1 && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        if (dragging_ < 0) anyX_ += d.x, anyY_ += d.y;
        else m().states[static_cast<size_t>(dragging_)].x += d.x, m().states[static_cast<size_t>(dragging_)].y += d.y;
    }
    if (dragging_ >= -1 && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (dragging_ >= 0) changed = true;  // moved: keep the layout
        dragging_ = -2;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) linkingFrom_ = -2;
    static int menuState = -2;
    static ImVec2 menuAt;
    if (canvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        menuState = hoveredState;
        menuAt = ImVec2(mouse.x - center.x, mouse.y - center.y);
        if (hoveredTransition >= 0 && hoveredState < -1) {
            selectedTransition_ = hoveredTransition;
            selectedState_ = -1;
        }
        ImGui::OpenPopup("##graphmenu");
    }
    if (ImGui::BeginPopup("##graphmenu")) {
        if (menuState >= -1) {
            if (ImGui::MenuItem(tr("Make transition"))) linkingFrom_ = menuState;
            if (menuState >= 0) {
                if (ImGui::MenuItem(tr("Set as default state"))) m().defaultState = menuState, changed = true;
                if (ImGui::MenuItem(tr("Delete state"))) removeState(menuState), changed = true;
            }
        } else {
            if (ImGui::MenuItem(tr("Create state"))) {
                selectedState_ = addState("New State", menuAt.x, menuAt.y);
                selectedTransition_ = -1;
                changed = true;
            }
        }
        ImGui::EndPopup();
    }
    if (selectedState_ >= 0 && ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete)) removeState(selectedState_), changed = true;
    dl->PopClipRect();
    if (changed) doc_.changed();
}

}  // namespace me::editor
