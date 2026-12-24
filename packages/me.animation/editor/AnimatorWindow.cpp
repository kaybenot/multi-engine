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
// A state's position is its center; on the canvas it is a node of at least this size around it.
constexpr float kStateW = 150.0f, kStateH = 48.0f;
constexpr CanvasNodeId kAnyState = 0x7fffffffu;  // the "Any State" node (states are index + 1)
constexpr const char* kClipboardTag = "me.animator.states:";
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
}  // namespace

AnimatorWindow::AnimatorWindow() {
    doc_.bind({
        .snapshot = [this] { return c_.toJson(); },
        .restore = [this](const nlohmann::json& j) {
            AnimatorController::fromJson(j, c_);
            layer_ = std::min(layer_, static_cast<int>(c_.layers.size()));
            layerForced_ = true;
            clearSelection();
        },
        .save = [this](std::string* error) { return writeAnimatorController(path_, c_, error); },
    });
    doc_.recoverable("Animator", [this] { return loaded_ ? path_ : std::filesystem::path(); });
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
    layerForced_ = true;
    views_.clear();
    clearSelection();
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
}

void AnimatorWindow::clearSelection() {
    canvas_.selection().clear();
    canvas_.edgeSelection().clear();
    canvas_.cancelEdge();
}

void AnimatorWindow::selectLayer(int layer) {
    layer_ = layer;
    clearSelection();
}

int AnimatorWindow::selectedState() const {
    if (canvas_.selection().size() != 1 || !canvas_.edgeSelection().empty()) return -1;
    const CanvasNodeId id = *canvas_.selection().begin();
    return id != kAnyState && id >= 1 && id <= m().states.size() ? static_cast<int>(id) - 1 : -1;
}

int AnimatorWindow::selectedTransition() const {
    if (canvas_.edgeSelection().size() != 1 || !canvas_.selection().empty()) return -1;
    const uint32_t key = *canvas_.edgeSelection().begin();
    return key < m().transitions.size() ? static_cast<int>(key) : -1;
}

AnimatorWindow::LayerView& AnimatorWindow::layerView() {
    auto [it, inserted] = views_.try_emplace(layer_);
    if (inserted) {  // "Any State" above the states (left); the view is framed on them after the first draw
        float minX = 0, minY = 0;
        for (size_t i = 0; i < m().states.size(); ++i) {
            minX = i ? std::min(minX, m().states[i].x) : m().states[i].x;
            minY = i ? std::min(minY, m().states[i].y) : m().states[i].y;
        }
        it->second.anyX = minX;
        it->second.anyY = minY - 110.0f;
    }
    return it->second;
}

void AnimatorWindow::draw(EditorContext& context) {
    if (path_.empty()) {
        ::me::editor::ui::emptyState(tr("No animator open"), tr("Double-click an .animator file in the Project window, or create one: Assets > Create > Animation > Animator Controller."), ::me::editor::ui::Icon::Animation);
        return;
    }
    if (!loaded_) {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
        return;
    }
    ImGui::TextUnformatted(pathToUtf8(path_.filename()).c_str());
    ImGui::SameLine();
    ::me::editor::ui::hint(tr("(right-click the graph: new state; drag from a state's dot to another state: transition; right-click a state: more)"));
    drawLayerTabs();
    const float side = 300.0f;
    ImGui::BeginChild("##left", ImVec2(side, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    drawParameters();
    if (layer_ > 0) drawLayerSettings();
    ImGui::Spacing();
    drawSelection(context);
    ImGui::EndChild();
    ImGui::SameLine(0, 2);
    drawGraph(context);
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
            if (!layerForced_ && layer_ != l) selectLayer(l);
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
        selectLayer(c_.layerCount() - 1);
        layerForced_ = true;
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
        views_.erase(layer_);  // the layers after it move down: their views are found again
        for (int l = layer_ + 1; l <= static_cast<int>(c_.layers.size()) + 1; ++l) views_.erase(l);
        selectLayer(std::min(layer_, static_cast<int>(c_.layers.size())));
        layerForced_ = true;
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
            if (info->type == AssetType::Model || (info->type == AssetType::Animation && (info->path.extension() == ".blendtree" || info->path.extension() == ".clip")))
                list.push_back(info);
        std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
        if (ImGui::Selectable(tr("(none: bind pose)"), !s.motion)) s.motion = {}, s.clip.clear(), changed = true;
        for (const AssetInfo* info : list) {
            if (info->type == AssetType::Model) {
                auto set = AnimationAssets::instance().clips(info->id, true);
                if (!set || set->clips.empty()) continue;
                for (const AnimationClip& clip : set->clips) {
                    const std::string row = info->relative + "  :  " + clip.name;
                    if (ImGui::Selectable(row.c_str(), s.motion == info->id && s.clip == clip.name)) s.motion = info->id, s.clip = clip.name, changed = true;
                }
            } else if (const std::string row = info->path.extension() == ".clip" ? info->relative : info->relative + "  [" + tr("blend tree") + "]";
                       ImGui::Selectable(row.c_str(), s.motion == info->id)) {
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
    const int selectedState = this->selectedState(), selectedTransition = this->selectedTransition();
    if (selectedState >= 0) {
        AnimatorStateDef& s = m().states[static_cast<size_t>(selectedState)];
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
        if (m().defaultState != selectedState && ui::button(tr("Set as default state"))) m().defaultState = selectedState, changed = true;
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
    } else if (selectedTransition >= 0) {
        AnimatorTransition& t = m().transitions[static_cast<size_t>(selectedTransition)];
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
        if (t.conditions.empty() && t.exitTime < 0.0f) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Warn));
            ImGui::TextWrapped("%s", tr("No condition and no exit time: it is never taken."));
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        if (ui::button(tr("Delete transition"))) {
            m().transitions.erase(m().transitions.begin() + selectedTransition);
            clearSelection();
            changed = true;
        }
    } else {
        ImGui::TextDisabled("%s", tr("Select a state or a transition."));
    }
    if (changed) doc_.changed();
}

void AnimatorWindow::updateLiveState(EditorContext& context) {
    // the selected entity in play mode: which state it is in (this client's machine)
    liveState_ = liveNext_ = -1;
    liveTime_ = 0.0f;
    World* world = context.viewedWorld();
    if (!world || !context.playSession()) return;
    const EntityId e = context.selectedEntity();
    const ComponentId id = world->registry().idOf(kAnimatorName);
    const auto* a = id != kInvalidComponent && e != kInvalidEntity ? static_cast<const Animator*>(world->get(id, e)) : nullptr;
    const AssetInfo* info = a ? context.assets().find(a->controller) : nullptr;
    if (!info || info->path != path_) return;
    if (const AnimationSystem* sys = AnimationSystem::forWorld(*world))
        if (const MachineState* ms = sys->machine(e, layer_)) liveState_ = ms->state, liveNext_ = ms->next, liveTime_ = ms->time;
    if (liveState_ >= 0) return;
    // e.g. the server world: its replicated state
    if (layer_ == 0) {
        liveState_ = m().findStateHash(a->state);
    } else if (const ComponentId lid = world->registry().idOf(kAnimatorLayersName); lid != kInvalidComponent) {
        if (const auto* l = static_cast<const AnimatorLayers*>(world->get(lid, e))) liveState_ = m().findStateHash(l->state(layer_));
    }
}

void AnimatorWindow::drawGraph(EditorContext& context) {
    context_ = &context;
    updateLiveState(context);
    LayerView& view = layerView();
    canvas_.draw(*this, view.view, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
    if (!view.framed) {  // the first time the layer is shown: all of it (the canvas knows the nodes' sizes now)
        canvas_.frame(view.view, false);
        view.framed = true;
    }
    if (menuRequested_) {
        ImGui::OpenPopup("##graphmenu");
        menuRequested_ = false;
    }
    if (ImGui::BeginPopup("##graphmenu")) {
        if (ImGui::MenuItem(tr("Create state"))) {
            const int s = addState("New State", menuX_, menuY_);
            canvas_.selection() = {static_cast<CanvasNodeId>(s) + 1};
            canvas_.edgeSelection().clear();
            doc_.changed();
        }
        nlohmann::json clipboard;
        if (ImGui::MenuItem(tr("Paste"), "Ctrl+V", false, readGraphClipboard(kClipboardTag, clipboard))) {
            std::set<CanvasNodeId> pasted = paste(menuX_ - kStateW * 0.5f, menuY_ - kStateH * 0.5f);
            if (!pasted.empty()) canvas_.selection() = std::move(pasted);
        }
        ImGui::EndPopup();
    }
    context_ = nullptr;
}

// ==================================================================================== canvas

void AnimatorWindow::canvasNodes(std::vector<CanvasNode>& nodes) {
    const LayerView& view = layerView();
    CanvasNode any;
    any.id = kAnyState;
    any.x = view.anyX - kStateW * 0.5f;
    any.y = view.anyY - kStateH * 0.5f;
    any.title = tr("Any State");
    any.header = ui::hueFill(ui::Hue::Blue);
    any.minWidth = kStateW;
    any.bodyHeight = kStateH - 30.0f;  // (header and padding: 30)
    any.edgeHandle = true;
    any.description = tr("Transitions from Any State can be taken in every state (a jump, a hit reaction).");
    nodes.push_back(std::move(any));
    for (size_t i = 0; i < m().states.size(); ++i) {
        const AnimatorStateDef& st = m().states[i];
        const int index = static_cast<int>(i);
        CanvasNode n;
        n.id = static_cast<CanvasNodeId>(i) + 1;
        n.x = st.x - kStateW * 0.5f;
        n.y = st.y - kStateH * 0.5f;
        n.title = st.name;
        n.header = index == liveState_ ? ui::hueFill(ui::Hue::Green) : index == m().defaultState ? ui::hueFill(ui::Hue::Orange) : ui::hueFill(ui::Hue::Gray);
        n.minWidth = kStateW;
        n.bodyHeight = kStateH - 30.0f;
        n.edgeHandle = true;
        if (index == m().defaultState) n.description = tr("The default state: the machine starts here.");
        if (index == liveState_) {  // play mode: where it is and how far through the cycle
            n.ring = ui::color(ui::Role::Good);
            n.progress = st.loop ? liveTime_ - std::floor(liveTime_) : std::min(liveTime_, 1.0f);
        } else if (index == liveNext_) {
            n.ring = ui::color(ui::Role::Good, 0.5f);
        }
        nodes.push_back(std::move(n));
    }
}

void AnimatorWindow::drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& layout, float zoom) {
    (void)zoom;
    if (node.id == kAnyState || node.id > m().states.size() || !context_) return;
    const AnimatorStateDef& st = m().states[node.id - 1];
    const std::string motion = st.motion ? (st.clip.empty() ? context_->assets().displayName(st.motion) : st.clip) : std::string("-");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 size = ImGui::CalcTextSize(motion.c_str());
    dl->PushClipRect(layout.bodyMin, layout.bodyMax, true);
    dl->AddText(ImVec2(std::max(layout.bodyMin.x, (layout.bodyMin.x + layout.bodyMax.x - size.x) * 0.5f), (layout.bodyMin.y + layout.bodyMax.y - size.y) * 0.5f),
                ui::color(ui::Role::TextDim), motion.c_str());
    dl->PopClipRect();
}

void AnimatorWindow::canvasEdges(std::vector<CanvasEdge>& edges) {
    auto name = [&](int s) { return s < 0 ? std::string(tr("Any State")) : m().states[static_cast<size_t>(s)].name; };
    for (size_t i = 0; i < m().transitions.size(); ++i) {
        const AnimatorTransition& t = m().transitions[i];
        CanvasEdge e;
        e.key = static_cast<uint32_t>(i);
        e.from = t.from < 0 ? kAnyState : static_cast<CanvasNodeId>(t.from) + 1;
        e.to = static_cast<CanvasNodeId>(t.to) + 1;
        if (t.conditions.empty() && t.exitTime < 0.0f) e.color = ui::color(ui::Role::Warn);  // never taken
        // the tooltip: what it waits for
        e.description = name(t.from) + " -> " + name(t.to);
        char value[32];
        for (const AnimatorCondition& c : t.conditions) {
            e.description += "\n" + (c.parameter.empty() ? std::string("-") : c.parameter) + " " + kOpLabels[static_cast<int>(c.op)];
            if (c.op <= ConditionOp::NotEqual) std::snprintf(value, sizeof(value), " %.2f", c.value), e.description += value;
        }
        if (t.exitTime >= 0.0f) std::snprintf(value, sizeof(value), ": %.2f", t.exitTime), e.description += "\n" + std::string(tr("Exit time")) + value;
        edges.push_back(std::move(e));
    }
}

void AnimatorWindow::moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) {
    bool moved = false;
    for (CanvasNodeId id : nodes) {
        if (id == kAnyState) {  // (not saved)
            layerView().anyX += dx;
            layerView().anyY += dy;
        } else if (id >= 1 && id <= m().states.size()) {
            m().states[id - 1].x += dx;
            m().states[id - 1].y += dy;
            moved = true;
        }
    }
    if (moved) doc_.changed();  // one step for the whole drag (it ends when the mouse is released)
}

bool AnimatorWindow::connectNodes(CanvasNodeId from, CanvasNodeId to) {
    if (to == kAnyState || to < 1 || to > m().states.size() || from == to) return false;  // (nothing goes into Any State)
    if (from != kAnyState && (from < 1 || from > m().states.size())) return false;
    AnimatorTransition t;
    t.from = from == kAnyState ? -1 : static_cast<int>(from) - 1;
    t.to = static_cast<int>(to) - 1;
    t.exitTime = t.from >= 0 ? 1.0f : -1.0f;  // from a state: at the end of it, until conditions are added
    m().transitions.push_back(t);
    canvas_.selection().clear();
    canvas_.edgeSelection() = {static_cast<uint32_t>(m().transitions.size() - 1)};
    doc_.changed();
    return true;
}

void AnimatorWindow::deleteEdges(const std::set<uint32_t>& edges) {
    bool removed = false;
    for (auto it = edges.rbegin(); it != edges.rend(); ++it)  // from the last: the indices before it stay
        if (*it < m().transitions.size()) m().transitions.erase(m().transitions.begin() + *it), removed = true;
    canvas_.edgeSelection().clear();
    if (removed) doc_.changed();
}

void AnimatorWindow::disconnectNodes(const std::set<CanvasNodeId>& nodes) {
    auto touches = [&](int state) { return nodes.count(state < 0 ? kAnyState : static_cast<CanvasNodeId>(state) + 1) > 0; };
    const size_t before = m().transitions.size();
    std::erase_if(m().transitions, [&](const AnimatorTransition& t) { return touches(t.from) || touches(t.to); });
    canvas_.edgeSelection().clear();
    if (m().transitions.size() != before) doc_.changed();
}

void AnimatorWindow::deleteNodes(const std::set<CanvasNodeId>& nodes) {
    const std::set<CanvasNodeId> remove = nodes;  // (often the canvas's selection, cleared below)
    bool removed = false;
    for (auto it = remove.rbegin(); it != remove.rend(); ++it)  // from the last: the indices before it stay (Any State stays)
        if (*it != kAnyState && *it >= 1 && *it <= m().states.size()) removeState(static_cast<int>(*it) - 1), removed = true;
    if (!removed) return;
    clearSelection();  // the states after them were renumbered
    doc_.changed();
}

void AnimatorWindow::copyNodes(const std::set<CanvasNodeId>& nodes) {
    // the states and the transitions between them, as a small controller
    AnimatorController copy;
    std::map<int, int> index;  // state -> its index in the copy
    for (CanvasNodeId id : nodes)
        if (id != kAnyState && id >= 1 && id <= m().states.size()) {
            index[static_cast<int>(id) - 1] = static_cast<int>(copy.states.size());
            copy.states.push_back(m().states[id - 1]);
        }
    if (copy.states.empty()) return;
    for (const AnimatorTransition& t : m().transitions)
        if (index.count(t.from) && index.count(t.to)) {
            AnimatorTransition c = t;
            c.from = index[t.from];
            c.to = index[t.to];
            copy.transitions.push_back(std::move(c));
        }
    copyGraphClipboard(kClipboardTag, copy.toJson());
}

std::set<CanvasNodeId> AnimatorWindow::paste(float x, float y) {
    nlohmann::json j;
    AnimatorController copy;
    if (!readGraphClipboard(kClipboardTag, j) || !AnimatorController::fromJson(j, copy) || copy.states.empty()) return {};
    // the copied states' top-left corner goes to (x, y); names that are taken get a number
    float minX = 1e9f, minY = 1e9f;
    for (const AnimatorStateDef& s : copy.states) minX = std::min(minX, s.x), minY = std::min(minY, s.y);
    const float dx = x + kStateW * 0.5f - minX, dy = y + kStateH * 0.5f - minY;
    std::vector<int> index;
    std::set<CanvasNodeId> pasted;
    for (const AnimatorStateDef& s : copy.states) {
        const int at = addState(s.name, s.x + dx, s.y + dy);
        AnimatorStateDef& n = m().states[static_cast<size_t>(at)];
        n.motion = s.motion;
        n.clip = s.clip;
        n.speed = s.speed;
        n.loop = s.loop;
        n.events = s.events;
        index.push_back(at);
        pasted.insert(static_cast<CanvasNodeId>(at) + 1);
    }
    for (AnimatorTransition t : copy.transitions) {
        if (t.from < 0) continue;
        t.from = index[static_cast<size_t>(t.from)];
        t.to = index[static_cast<size_t>(t.to)];
        m().transitions.push_back(std::move(t));
    }
    canvas_.edgeSelection().clear();
    doc_.changed();
    return pasted;
}

void AnimatorWindow::openSearch(float x, float y, CanvasPin pin) {
    (void)pin;
    menuRequested_ = true;  // opened after the canvas is drawn (the popup belongs to the window, not to the canvas)
    menuX_ = x;
    menuY_ = y;
}

void AnimatorWindow::nodeMenu(const std::set<CanvasNodeId>& selection) {
    if (selection.size() != 1) return;
    const CanvasNodeId id = *selection.begin();
    if (ImGui::MenuItem(tr("Make transition"))) canvas_.beginEdge(id);
    if (id != kAnyState && id >= 1 && id <= m().states.size() && static_cast<int>(id) - 1 != m().defaultState &&
        ImGui::MenuItem(tr("Set as default state"))) {
        m().defaultState = static_cast<int>(id) - 1;
        doc_.changed();
    }
}

}  // namespace me::editor
