// Window > General > Input Actions: the project's input actions (ProjectSettings/Input.json),
// edited graphically. C# evaluates them every frame (managed/Engine.Managed/Input) and systems
// read them: Input.Action("Jump").Triggered, Input.Action("Move").Vector.
//
//   { "stickDeadzone": 0.15, "pressPoint": 0.5,
//     "maps": [ { "name": "Player", "actions": [
//         { "name": "Move", "type": "vector2", "bindings": [
//             { "composite": "2DVector", "parts": { "up": "Keyboard/W", "down": "Keyboard/S", "left": "Keyboard/A", "right": "Keyboard/D" } },
//             { "path": "Gamepad/LeftStick" } ] },
//         { "name": "Jump", "type": "button", "interaction": "press", "bindings": [ { "path": "Keyboard/Space" } ] } ] } ] }
//   an action may have "network": true (sent to the server in the input stream with exact times)
//
// Changes are saved when an edit is finished and reach running play mode at once.
#include <algorithm>
#include <cctype>
#include <cstring>

#include <imgui.h>

#include "EditorApp.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/InputControls.h"
#include "me/editor/Widgets.h"

namespace me::editor {

using nlohmann::json;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

json& arrayAt(json& object, const char* key) {
    if (!object.is_object()) object = json::object();
    json& a = object[key];
    if (!a.is_array()) a = json::array();
    return a;
}

std::string text(const json& j, const char* key, const char* fallback = "") {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
}

float number(const json& j, const char* key, float fallback) {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<float>() : fallback;
}

bool inputString(const char* label, json& object, const char* key) {
    char buf[128] = {};
    std::strncpy(buf, text(object, key).c_str(), sizeof(buf) - 1);
    if (!ImGui::InputText(label, buf, sizeof(buf))) return false;
    object[key] = std::string(buf);
    return true;
}

// A name not used by another entry of the list.
std::string uniqueName(const json& list, const std::string& base) {
    for (int i = 0;; ++i) {
        std::string name = i == 0 ? base : base + " " + std::to_string(i + 1);
        bool used = false;
        for (const json& e : list) used = used || text(e, "name") == name;
        if (!used) return name;
    }
}

// Device names for the control list (translated).
const char* deviceLabel(InputDevice device) {
    static const char* names[] = {TR_NOOP("Keyboard"), TR_NOOP("Mouse"), TR_NOOP("Gamepad"), TR_NOOP("Touch")};
    return tr(names[static_cast<int>(device)]);
}

const char* displayName(const std::string& path) {
    if (path.empty()) return "<none>";
    const InputControlInfo* c = findInputControl(path);
    return c ? c->displayName : path.c_str();
}

// Parts of the composites, in the order they are shown.
const std::vector<const char*>& compositeParts(const std::string& composite) {
    static const std::vector<const char*> vector2 = {"up", "down", "left", "right"};
    static const std::vector<const char*> axis = {"negative", "positive"};
    static const std::vector<const char*> modifier = {"modifier", "binding"};
    static const std::vector<const char*> none;
    if (composite == "2DVector") return vector2;
    if (composite == "1DAxis") return axis;
    if (composite == "Modifier") return modifier;
    return none;
}

std::string bindingLabel(const json& b) {
    const std::string composite = text(b, "composite");
    if (composite.empty()) return displayName(text(b, "path"));
    const json parts = b.is_object() && b.contains("parts") ? b["parts"] : json::object();
    auto part = [&](const char* name) { return std::string(displayName(text(parts, name))); };
    if (composite == "2DVector") return part("up") + "/" + part("down") + "/" + part("left") + "/" + part("right");
    if (composite == "1DAxis") return part("negative") + "/" + part("positive");
    if (composite == "Modifier") return part("modifier") + " + " + part("binding");
    return composite;
}

// Which controls fit: the action's type, or a composite part (buttons and axes).
bool controlFits(const InputControlInfo& c, const std::string& actionType, bool compositePart, bool modifierPart) {
    if (modifierPart) return c.kind == InputControlKind::Button;
    if (compositePart) return c.kind != InputControlKind::Vector2;
    if (actionType == "vector2") return c.kind == InputControlKind::Vector2;
    return c.kind != InputControlKind::Vector2;
}

}  // namespace

// The control of a binding (or composite part): a button that opens a list of fitting controls,
// with a search field and "Listen" (press the key / button / move the stick to pick it).
bool EditorApp::controlPicker(const char* id, json& owner, const char* key, const std::string& actionType, bool compositePart, bool modifierPart) {
    bool changed = false;
    ImGui::PushID(id);
    const std::string current = text(owner, key);
    const InputControlInfo* info = findInputControl(current);
    std::string label = info ? std::string(deviceLabel(info->device)) + " / " + info->displayName : current.empty() ? tr("<none>") : current;
    if (ui::button((label + "###pick").c_str(), ui::Icon::None, nullptr, false, -1.0f)) {
        ImGui::OpenPopup("controls");
        controlFilter_[0] = 0;
        listening_ = false;
        heardControl_.clear();
    }
    if (!current.empty() && !info) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Unknown control: it reads as zero."));
    ImGui::SetNextWindowSize(ImVec2(340, 420), ImGuiCond_Appearing);
    if (ImGui::BeginPopup("controls")) {
        // Listen: the next control pressed in the editor (SDL events, see onSdlEvent)
        const bool wasListening = listening_;
        if (wasListening) ImGui::PushStyleColor(ImGuiCol_Button, ui::color(ui::Role::Bad, 0.6f));
        if (ui::button(listening_ ? tr("Listening... press a key or button") : tr("Listen"), ui::Icon::None, nullptr, false, -1.0f)) {
            listening_ = !listening_;
            heardControl_.clear();
        }
        if (wasListening) ImGui::PopStyleColor();
        if (listening_ && !heardControl_.empty()) {
            const InputControlInfo* heard = findInputControl(heardControl_);
            if (heard && controlFits(*heard, actionType, compositePart, modifierPart)) {
                owner[key] = heardControl_;
                changed = true;
                listening_ = false;
                ImGui::CloseCurrentPopup();
            }
            heardControl_.clear();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##filter", tr("search"), controlFilter_, sizeof(controlFilter_));
        const std::string filter = lower(controlFilter_);
        if (ImGui::BeginChild("list", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
            for (InputDevice device : {InputDevice::Keyboard, InputDevice::Mouse, InputDevice::Gamepad, InputDevice::Touch}) {
                const bool searching = !filter.empty();
                if (searching) ImGui::SetNextItemOpen(true);
                if (!ImGui::TreeNodeEx(inputDeviceName(device), searching ? ImGuiTreeNodeFlags_DefaultOpen : 0, "%s", deviceLabel(device))) continue;
                for (const InputControlInfo& c : inputControls()) {
                    if (c.device != device || !controlFits(c, actionType, compositePart, modifierPart)) continue;
                    if (searching && lower(c.path).find(filter) == std::string::npos && lower(c.displayName).find(filter) == std::string::npos) continue;
                    if (ImGui::Selectable(c.displayName, current == c.path)) {
                        owner[key] = c.path;
                        changed = true;
                        listening_ = false;
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.path);
                }
                ImGui::TreePop();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    } else if (listening_ && !ImGui::IsPopupOpen("controls")) {
        listening_ = false;
    }
    ImGui::PopID();
    return changed;
}

void EditorApp::drawInputActionsWindow() {
    ImGui::SetNextWindowSize(ImVec2(980, 560), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Input Actions", "InputActions").c_str(), &windowOpen("InputActions"))) {
        ImGui::End();
        return;
    }
    undoService().bind(*settingsUndo_);  // ProjectSettings/Input.json
    json& section = project_.settings.sections["Input"];
    if (!section.is_object()) section = json::object();
    json& maps = arrayAt(section, "maps");
    bool changed = false;

    // --- toolbar: what this is + the global settings
    ImGui::TextWrapped("%s", tr("Actions are what the player does (Jump, Move, Look); bindings are the keys, buttons and sticks that do it. Client systems read them: Input.Action(\"Jump\").Triggered, Input.Action(\"Move\").Vector."));
    float deadzone = number(section, "stickDeadzone", 0.15f);
    ImGui::SetNextItemWidth(160);
    if (ui::sliderFloat(tr("Stick dead zone"), &deadzone, 0.0f, 0.5f, "%.2f", 0.0f, 0.9f, 0.01f)) {
        section["stickDeadzone"] = deadzone;
        changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Stick movement smaller than this is ignored (worn sticks drift); the rest is rescaled to 0..1."));
    ImGui::SameLine(0, 24);
    float pressPoint = number(section, "pressPoint", 0.5f);
    ImGui::SetNextItemWidth(160);
    if (ui::sliderFloat(tr("Press point"), &pressPoint, 0.05f, 1.0f, "%.2f", 0.01f, 1.0f, 0.01f)) {
        section["pressPoint"] = pressPoint;
        changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How far a trigger or stick must go before a button action counts as pressed."));
    ImGui::Separator();

    if (inputMap_ >= static_cast<int>(maps.size())) inputMap_ = static_cast<int>(maps.size()) - 1;
    const float columnHeight = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();

    // --- column 1: action maps
    ImGui::BeginChild("maps", ImVec2(190, columnHeight), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("%s", tr("Action Maps"));
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 14);
    if (ui::smallButton("+##map")) {
        maps.push_back({{"name", uniqueName(maps, "New Map")}, {"actions", json::array()}});
        inputMap_ = static_cast<int>(maps.size()) - 1;
        inputAction_ = inputBinding_ = -1;
        changed = true;
    }
    int deleteMap = -1;
    for (int i = 0; i < static_cast<int>(maps.size()); ++i) {
        ImGui::PushID(i);
        if (ImGui::Selectable(text(maps[i], "name", "?").c_str(), i == inputMap_)) {
            inputMap_ = i;
            inputAction_ = inputBinding_ = -1;
        }
        if (ImGui::BeginPopupContextItem("map")) {
            ImGui::SetNextItemWidth(160);
            changed |= inputString(tr("Name"), maps[i], "name");
            if (ImGui::MenuItem(tr("Duplicate"))) {
                json copy = maps[i];
                copy["name"] = uniqueName(maps, text(maps[i], "name"));
                maps.insert(maps.begin() + i + 1, copy);
                changed = true;
            }
            if (ImGui::MenuItem(tr("Delete"))) deleteMap = i;
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (maps.empty()) ImGui::TextDisabled("%s", tr("No maps yet: + adds one."));
    ImGui::EndChild();
    if (deleteMap >= 0) {
        maps.erase(maps.begin() + deleteMap);
        inputMap_ = std::min(inputMap_, static_cast<int>(maps.size()) - 1);
        inputAction_ = inputBinding_ = -1;
        changed = true;
    }

    // --- column 2: the map's actions with their bindings
    ImGui::SameLine();
    ImGui::BeginChild("actions", ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, columnHeight), ImGuiChildFlags_Borders);
    json* actionsPtr = inputMap_ >= 0 ? &arrayAt(maps[inputMap_], "actions") : nullptr;
    ImGui::TextDisabled("%s", tr("Actions"));
    if (actionsPtr) {
        json& actions = *actionsPtr;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 14);
        if (ui::smallButton("+##action")) {
            actions.push_back({{"name", uniqueName(actions, "New Action")}, {"type", "button"}, {"bindings", json::array({{{"path", ""}}})}});
            inputAction_ = static_cast<int>(actions.size()) - 1;
            inputBinding_ = -1;
            changed = true;
        }
        int deleteAction = -1;
        for (int a = 0; a < static_cast<int>(actions.size()); ++a) {
            json& action = actions[a];
            ImGui::PushID(a);
            const std::string type = text(action, "type", "button");
            const bool selectedAction = a == inputAction_ && inputBinding_ < 0;
            const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                                             (selectedAction ? ImGuiTreeNodeFlags_Selected : 0);
            const bool open = ImGui::TreeNodeEx("action", flags, "%s", text(action, "name", "?").c_str());
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                inputAction_ = a;
                inputBinding_ = -1;
            }
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 50);
            ImGui::TextDisabled("%s", type == "vector2" ? "Vector2" : type == "axis" ? "Axis" : "Button");
            if (ImGui::BeginPopupContextItem("actionMenu")) {
                if (ImGui::MenuItem(tr("Add binding"))) {
                    arrayAt(action, "bindings").push_back({{"path", ""}});
                    changed = true;
                }
                if (type == "vector2" && ImGui::MenuItem(tr("Add Up/Down/Left/Right composite"))) {
                    arrayAt(action, "bindings").push_back({{"composite", "2DVector"}, {"parts", {{"up", ""}, {"down", ""}, {"left", ""}, {"right", ""}}}});
                    changed = true;
                }
                if (type == "axis" && ImGui::MenuItem(tr("Add Negative/Positive composite"))) {
                    arrayAt(action, "bindings").push_back({{"composite", "1DAxis"}, {"parts", {{"negative", ""}, {"positive", ""}}}});
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Add binding with modifier"))) {
                    arrayAt(action, "bindings").push_back({{"composite", "Modifier"}, {"parts", {{"modifier", ""}, {"binding", ""}}}});
                    changed = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem(tr("Duplicate"))) {
                    json copy = action;
                    copy["name"] = uniqueName(actions, text(action, "name"));
                    actions.insert(actions.begin() + a + 1, copy);
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Delete"))) deleteAction = a;
                ImGui::EndPopup();
            }
            if (open) {
                json& bindings = arrayAt(action, "bindings");
                int deleteBinding = -1;
                for (int b = 0; b < static_cast<int>(bindings.size()); ++b) {
                    ImGui::PushID(b);
                    const bool selected = a == inputAction_ && b == inputBinding_;
                    ImGui::Indent(8);
                    if (ImGui::Selectable(bindingLabel(bindings[b]).c_str(), selected)) {
                        inputAction_ = a;
                        inputBinding_ = b;
                    }
                    ImGui::Unindent(8);
                    if (ImGui::BeginPopupContextItem("bindingMenu")) {
                        if (ImGui::MenuItem(tr("Delete"))) deleteBinding = b;
                        ImGui::EndPopup();
                    }
                    ImGui::PopID();
                }
                if (deleteBinding >= 0) {
                    bindings.erase(bindings.begin() + deleteBinding);
                    if (inputAction_ == a) inputBinding_ = -1;
                    changed = true;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (actions.empty()) ImGui::TextDisabled("%s", tr("No actions yet: + adds one."));
        else ui::hint(tr("Right-click an action to add bindings and composites."));
        if (deleteAction >= 0) {
            actions.erase(actions.begin() + deleteAction);
            inputAction_ = inputBinding_ = -1;
            changed = true;
        }
        if (inputAction_ >= static_cast<int>(actions.size())) inputAction_ = inputBinding_ = -1;
    }
    ImGui::EndChild();

    // --- column 3: properties of the selected action or binding
    ImGui::SameLine();
    ImGui::BeginChild("properties", ImVec2(0, columnHeight), ImGuiChildFlags_Borders);
    if (actionsPtr && inputAction_ >= 0) {
        json& action = (*actionsPtr)[inputAction_];
        const std::string type = text(action, "type", "button");
        ImGui::PushItemWidth(-140);
        if (inputBinding_ < 0) {
            ImGui::TextDisabled("%s", tr("Action"));
            changed |= inputString(tr("Name"), action, "name");
            static const char* types[] = {"button", "axis", "vector2"};
            static const char* typeNames[] = {TR_NOOP("Button"), TR_NOOP("Axis (one number)"), TR_NOOP("Vector2 (two numbers)")};
            const char* typeLabels[] = {tr(typeNames[0]), tr(typeNames[1]), tr(typeNames[2])};
            int t = type == "vector2" ? 2 : type == "axis" ? 1 : 0;
            if (ImGui::Combo(tr("Type"), &t, typeLabels, 3)) {
                action["type"] = types[t];
                changed = true;
            }
            if (t == 0) {
                static const char* interactions[] = {"press", "release", "hold", "tap", "multiTap"};
                static const char* interactionNames[] = {TR_NOOP("Press"), TR_NOOP("Release"), TR_NOOP("Hold"), TR_NOOP("Tap"),
                                                         TR_NOOP("Multi tap (double tap)")};
                const char* interactionLabels[5];
                for (int k = 0; k < 5; ++k) interactionLabels[k] = tr(interactionNames[k]);
                const std::string current = text(action, "interaction", "press");
                int i = 0;
                for (int k = 0; k < 5; ++k)
                    if (current == interactions[k]) i = k;
                if (ImGui::Combo(tr("Triggers on"), &i, interactionLabels, 5)) {
                    action["interaction"] = interactions[i];
                    changed = true;
                }
                static const char* help[] = {
                    TR_NOOP("Triggered in the frame it is pressed."),
                    TR_NOOP("Triggered in the frame it is let go."),
                    TR_NOOP("Triggered once it has been held long enough (HoldProgress shows how far)."),
                    TR_NOOP("Triggered when it is let go quickly."),
                    TR_NOOP("Triggered on the last of several quick taps."),
                };
                ImGui::TextDisabled("%s", tr(help[i]));
                auto seconds = [&](const char* label, const char* key, float fallback) {
                    float v = number(action, key, fallback);
                    if (ui::dragFloat(label, &v, 0.01f, 0.0f, 10.0f, "%.2f s")) {
                        action[key] = v;
                        changed = true;
                    }
                };
                if (i == 2) seconds(tr("Hold time"), "holdTime", 0.4f);
                if (i == 3 || i == 4) seconds(tr("Max tap time"), "tapTime", 0.2f);
                if (i == 4) {
                    seconds(tr("Max pause between taps"), "tapGap", 0.3f);
                    int count = static_cast<int>(number(action, "tapCount", 2));
                    if (ImGui::SliderInt(tr("Taps"), &count, 2, 5)) {
                        action["tapCount"] = count;
                        changed = true;
                    }
                }
            } else {
                ImGui::TextDisabled("%s", t == 2 ? tr("Read Input.Action(...).Vector (X right, Y up). Several bindings: the strongest wins.")
                                                 : tr("Read Input.Action(...).Value. Several bindings: the strongest wins."));
            }
            bool network = action.contains("network") && action["network"].is_boolean() && action["network"].get<bool>();
            if (ImGui::Checkbox(tr("Network (input stream)"), &network)) {
                if (network) action["network"] = true;
                else action.erase("network");
                changed = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s", tr("Every press, release and change of value goes to the server with its exact time, repeated against "
                                           "loss (C# Inputs on the server: ThisTick, Range, Watermark). For fast interactions: blocks, dodges, "
                                           "attacks judged as the player saw them."));
            ImGui::Spacing();
            ImGui::TextDisabled("%s", trf("C#: Input.Action(\"{}\")", text(action, "name")).c_str());
        } else {
            json& bindings = arrayAt(action, "bindings");
            if (inputBinding_ >= static_cast<int>(bindings.size())) inputBinding_ = -1;
            if (inputBinding_ >= 0) {
                json& b = bindings[inputBinding_];
                const std::string composite = text(b, "composite");
                if (composite.empty()) {
                    ImGui::TextDisabled("%s", tr("Binding"));
                    ImGui::TextUnformatted(tr("Control"));
                    changed |= controlPicker("path", b, "path", type, false, false);
                } else {
                    ImGui::TextDisabled("%s", composite == "2DVector" ? tr("Up/Down/Left/Right composite (2D vector)")
                                              : composite == "1DAxis" ? tr("Negative/Positive composite (1D axis)")
                                                                      : tr("Binding with a modifier (counts only while the modifier is held)"));
                    json& parts = b["parts"];
                    if (!parts.is_object()) parts = json::object();
                    for (const char* part : compositeParts(composite)) {
                        ImGui::TextUnformatted(part);
                        changed |= controlPicker(part, parts, part, type, composite != "Modifier" || std::strcmp(part, "binding") != 0,
                                                 composite == "Modifier" && std::strcmp(part, "modifier") == 0);
                    }
                }
                if (type != "button") {
                    ImGui::Spacing();
                    float scale[2] = {number(b, "scaleX", 1.0f), number(b, "scaleY", 1.0f)};
                    const bool two = type == "vector2";
                    if (two ? ImGui::DragFloat2(tr("Scale"), scale, 0.01f, -100.0f, 100.0f, "%.3f")
                            : ui::dragFloat(tr("Scale"), &scale[0], 0.01f, -100.0f, 100.0f, "%.3f")) {
                        b["scaleX"] = scale[0];
                        if (two) b["scaleY"] = scale[1];
                        changed = true;
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", tr("Multiplies the value; negative inverts it (e.g. Y -1 for an inverted look). Mouse movement is in pixels per frame: a small scale (0.05) makes it comparable to a stick."));
                }
                ImGui::Spacing();
                if (ui::button(tr("Delete binding"))) {
                    bindings.erase(bindings.begin() + inputBinding_);
                    inputBinding_ = -1;
                    changed = true;
                }
            }
        }
        ImGui::PopItemWidth();
    } else {
        ImGui::TextDisabled("%s", tr("Select an action or a binding."));
    }
    ImGui::EndChild();

    ImGui::TextDisabled("%s", trf("Saved in {}", "ProjectSettings/Input.json").c_str());
    if (play_.running()) {
        ImGui::SameLine();
        ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("Changes apply to the running game at once."));
    }

    if (changed) {
        project_.settings.section("Input");  // marks it changed
        inputSettingsDirty_ = true;
    }
    if (inputSettingsDirty_ && !ImGui::IsAnyItemActive()) {
        inputSettingsDirty_ = false;
        saveProjectSettings();
    }
    ImGui::End();
}

}  // namespace me::editor
