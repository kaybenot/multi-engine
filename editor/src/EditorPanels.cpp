// Hierarchy, Inspector, Play settings, Network and Console panels.
#include <algorithm>
#include <unordered_map>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <regex>

#include "ComponentTree.h"
#include "EditorApp.h"
#include "EditorHelpers.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Widgets.h"
#include "LogBuffer.h"
#include "me/editor/Platform.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetworkSettings.h"
#include "me/physics/PhysicsComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr float kRadToDeg = 57.2957795f;

std::string_view shortName(std::string_view full) {
    size_t dot = full.rfind('.');
    return dot == std::string_view::npos ? full : full.substr(dot + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

ImVec4 syncColor(SyncMode mode) {
    switch (mode) {
        case SyncMode::Unreliable: return {0.35f, 0.8f, 0.95f, 1.0f};
        case SyncMode::Reliable: return {0.45f, 0.9f, 0.45f, 1.0f};
        case SyncMode::OwnerOnly: return {0.95f, 0.8f, 0.3f, 1.0f};
        default: return {0.55f, 0.55f, 0.55f, 1.0f};
    }
}

const char* syncLetter(SyncMode mode) {
    switch (mode) {
        case SyncMode::Unreliable: return "U";
        case SyncMode::Reliable: return "R";
        case SyncMode::OwnerOnly: return "O";
        default: return "S";
    }
}

const char* syncDescription(SyncMode mode) {
    switch (mode) {
        case SyncMode::Unreliable: return tr("Unreliable: sent on change over the unreliable channel, resent until acknowledged");
        case SyncMode::Reliable: return tr("Reliable: sent on change over the reliable channel");
        case SyncMode::OwnerOnly: return tr("OwnerOnly: sent only to the client that owns the entity");
        default: return tr("Server only: never sent to clients");
    }
}

ImGuiDataType intType(uint32_t size, bool isSigned) {
    switch (size) {
        case 1: return isSigned ? ImGuiDataType_S8 : ImGuiDataType_U8;
        case 2: return isSigned ? ImGuiDataType_S16 : ImGuiDataType_U16;
        case 4: return isSigned ? ImGuiDataType_S32 : ImGuiDataType_U32;
        default: return isSigned ? ImGuiDataType_S64 : ImGuiDataType_U64;
    }
}

// Display order: Name, Transform, Model, then the rest by name.
int componentRank(std::string_view name) {
    if (name == kNameName) return 0;
    if (name == kTransformName) return 1;
    if (name == kModelName) return 2;
    if (name == kServerOnlyName || name == kClientOnlyName || name == kStaticName) return 3;
    return 4;
}

std::vector<ComponentId> sortedComponents(const World& world, EntityId e) {
    std::vector<ComponentId> list;
    if (const auto* comps = world.componentsOf(e)) list.assign(comps->begin(), comps->end());
    const auto& reg = world.registry();
    std::sort(list.begin(), list.end(), [&](ComponentId a, ComponentId b) {
        const auto& na = reg.get(a).name;
        const auto& nb = reg.get(b).name;
        int ra = componentRank(na), rb = componentRank(nb);
        return ra != rb ? ra < rb : na < nb;
    });
    return list;
}

std::string entityLabel(const World& world, EntityId e) {
    ComponentId nameId = world.registry().idOf(kNameName);
    if (nameId != kInvalidComponent)
        if (const auto* n = static_cast<const Name*>(world.get(nameId, e)); n && n->text[0]) return n->text;
    // Clients never receive names (editor-only data): use the model's file name instead.
    ComponentId modelId = world.registry().idOf(kModelName);
    if (modelId != kInvalidComponent && activeAssets())
        if (const auto* m = static_cast<const Model*>(world.get(modelId, e)); m && m->mesh)
            if (const AssetInfo* info = activeAssets()->find(m->mesh)) return pathToUtf8(info->path.stem()) + " #" + std::to_string(e);
    return trf("Entity #{}", e);
}

const char* assetTypeLabel(AssetType type) {
    switch (type) {
        case AssetType::Model: return tr("Model");
        case AssetType::Texture: return tr("Texture");
        case AssetType::Scene: return tr("Scene");
        case AssetType::Prefab: return tr("Prefab");
        case AssetType::Script: return tr("Script");
        case AssetType::Audio: return tr("Audio");
        case AssetType::Text: return tr("Text");
        case AssetType::ShaderGraph: return tr("Shader Graph");
        case AssetType::Material: return tr("Material");
        case AssetType::Animation: return tr("Animation");
        case AssetType::AudioEvent: return tr("Audio Event");
        case AssetType::UiDocument: return tr("UI Document");
        case AssetType::UiStyleSheet: return tr("UI Style Sheet");
        case AssetType::Font: return tr("Font");
        case AssetType::VolumeProfile: return tr("Volume Profile");
        case AssetType::VisualEffect: return tr("Visual Effect");
        case AssetType::Terrain: return tr("Terrain");
        case AssetType::TerrainMaterial: return tr("Terrain Material");
        case AssetType::Map: return tr("Map");
        case AssetType::Foliage: return tr("Foliage");
        case AssetType::Action: return tr("Action");
        case AssetType::Folder: return tr("Folder");
        default: return tr("File");
    }
}

}  // namespace

// shared with the other panels (EditorHelpers.h)
std::string_view componentShortName(std::string_view full) { return shortName(full); }
std::string toLowerCase(std::string s) { return lower(std::move(s)); }
std::vector<ComponentId> sortedEntityComponents(const World& world, EntityId e) { return sortedComponents(world, e); }
std::string entityDisplayName(const World& world, EntityId e) { return entityLabel(world, e); }
const char* assetTypeName(AssetType type) { return assetTypeLabel(type); }

bool staticCandidate(const World& world, EntityId e) {
    const ComponentRegistry& reg = world.registry();
    auto has = [&](const char* name) {
        const ComponentId id = reg.idOf(name);
        return id != kInvalidComponent && world.has(id, e);
    };
    if (reg.idOf(kStaticName) == kInvalidComponent || reg.idOf(kTransformName) == kInvalidComponent) return false;
    if (has(kStaticName) || has(kServerOnlyName) || has(kClientOnlyName) || !has(kTransformName)) return false;
    if (!has(kModelName) && !has(kColliderName) && !has("MultiEngine.Terrain")) return false;  // nothing to see or collide with
    const auto* comps = world.componentsOf(e);
    if (!comps) return false;
    for (ComponentId c : *comps) {
        const ComponentDesc& desc = reg.get(c);
        if (desc.name.rfind("MultiEngine.", 0) != 0) return false;  // the game's data: game code works with it
        if (desc.name == kCharacterControllerName || desc.name == kCameraName) return false;
        // something that changes all the time (animation, ...): the Transform alone is fine, it never moves
        if (desc.unreliableMask != 0 && desc.name != kTransformName) return false;
    }
    if (const auto* rb = static_cast<const RigidBody*>(reg.idOf(kRigidBodyName) != kInvalidComponent ? world.get(reg.idOf(kRigidBodyName), e) : nullptr))
        if (rb->motion != static_cast<uint32_t>(BodyMotion::Static)) return false;  // it moves
    return true;
}

// ============================================================================ play settings

// The simulated network of play mode: presets and the conditions (both directions). True when they changed.
bool EditorApp::drawNetConditions(const char* id, NetConditions& c) {
    ImGui::PushID(id);
    struct Preset {
        const char* name;
        NetConditions c;
    };
    static const Preset kPresets[] = {
        {"LAN", {.latencyMs = 1, .jitterMs = 0, .lossPercent = 0}},
        {"Good (20 ms ping)", {.latencyMs = 10, .jitterMs = 3, .lossPercent = 0}},
        {"Average (80 ms ping)", {.latencyMs = 40, .jitterMs = 10, .lossPercent = 1}},
        {"Poor (150 ms ping)", {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2}},
        {"Bad (250 ms ping)", {.latencyMs = 125, .jitterMs = 40, .lossPercent = 5, .duplicatePercent = 1, .reorderPercent = 5}},
    };
    bool changed = false;
    if (ImGui::BeginCombo(tr("Preset"), tr("choose..."))) {
        for (const Preset& p : kPresets)
            if (ImGui::Selectable(tr(p.name))) {
                c = p.c;
                changed = true;
            }
        ImGui::EndCombo();
    }
    float latency = static_cast<float>(c.latencyMs), jitter = static_cast<float>(c.jitterMs), loss = static_cast<float>(c.lossPercent);
    float duplicate = static_cast<float>(c.duplicatePercent), reorder = static_cast<float>(c.reorderPercent);
    bool edited = ui::sliderFloat(tr("Latency"), &latency, 0, 500, "%.0f ms", 0, 60000, 1.0f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("One way: the ping is twice this."));
    edited |= ui::sliderFloat("Jitter", &jitter, 0, 200, "%.0f ms", 0, 10000, 1.0f);
    edited |= ui::sliderFloat(tr("Packet loss"), &loss, 0, 50, "%.1f %%", 0, 100, 0.1f);
    edited |= ui::sliderFloat(tr("Duplicates"), &duplicate, 0, 50, "%.1f %%", 0, 100, 0.1f);
    edited |= ui::sliderFloat(tr("Reordering"), &reorder, 0, 50, "%.1f %%", 0, 100, 0.1f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("Unreliable packets held back by one more latency, so later ones overtake them."));
    if (edited) {
        c = {.latencyMs = latency, .jitterMs = jitter, .lossPercent = loss, .duplicatePercent = duplicate, .reorderPercent = reorder};
        changed = true;
    }
    ImGui::PopID();
    return changed;
}


void EditorApp::drawPlaySettings() {
    if (!ImGui::Begin(windowTitle("Play settings", "PlaySettings").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bind(*playUndo_);
    const bool running = play_.running();

    // A singleplayer game: one player on a local server (an in-memory network); clients and lag are for
    // testing what the game would do online, so they sit under "Advanced".
    const bool singleplayer = project_.settings.player.gameType == GameType::Singleplayer;
    ImGui::SeparatorText(tr("Session"));
    // Server settings belong to the project (game builds use them too).
    const NetworkSettings& net = project_.settings.get<NetworkSettings>();
    if (singleplayer)
        ui::hint(trf("Singleplayer: a local server, {} Hz, view distance {:.0f} m", net.local.tickRate, net.interestRadius).c_str());
    else
        ui::hint(trf("Server: {} Hz, view distance {:.0f} m", net.tickRate, net.interestRadius).c_str());
    if (ui::smallButton(tr("Project Settings..."))) {
        settingsPage_ = singleplayer ? "Player" : "Network";
        focusWindow("ProjectSettings");
    }
    const bool advanced = !singleplayer || ImGui::CollapsingHeader(tr("Advanced: clients and simulated network"));
    if (!advanced) {
        ImGui::BeginDisabled(running);
        drawClientStartMaps();
        ImGui::EndDisabled();
    } else {
    ImGui::BeginDisabled(running);
    ui::sliderInt(tr("Clients"), &play_.settings().clientCount, 0, 16, "%d", 0, 256);
    drawClientStartMaps();
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("Simulated network (live)"));
    if (drawNetConditions("all", play_.settings().network) && play_.running()) play_.session()->setNetworkConditions(play_.settings().network);
    if (play_.running() && play_.session()->clientCount() > 0 && ImGui::TreeNode(tr("Per client"))) {
        // a client of its own network: a 1v1v1 with three different pings
        for (int i = 0; i < play_.session()->clientCount(); ++i) {
            ImGui::PushID(i);
            NetConditions own;
            bool custom = play_.session()->clientNetworkConditions(i, own);
            ClientHost& client = play_.session()->client(i);
            const std::string label = trf("Client {}", i + 1);
            if (ImGui::Checkbox(label.c_str(), &custom)) {
                if (custom) play_.session()->setClientNetworkConditions(i, play_.settings().network);
                else play_.session()->clearClientNetworkConditions(i);
            }
            if (client.clockSynced()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", trf("clock: rtt {:.0f} ms, jitter {:.1f} ms", client.clock().rttMs(), client.clock().jitterMs()).c_str());
            }
            if (custom) {
                ImGui::Indent();
                if (drawNetConditions(label.c_str(), own)) play_.session()->setClientNetworkConditions(i, own);
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    }  // advanced
    float timeScale = play_.timeScale();
    if (ui::sliderFloat(tr("Time scale"), &timeScale, 0.1f, 4.0f, "x%.3f", 0.001f, 100.0f, 0.01f)) play_.setTimeScale(timeScale);
    ImGui::Checkbox(tr("Streaming overlay (Game view)"), &streamingOverlay_);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("Open worlds: the cells loaded around the camera, their memory and loading times."));

    if (running) {
        ImGui::SeparatorText(tr("Clients"));
        if (ui::button(tr("+ add client"))) play_.session()->addClient();
        ImGui::SameLine();
        ImGui::BeginDisabled(play_.session()->clientCount() == 0);
        if (ui::button(tr("- remove last"))) {
            inputClient_ = nullptr;  // re-assigned next frame
            for (int i = 0; i < play_.session()->clientCount(); ++i) play_.session()->client(i).setInput(nullptr);
            play_.session()->removeClient(play_.session()->clientCount() - 1);
            play_.view(std::min(play_.viewed(), play_.session()->clientCount()));
        }
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("C#");
    ImGui::BeginDisabled(build_.scripts.job.running());
    if (ui::button(build_.scripts.job.running() ? tr("Building...") : tr("Build scripts (Ctrl+R)"))) startScriptBuild();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("automatically"), &settings_.autoBuildScripts)) saveSettings();
    ui::hint(running ? tr("Playing: code changes reload live, component changes apply after Stop.")
                     : tr("Changed components appear in the inspector after the build."));
    ImGui::End();
}

// ============================================================================ inspector

FieldWidget EditorApp::fieldWidget(const ComponentDesc& desc, const FieldDesc& f, const uint8_t* data) {
    // How to show a field: core components here, package components ask their package.
    const bool isTransform = desc.name == kTransformName;
    const bool isModel = desc.name == kModelName;
    const bool isLight = desc.name == kDirectionalLightName || desc.name == kAmbientLightName || desc.name == kPointLightName ||
                         desc.name == kSpotLightName || desc.name == kAreaLightName;
    const bool isCamera = desc.name == kCameraName;
    static const std::vector<const char*> kAreaShapes = {"Rectangle", "Disc"};
    static const std::vector<const char*> kProjections = {"Perspective", "Orthographic"};
    FieldWidget widget;
    if (isTransform && f.name == "rotation") widget.tooltip = "X: pitch (up / down), Y: yaw (around the vertical axis), Z: roll, in degrees.";
    else if (isModel && f.name == "tint") widget.kind = FieldWidget::Kind::Color;
    else if (isLight && f.name.find("olor") != std::string::npos) widget.kind = FieldWidget::Kind::Color;
    else if (isLight && f.name.find("Angle") != std::string::npos) widget.kind = FieldWidget::Kind::Degrees;
    else if (isLight && f.name == "shape") {
        widget.kind = FieldWidget::Kind::Enum;
        widget.options = kAreaShapes;
    } else if (isLight && (f.name == "twoSided" || f.name == "castShadows")) widget.kind = FieldWidget::Kind::Checkbox;
    else if (isLight && f.name == "intensity") {
        // physical units (scene version 2): what one unit means depends on the light
        if (desc.name == kDirectionalLightName) widget.tooltip = "Lux: a clear day ~100000, overcast ~10000, sunset ~1000, full moon ~0.3.";
        else if (desc.name == kAmbientLightName) widget.tooltip = "Lux reaching an upward surface from a sky of color 1 (the colors scale it).";
        else widget.tooltip = "Lumens: a candle ~13, a 60 W bulb ~800, a street lamp ~20000. In daylight (EV100 ~15) only very strong lights show.";
    }
    else if (isCamera && f.name == "projection") {
        widget.kind = FieldWidget::Kind::Enum;
        widget.options = kProjections;
    } else if (isCamera && f.name == "clearColor") widget.kind = FieldWidget::Kind::Color;
    else if (isCamera && f.name == "priority") widget.tooltip = "With several cameras the one with the highest priority draws.";
    else
        for (const ActivePackage& m : editorPackages_)
            if (!m.faulted && m.module && m.module->customizeField(desc, f, data, widget)) break;
    applyManagedFieldHints(desc, f, widget);  // C# [Range], [Tooltip], [Header], [AssetType], ...
    return widget;
}

namespace {
// "fieldOfView" -> "Field Of View", "castShadows" -> "Cast Shadows", "hp" -> "Hp"
std::string niceFieldName(const std::string& name) {
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (c == '_') {
            if (!out.empty() && out.back() != ' ') out += ' ';
            continue;
        }
        const bool upper = std::isupper(static_cast<unsigned char>(c)) != 0;
        const bool prevLower = i > 0 && (std::islower(static_cast<unsigned char>(name[i - 1])) || std::isdigit(static_cast<unsigned char>(name[i - 1])));
        if (upper && prevLower && !out.empty() && out.back() != ' ') out += ' ';
        out += out.empty() ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
    }
    return out;
}
}  // namespace

bool EditorApp::drawComponentFields(const ComponentDesc& desc, uint8_t* data, const uint8_t* serverData, bool readOnly, bool showSync) {
    bool changed = false;
    if (desc.fields.empty()) {
        ui::hint(desc.name == kServerOnlyName   ? tr("This entity exists only on the server (never sent to clients).")
                 : desc.name == kClientOnlyName ? tr("This entity exists only on clients: each client creates its own copy (cameras, client-side effects).")
                 : desc.name == kStaticName     ? tr("Part of the level that never moves: the server and every client load it from the scene, nothing is sent (the server only keeps it if it collides).")
                                                : tr("(no fields)"));
        return false;
    }
    const bool isModel = desc.name == kModelName;
    const bool isLight = desc.name == kDirectionalLightName || desc.name == kAmbientLightName || desc.name == kPointLightName ||
                         desc.name == kSpotLightName || desc.name == kAreaLightName;
    const float fs = ImGui::GetFontSize();
    ImGui::BeginDisabled(readOnly);
    bool table = ui::beginProperties("##fields");
    for (size_t i = 0; i < desc.fields.size() && table; ++i) {
        const FieldDesc& f = desc.fields[i];
        uint8_t* p = data + f.offset;
        FieldWidget widget = fieldWidget(desc, f, data);
        if (widget.kind == FieldWidget::Kind::Hidden) continue;
        // a group title from C# [Header("...")]: a full-width row between two grids
        if (!widget.header.empty()) {
            ui::endProperties();
            ImGui::Spacing();
            ImGui::SeparatorText(widget.header.c_str());
            table = ui::beginProperties(("##fields" + std::to_string(i)).c_str());
            if (!table) break;
        }
        ImGui::PushID(static_cast<int>(i));

        // Play mode, client world: highlight values that have not arrived from the server yet.
        bool differs = serverData && f.mode != SyncMode::None && std::memcmp(p, serverData + f.offset, f.size) != 0;
        if (differs && f.kind == FieldKind::Quat) {  // quantized: compare the angle between the rotations
            Quat cq, sq;
            std::memcpy(&cq, p, 16);
            std::memcpy(&sq, serverData + f.offset, 16);
            differs = angleBetween(normalize(cq), normalize(sq)) > 0.005f;
        } else if (differs && f.quantBits) {  // quantized values never match bit-for-bit; compare with tolerance
            float tolerance = (f.quantMax - f.quantMin) / static_cast<float>((1ull << f.quantBits) - 1) * 1.01f;
            differs = false;
            int count = f.kind == FieldKind::Vec3 ? 3 : 1;
            for (int a = 0; a < count; ++a) {
                float cv, sv;
                std::memcpy(&cv, p + a * 4, 4);
                std::memcpy(&sv, serverData + f.offset + a * 4, 4);
                differs |= std::abs(cv - sv) > tolerance;
            }
        }

        // ---- name column: sync mark (a colored bar: how the field reaches clients) + name
        const std::string shownName = widget.label.empty() ? niceFieldName(f.name) : widget.label;
        ImGui::TableNextRow();
        ui::undoRowLabel(shownName.c_str());  // "Change “Position”"
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        if (showSync) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec4 c = syncColor(f.mode);
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + 3), ImVec2(at.x + 3, at.y + ImGui::GetFrameHeight() - 3),
                                                      ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, f.mode == SyncMode::None ? 0.35f : 0.95f)), ui::rounding(ui::Shape::Grab));
            ImGui::Dummy(ImVec2(3, 1));
            ImGui::SameLine(0, fs * 0.4f);
        }
        if (differs) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
        ImGui::TextUnformatted(shownName.c_str());
        if (differs) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(f.name.c_str());
            if (widget.tooltip) ImGui::TextUnformatted(tr(widget.tooltip));
            if (!widget.tooltipText.empty()) ImGui::TextUnformatted(widget.tooltipText.c_str());
            if (showSync) ImGui::TextColored(syncColor(f.mode), "%s", syncDescription(f.mode));
            if (differs) ImGui::TextUnformatted(tr("Differs from the server: the update has not arrived yet\n(or the field is OwnerOnly and this client is not the owner)."));
            ImGui::EndTooltip();
        }
        // ---- value column
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::BeginDisabled(widget.readOnly);
        const char* label = "##value";
        if (differs) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));

        if (isModel && f.name == "flags" && f.kind == FieldKind::UInt && f.size == 4) {  // bits as checkboxes
            uint32_t flags;
            std::memcpy(&flags, p, 4);
            bool cast = (flags & kModelNoShadowCasting) == 0;
            if (ImGui::Checkbox(tr("Cast shadows"), &cast)) {
                flags = cast ? flags & ~uint32_t{kModelNoShadowCasting} : flags | kModelNoShadowCasting;
                std::memcpy(p, &flags, 4);
                changed = true;
            }
        } else if (isModel && f.name == "layers" && f.kind == FieldKind::UInt && f.size == 4) {  // rendering layers: a bit mask
            uint32_t mask;
            std::memcpy(&mask, p, 4);
            if (ui::layerMask("##layers", mask)) {
                std::memcpy(p, &mask, 4);
                changed = true;
            }
        } else {
            const bool clamp = widget.min < widget.max;
            switch (f.kind) {
                case FieldKind::Bool: {
                    bool b = *p != 0;
                    if (ImGui::Checkbox(label, &b)) {
                        *p = b ? 1 : 0;
                        changed = true;
                    }
                    break;
                }
                case FieldKind::Int:
                    if (widget.kind == FieldWidget::Kind::Slider && f.size == 4 && clamp) {
                        changed |= ui::sliderInt(label, reinterpret_cast<int*>(p), static_cast<int>(widget.min), static_cast<int>(widget.max), "%d",
                                                 static_cast<int>(widget.min), static_cast<int>(widget.max));
                    } else if (widget.kind == FieldWidget::Kind::Enum && f.size == 4 && !widget.options.empty()) {
                        int v;
                        std::memcpy(&v, p, 4);
                        const int count = static_cast<int>(widget.options.size());
                        int index = std::clamp(v, 0, count - 1);
                        std::vector<const char*> shown;
                        for (const char* o : widget.options) shown.push_back(tr(o));
                        if (ImGui::Combo(label, &index, shown.data(), count)) {
                            std::memcpy(p, &index, 4);
                            changed = true;
                        }
                    } else if (clamp && f.size == 4) {
                        const int lo = static_cast<int>(widget.min), hi = static_cast<int>(widget.max);
                        changed |= ImGui::DragScalar(label, ImGuiDataType_S32, p, 0.2f, &lo, &hi, nullptr, ImGuiSliderFlags_AlwaysClamp);
                    } else {
                        changed |= ImGui::DragScalar(label, intType(f.size, true), p, 0.2f);
                    }
                    break;
                case FieldKind::UInt:
                    if (widget.kind == FieldWidget::Kind::Enum && f.size == 4 && !widget.options.empty()) {
                        uint32_t v;
                        std::memcpy(&v, p, 4);
                        const int count = static_cast<int>(widget.options.size());
                        int index = static_cast<int>(std::min<uint32_t>(v, static_cast<uint32_t>(count - 1)));
                        std::vector<const char*> shown;
                        for (const char* o : widget.options) shown.push_back(tr(o));
                        if (ImGui::Combo(label, &index, shown.data(), count)) {
                            v = static_cast<uint32_t>(index);
                            std::memcpy(p, &v, 4);
                            changed = true;
                        }
                    } else if (widget.kind == FieldWidget::Kind::Checkbox && f.size == 4) {
                        uint32_t v;
                        std::memcpy(&v, p, 4);
                        bool b = v != 0;
                        if (ImGui::Checkbox(label, &b)) {
                            v = b ? 1u : 0u;
                            std::memcpy(p, &v, 4);
                            changed = true;
                        }
                    } else if (widget.kind == FieldWidget::Kind::Color && f.size == 4) {
                        uint32_t c;
                        std::memcpy(&c, p, 4);
                        float rgba[4] = {(c & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, ((c >> 16) & 255) / 255.0f, ((c >> 24) & 255) / 255.0f};
                        if (ImGui::ColorEdit4(label, rgba, ImGuiColorEditFlags_AlphaBar)) {
                            c = packColor(rgba[0], rgba[1], rgba[2], rgba[3]);
                            std::memcpy(p, &c, 4);
                            changed = true;
                        }
                    } else {
                        changed |= ImGui::DragScalar(label, intType(f.size, false), p, 0.2f);
                    }
                    break;
                case FieldKind::Float:
                    if (f.size == 8) {
                        changed |= ImGui::DragScalar(label, ImGuiDataType_Double, p, 0.05f);
                    } else if (widget.kind == FieldWidget::Kind::Degrees) {
                        float radians;
                        std::memcpy(&radians, p, 4);
                        float degrees = radians * kRadToDeg;
                        if (ImGui::DragFloat(label, &degrees, 0.5f, 0.0f, 0.0f, "%.1f°")) {
                            radians = degrees / kRadToDeg;
                            std::memcpy(p, &radians, 4);
                            changed = true;
                        }
                    } else if (widget.kind == FieldWidget::Kind::Slider && clamp) {
                        changed |= ui::sliderFloat(label, reinterpret_cast<float*>(p), widget.min, widget.max, "%.3f", widget.min, widget.max);
                    } else if (clamp) {
                        changed |= ui::dragFloat(label, reinterpret_cast<float*>(p), (widget.max - widget.min) / 300.0f, widget.min, widget.max, "%.3f");
                    } else if (isLight && f.name == "shadowStrength") {
                        changed |= ui::sliderFloat(label, reinterpret_cast<float*>(p), 0.0f, 1.0f, "%.2f", 0.0f, 1.0f, 0.01f);
                    } else if (isLight) {  // intensity, range, sizes: never negative
                        changed |= ui::dragFloat(label, reinterpret_cast<float*>(p), 0.05f, 0.0f, FLT_MAX, "%.3f");
                    } else {
                        changed |= ImGui::DragFloat(label, reinterpret_cast<float*>(p), 0.05f);
                    }
                    break;
                case FieldKind::Vec3:
                    if (widget.kind == FieldWidget::Kind::Color) changed |= ImGui::ColorEdit3(label, reinterpret_cast<float*>(p), ImGuiColorEditFlags_Float);
                    else changed |= ImGui::DragFloat3(label, reinterpret_cast<float*>(p), 0.05f);
                    break;
                case FieldKind::Quat: {
                    // Shown as angles in degrees (X pitch, Y yaw, Z roll). The angles shown last are kept
                    // while the rotation stays the same, so dragging never jumps to another triple of
                    // angles that means the same rotation.
                    static std::unordered_map<const void*, std::pair<Quat, Vec3>> shown;
                    if (shown.size() > 512) shown.clear();
                    Quat q;
                    std::memcpy(&q, p, 16);
                    q = normalize(q);
                    Vec3 deg;
                    if (auto it = shown.find(p); it != shown.end() && angleBetween(it->second.first, q) < 1e-4f) {
                        deg = it->second.second;
                    } else {
                        float yaw, pitch, roll;
                        toYawPitchRoll(q, yaw, pitch, roll);
                        deg = {pitch * kRadToDeg, yaw * kRadToDeg, roll * kRadToDeg};
                    }
                    if (ImGui::DragFloat3(label, &deg.x, 0.5f, 0.0f, 0.0f, "%.1f°")) {
                        q = quatFromYawPitchRoll(deg.y / kRadToDeg, deg.x / kRadToDeg, deg.z / kRadToDeg);
                        std::memcpy(p, &q, 16);
                        changed = true;
                    }
                    shown[p] = {q, deg};
                    break;
                }
                case FieldKind::Asset: {
                    uint64_t id;
                    std::memcpy(&id, p, 8);
                    uint32_t mask = widget.assetTypes ? widget.assetTypes : f.assetTypes;
                    if (!mask) mask = assetTypesFromName(f.name);  // an untyped C# AssetRef: guess from its name
                    if (assetField(label, id, mask, readOnly || widget.readOnly)) {
                        std::memcpy(p, &id, 8);
                        changed = true;
                    }
                    break;
                }
                case FieldKind::String:
                    changed |= ImGui::InputText(label, reinterpret_cast<char*>(p), f.size);
                    break;
                default: {
                    std::string hex;
                    for (uint32_t b = 0; b < std::min<uint32_t>(f.size, 16); ++b) hex += std::format("{:02x} ", p[b]);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled("%s%s", hex.c_str(), f.size > 16 ? "..." : "");
                    break;
                }
            }
        }
        if (differs) ImGui::PopStyleColor();
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (table) ui::endProperties();
    ImGui::EndDisabled();
    return changed;
}

ui::Icon EditorApp::componentIcon(const std::string& name) const {
    using ui::Icon;
    if (name == kTransformName) return Icon::Move;
    if (name == kModelName) return Icon::Model;
    if (name == kCameraName) return Icon::Camera;
    if (name == kDirectionalLightName || name == kAmbientLightName || name == kPointLightName || name == kSpotLightName || name == kAreaLightName)
        return Icon::Light;
    if (name == kServerOnlyName) return Icon::Server;
    if (name == kClientOnlyName) return Icon::Client;
    if (name == kStaticName) return Icon::Static;
    if (name.rfind("MultiEngine.", 0) != 0) return Icon::Script;  // the game's C#
    return Icon::Entity;
}

fs::path EditorApp::scriptDeclaring(std::string_view typeName) const {
    // the .cs file with "struct <Name>" / "class <Name>" (Scripts/, Packages/, imported samples)
    if (!projectOpen_) return {};
    const std::string name(componentShortName(typeName));
    const std::regex declaration("\\b(struct|class|record)\\s+" + name + "\\b");
    std::error_code ec;
    for (const fs::path& root : {project_.scriptsDir(), project_.packagesDir(), project_.assetsDir() / "Samples"}) {
        for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
            if (ec) break;
            if (it->path().extension() != ".cs") continue;
            const std::string dir = pathToUtf8(it->path());
            if (dir.find("/obj/") != std::string::npos || dir.find("\\obj\\") != std::string::npos) continue;
            std::ifstream in(it->path(), std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (text.find(name) != std::string::npos && std::regex_search(text, declaration)) return it->path();
        }
    }
    return {};
}

void EditorApp::drawModelProblems(const Model& model) {
    // what the renderer made of it: nothing is filled in silently, so say why it looks the way it does
    if (model.mesh == 0) {
        ui::helpBox(tr("No mesh: nothing is drawn. Pick a model, or Cube (built-in) for the default."), 1);
    } else if (const std::string why = scene_->meshError(model.mesh); !why.empty()) {
        ui::helpBox(trf("The mesh is drawn as the error mesh: {}.", tr(why.c_str())).c_str(), 2);
    }
    if (model.material == 0) {
        ui::helpBox(tr("No material: drawn with the error material (magenta checker). Pick a material, or Default Lit (built-in)."), 2);
    } else if (const std::string why = scene_->materialError(model.material); !why.empty()) {
        ui::helpBox(trf("The material is drawn with the error material: {}.", tr(why.c_str())).c_str(), 2);
    }
}

bool EditorApp::drawComponentMenu(World& world, EntityId e, const ComponentDesc& desc, bool& remove) {
    bool changed = false;
    uint8_t* data = static_cast<uint8_t*>(world.get(desc.id, e));
    if (ImGui::MenuItem(tr("Reset values"), nullptr, false, data != nullptr)) {
        if (!desc.defaults.empty()) std::memcpy(data, desc.defaults.data(), std::min<size_t>(desc.size, desc.defaults.size()));
        else std::memset(data, 0, desc.size);
        changed = true;
    }
    if (ImGui::MenuItem(tr("Copy values"), nullptr, false, data != nullptr)) {
        json fields = json::object();
        for (const FieldDesc& f : desc.fields) fields[f.name] = scene::fieldValue(f, data + f.offset);
        componentClipboard_ = json{{"component", desc.name}, {"fields", fields}};
        ImGui::SetClipboardText(componentClipboard_.dump(2).c_str());
    }
    const bool canPaste = componentClipboard_.is_object() && componentClipboard_.value("component", "") == desc.name;
    if (ImGui::MenuItem(tr("Paste values"), nullptr, false, canPaste && data)) {
        for (const FieldDesc& f : desc.fields)
            if (auto it = componentClipboard_["fields"].find(f.name); it != componentClipboard_["fields"].end()) scene::setFieldValue(f, *it, data + f.offset);
        changed = true;
    }
    if (desc.name.rfind("MultiEngine.", 0) != 0) {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Edit script"))) {
            const fs::path file = scriptDeclaring(desc.name);
            if (file.empty()) logWarn("{}", trf("No script declares {} (Scripts/, Packages/)", desc.name));
            else openScript(file);
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Remove component"))) remove = true;
    return changed;
}

bool EditorApp::drawEditableComponents(World& world, EntityId e, const json* missing,
                                       const std::function<void(const std::string&)>& removeMissing) {
    bool changed = false;
    const ComponentRegistry& reg = world.registry();
    ComponentId toRemove = kInvalidComponent;
    // ClientOnly and Static entities never go through the network: no "sent to clients / server only" marks.
    const ComponentId clientOnlyId = reg.idOf(kClientOnlyName), staticId = reg.idOf(kStaticName);
    const bool clientOnly = clientOnlyId != kInvalidComponent && world.has(clientOnlyId, e);
    const bool isStatic = !clientOnly && staticId != kInvalidComponent && world.has(staticId, e) &&
                          !world.has(reg.idOf(kServerOnlyName), e);
    for (ComponentId c : sortedComponents(world, e)) {
        const ComponentDesc& desc = reg.get(c);
        if (desc.name == kNameName) continue;  // edited in the header
        ImGui::PushID(c);
        const char* where = clientOnly || isStatic ? "" : desc.replicated() ? tr("synced") : tr("server only");
        const ui::HeaderResult header = ui::sectionHeader(std::string(shortName(desc.name)).c_str(), componentIcon(desc.name), where);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s\n%s", desc.name.c_str(),
                              clientOnly ? tr("only on clients")
                              : isStatic ? tr("loaded from the scene by every client (and the server), never sent")
                              : desc.replicated() ? tr("replicated to clients")
                                                  : tr("server only"));
        if (header.menu) ImGui::OpenPopup("componentMenu");
        if (ImGui::BeginPopupContextItem("componentMenuRight")) {
            bool remove = false;
            changed |= drawComponentMenu(world, e, desc, remove);
            if (remove) toRemove = c;
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("componentMenu")) {
            bool remove = false;
            changed |= drawComponentMenu(world, e, desc, remove);
            if (remove) toRemove = c;
            ImGui::EndPopup();
        }
        if (header.open) {
            ImGui::Indent(ImGui::GetStyle().IndentSpacing * 0.35f);
            bool replaced = false;
            changed |= drawManagedInspector(world, e, desc, replaced);  // C# [CustomInspector]
            if (!replaced) changed |= drawComponentFields(desc, static_cast<uint8_t*>(world.get(c, e)), nullptr, false, !clientOnly);
            if (desc.name == kModelName) drawModelProblems(*static_cast<const Model*>(world.get(c, e)));
            forEachPackage("drawComponentExtras", [&](EditorPackage& m) { changed |= m.drawComponentExtras(world, e, desc); });
            ImGui::Unindent(ImGui::GetStyle().IndentSpacing * 0.35f);
            ImGui::Spacing();
        }
        ImGui::PopID();
    }
    if (toRemove != kInvalidComponent) {
        world.remove(toRemove, e);
        changed = true;
    }
    if (missing) {
        std::string removeName;
        for (const auto& [name, fields] : missing->items()) {
            ImGui::PushID(name.c_str());
            const ui::HeaderResult header =
                ui::sectionHeader(std::string(shortName(name)).c_str(), ui::Icon::Warning, tr("missing script"), true, ui::color(ui::Role::Warn));
            if (header.menu) ImGui::OpenPopup("missingMenu");
            if (ImGui::BeginPopup("missingMenu")) {
                if (ImGui::MenuItem(tr("Remove component"))) removeName = name;
                ImGui::EndPopup();
            }
            if (header.open) {
                ui::helpBox(trf("The C# type {} does not exist (renamed, deleted or not compiled). Its data is kept: build the scripts or remove the component.", name).c_str(), 1);
                ui::hint(fields.dump().c_str());
            }
            ImGui::PopID();
        }
        if (!removeName.empty()) {
            removeMissing(removeName);
            changed = true;
        }
    }

    ImGui::Spacing();
    float w = ImGui::GetContentRegionAvail().x;
    const float bw = std::min(w, ImGui::GetFontSize() * 14);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - bw) * 0.5f);
    if (ui::button(tr("Add Component"), ui::Icon::Plus, nullptr, false, bw)) {
        assetFilter_.clear();
        ImGui::OpenPopup("add");
    }
    if (ImGui::BeginPopup("add")) {
        char buf[64];
        std::strncpy(buf, assetFilter_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        // Enter in the search field: the first result
        undoService().pushIgnore();  // a search
        const bool enter = ImGui::InputTextWithHint("##f", tr("search"), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
        undoService().popIgnore();
        assetFilter_ = buf;
        const std::string fl = lower(assetFilter_);
        // the component types as a tree of groups (ComponentTree.h); those the entity has are left out
        const ComponentTreeNode tree = componentTree(reg, [&](const ComponentDesc& d) { return !world.has(d.id, e); });
        auto add = [&](const ComponentDesc* d) {
            world.add(d->id, e);
            changed = true;
            ImGui::CloseCurrentPopup();
        };
        auto item = [&](const ComponentDesc* d, const std::string& groupPath) {
            ImGui::PushID(d->name.c_str());
            if (ImGui::Selectable(std::string(shortName(d->name)).c_str(), false, ImGuiSelectableFlags_SpanAvailWidth)) add(d);
            if (ImGui::IsItemHovered()) {
                std::string fields;
                for (const auto& f : d->fields) fields += "\n  " + f.name + "  (" + syncLetter(f.mode) + ")";
                ImGui::SetTooltip("%s%s%s", d->name.c_str(), d->replicated() ? tr("\nreplicated to clients") : tr("\nserver only"), fields.c_str());
            }
            if (!groupPath.empty()) {  // search results: where it lives
                ImGui::SameLine();
                ImGui::TextDisabled("%s", groupPath.c_str());
            }
            ImGui::PopID();
        };
        ImGui::BeginChild("##components", ImVec2(ImGui::GetFontSize() * 22, ImGui::GetFontSize() * 24), ImGuiChildFlags_NavFlattened);
        if (!fl.empty()) {
            // a search flattens the tree: name, full type name or group path
            const std::vector<const ComponentDesc*> found = searchComponentTree(tree, fl);
            if (enter && !found.empty()) add(found.front());
            for (const ComponentDesc* d : found) item(d, componentGroupPath(*d));
            if (found.empty()) ImGui::TextDisabled("%s", tr("nothing found"));
        } else {
            // groups open or closed as they were last time (arrows: Left / Right, Enter adds)
            json& open = settings_.modules["addComponent"];
            if (!open.is_object()) open = json::object();
            std::function<void(const ComponentTreeNode&)> draw = [&](const ComponentTreeNode& node) {
                for (const ComponentTreeNode& g : node.groups) {
                    const bool wasOpen = open.value(g.key, g.key == "game");  // the game's own components open by default
                    ImGui::SetNextItemOpen(wasOpen, ImGuiCond_Always);
                    const std::string label = componentGroupLabel(g) + "  (" + std::to_string(g.count()) + ")###" + g.key;
                    const bool isOpen = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
                    if (isOpen != wasOpen) {
                        open[g.key] = isOpen;
                        saveSettings();
                    }
                    if (isOpen) {
                        draw(g);
                        ImGui::TreePop();
                    }
                }
                for (const ComponentDesc* d : node.items) item(d, {});
            };
            draw(tree);
            if (tree.count() == 0) ImGui::TextDisabled("%s", tr("nothing found"));
        }
        ImGui::EndChild();
        ImGui::Separator();
        if (ImGui::Selectable(tr("New C# component..."))) {
            createKind_ = CreateKind::Script;
            createScriptKind_ = ScriptKind::Component;
            createFolder_ = project_.scriptsDir() / "Shared";
            nameBuffer_[0] = 0;
            openModal(Modal::CreateItem);
        }
        ImGui::EndPopup();
    }
    return changed;
}

void EditorApp::drawInspector() {
    if (!ImGui::Begin(windowTitle("Inspector", "Inspector").c_str())) {
        ImGui::End();
        return;
    }
    // edits go to: the selected file's own history (its file and .meta), the scene's, or nothing (play mode's worlds)
    if (selection_.hasFile()) undoService().bind(assetUndo(selection_.file()));
    else if (play_.running()) undoService().bindNone();
    else undoService().bind(*sceneUndo_);
    if (selection_.hasFile()) drawAssetInspector();
    else if (play_.running()) drawPlayEntityInspector();
    else if (selection_.primary() != kInvalidEntity && edit_.world().alive(selection_.primary())) drawEditEntityInspector(selection_.primary());
    else ui::emptyState(tr("Nothing selected"), tr("Select an entity in the Hierarchy or the Scene view, or a file in the Project window."), ui::Icon::Info);
    ImGui::End();
}

// Name field, id and what kind of entity it is: the top of the entity inspector.
void EditorApp::drawEntityHeader(World& world, EntityId e, bool editable, const char* where) {
    const float fs = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    // icon of its kind
    ui::Icon icon = ui::Icon::Entity;
    for (ComponentId c : sortedComponents(world, e)) {
        const ui::Icon ci = componentIcon(world.registry().get(c).name);
        if (ci == ui::Icon::Camera || ci == ui::Icon::Light || ci == ui::Icon::Server || ci == ui::Icon::Client || ci == ui::Icon::Model) {
            icon = ci;
            if (ci != ui::Icon::Model) break;
        }
    }
    ui::icon(icon, ui::accentColor(), fs * 1.6f);
    ImGui::SameLine();
    const float idW = ImGui::CalcTextSize("#00000").x + style.FramePadding.x * 2;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (fs * 1.6f - ImGui::GetFrameHeight()) * 0.5f);
    Name* name = static_cast<Name*>(world.get(world.registry().idOf(kNameName), e));
    char buffer[sizeof(Name::text)] = {};
    if (name) std::memcpy(buffer, name->text, sizeof(buffer));
    else if (!editable) std::strncpy(buffer, entityLabel(world, e).c_str(), sizeof(buffer) - 1);
    if (renameEntityRequested_ && editable) {
        ImGui::SetKeyboardFocusHere();
        renameEntityRequested_ = false;
    }
    ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - idW));
    ImGui::BeginDisabled(!editable);
    ui::undoRowLabel(tr("Name"));  // the undo step: Change “Name”
    if (ImGui::InputTextWithHint("##name", tr("name"), buffer, sizeof(buffer)) && editable) {
        if (!name) name = static_cast<Name*>(world.add(world.registry().idOf(kNameName), e));
        if (name) std::memcpy(name->text, buffer, sizeof(buffer));
        if (&world == &edit_.world()) edit_.markChanged();
        else prefabChanged_ = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("#%u", e);
    // chips: where it exists, prefab, folder
    const ComponentRegistry& reg = world.registry();
    auto has = [&](const char* n) {
        const ComponentId id = reg.idOf(n);
        return id != kInvalidComponent && world.has(id, e);
    };
    bool any = false;
    auto chip = [&](const char* text, ImU32 color, const char* tip) {
        if (any) ImGui::SameLine(0, style.ItemSpacing.x * 0.5f);
        ui::badge(text, color);
        if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        any = true;
    };
    if (where) chip(where, ui::hueColor(ui::Hue::Steel), nullptr);
    if (has(kServerOnlyName)) chip(tr("Server only"), ui::hueColor(ui::Hue::Violet), tr("Created only on the server; clients never get it."));
    else if (has(kClientOnlyName)) chip(tr("Client only"), ui::hueColor(ui::Hue::Teal), tr("Every client creates its own copy; the server has none."));
    else if (has(kStaticName)) chip(tr("Static"), ui::hueColor(ui::Hue::Sand), tr("Part of the level: every client loads it from the scene, the server too if it collides. Never sent."));
    else if (!where) chip(tr("Server + clients"), ui::hueColor(ui::Hue::Green), tr("Created on the server; clients that see it get its [Sync] fields."));
    if (&world == &edit_.world() && !play_.running()) {
        const EntityMeta& meta = edit_.meta(e);
        if (meta.prefab) chip(trf("Prefab: {}", assets_.displayName(meta.prefab)).c_str(), ui::assetColor(5), tr("Placed from this prefab (a copy: changing the prefab does not change it)."));
        if (!meta.folder.empty()) chip(meta.folder.c_str(), ui::assetColor(1), tr("Folder in the Hierarchy (editor only)"));
        if (meta.hidden) chip(tr("Hidden"), ui::hueColor(ui::Hue::Gray), tr("Hidden in the Scene view (editor only)"));
        if (meta.locked) chip(tr("Locked"), ui::hueColor(ui::Hue::Gray), tr("Not clickable in the Scene view (editor only)"));
    }
    ImGui::Spacing();
}

void EditorApp::drawEditEntityInspector(EntityId e) {
    World& world = edit_.world();
    const std::vector<EntityId> chosen = selectedEntities();
    if (chosen.size() > 1) {
        ui::helpBox(trf("{} entities selected. The inspector shows the last one; delete, duplicate, move to a folder, hide and lock work on all (Hierarchy).", chosen.size()).c_str());
        ImGui::Spacing();
    }
    drawEntityHeader(world, e, true, nullptr);

    // A camera on a server entity would never reach the players: cameras are client-side.
    const ComponentId cameraId = edit_.registry().idOf(kCameraName), clientOnlyId = edit_.registry().idOf(kClientOnlyName);
    if (cameraId != kInvalidComponent && clientOnlyId != kInvalidComponent && world.has(cameraId, e) && !world.has(clientOnlyId, e)) {
        ui::helpBox(tr("Cameras are client-side: without ClientOnly this entity is created on the server and the players never get its camera."), 1);
        if (ui::button(tr("Add ClientOnly"), ui::Icon::Client)) {
            world.add(clientOnlyId, e);
            edit_.markChanged();
        }
        ImGui::Spacing();
    }

    // Level geometry without game data: replicating it to every player who walks by costs bandwidth for nothing.
    if (staticCandidate(world, e)) {
        ui::helpBox(tr("This looks like part of the level (nothing moves it, no game data). Mark it Static: it is then loaded by every client from the scene and never sent over the network."));
        if (ui::button(tr("Mark Static"), ui::Icon::Static)) setStatic(chosen.empty() ? std::vector<EntityId>{e} : chosen, true);
        ImGui::Spacing();
    }

    bool changed = drawEditableComponents(world, e, edit_.missing(e), [this, e](const std::string& n) { edit_.removeMissing(e, n); });
    if (changed) edit_.markChanged();
}

void EditorApp::drawPlayEntityInspector() {
    World* world = play_.viewedWorld();
    if (!world || selection_.primary() == kInvalidEntity) {
        ui::emptyState(tr("Nothing selected"), tr("Select an entity in the Hierarchy or click it in the Scene view."), ui::Icon::Info);
        return;
    }
    if (!world->alive(selection_.primary())) {
        ui::emptyState(trf("Entity #{}", selection_.primary()).c_str(),
                       play_.viewed() > 0 ? tr("This client does not see it (out of view range, server-only, or not arrived yet).")
                                            : trf("does not exist in: {}", play_.viewedName()).c_str(),
                       ui::Icon::EyeOff);
        return;
    }
    const bool isServer = play_.viewsServer();
    drawEntityHeader(*world, selection_.primary(), false, play_.viewedName().c_str());
    ClientId owner = world->owner(selection_.primary());
    if (owner != kNoClient) ImGui::TextColored(ui::colorVec(ui::Role::Info), "%s", trf("owner: player {}", owner).c_str());
    if (isServer) {
        int visibleOn = 0;
        for (int c = 0; c < play_.session()->clientCount(); ++c)
            if (play_.viewedInstance() && play_.viewedInstance()->knows(play_.session()->client(c).id(), selection_.primary())) ++visibleOn;
        ImGui::TextDisabled("%s", trf("visible on {} of {} clients", visibleOn, play_.session()->clientCount()).c_str());
    }
    const bool local = !isServer && selection_.primary() >= kFirstLocalEntity;  // ClientOnly / Static from the scene, or made by client code
    ui::hint(isServer ? tr("Server: changes to [Sync] fields are sent to clients. Play mode changes are not saved.")
             : local  ? tr("This client's own entity (ClientOnly or Static from the scene, or created by client code): changes stay on this client.")
                      : tr("Client: read only (state from the server)."));
    ImGui::Spacing();

    World* server = isServer || local ? nullptr : play_.world(0);
    for (ComponentId c : sortedComponents(*world, selection_.primary())) {
        const ComponentDesc& desc = world->registry().get(c);
        if (desc.name == kNameName) continue;
        ImGui::PushID(c);
        if (ui::sectionHeader(std::string(shortName(desc.name)).c_str(), componentIcon(desc.name), nullptr, true, 0, false).open) {
            const uint8_t* serverData = server && server->alive(selection_.primary()) ? static_cast<const uint8_t*>(server->get(c, selection_.primary())) : nullptr;
            ImGui::Indent(ImGui::GetStyle().IndentSpacing * 0.35f);
            drawComponentFields(desc, static_cast<uint8_t*>(world->get(c, selection_.primary())), serverData, !isServer && !local, !local);
            ImGui::Unindent(ImGui::GetStyle().IndentSpacing * 0.35f);
            ImGui::Spacing();
        }
        ImGui::PopID();
    }
}

void EditorApp::drawPrefabInspector() {
    if (!prefabWorld_ || prefabEntity_ == kInvalidEntity) {
        ImGui::TextDisabled("%s", tr("Cannot read this prefab."));
        return;
    }
    drawEntityHeader(*prefabWorld_, prefabEntity_, true, tr("Prefab"));
    ui::hint(tr("Changes are saved to the prefab file. Spawners and World.Instantiate use the new values; entities already placed in scenes are copies and stay as they are."));
    ImGui::Spacing();
    json* missing = prefabMissing_.empty() ? nullptr : &prefabMissing_;
    if (drawEditableComponents(*prefabWorld_, prefabEntity_, missing, [this](const std::string& n) { prefabMissing_.erase(n); }))
        prefabChanged_ = true;
}

void EditorApp::drawAssetInspector() {
    const fs::path& path = selection_.file();
    std::error_code ec;
    const bool isDir = fs::is_directory(path, ec);
    const AssetInfo* info = assets_.findByPath(path);
    AssetType type = isDir ? AssetType::Folder : AssetDatabase::typeFromExtension(path);

    ImGui::TextUnformatted(pathToUtf8(path.filename()).c_str());
    ImGui::TextDisabled("%s  |  %s", assetTypeLabel(type), pathToUtf8(path.lexically_relative(project_.root).generic_u8string()).c_str());
    if (info) {
        ImGui::TextDisabled("id %s", AssetDatabase::idToString(info->id).c_str());
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            ImGui::TextUnformatted(pathToUtf8(path.filename()).c_str());
            ImGui::EndDragDropSource();
        }
    }
    ImGui::Separator();

    switch (type) {
        case AssetType::Model: {
            if (!info) break;
            // import settings come from the importer (model import module)
            bool drawn = false;
            forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn)
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No importer for models: enable \"Model import (assimp)\" in the Package Manager."));
            render::MeshHandle mesh = scene_->meshFor(info->id);
            Vec3 mn, mx;
            scene_->meshBounds(mesh, mn, mx);
            if (mesh == render::SceneRenderer::kMeshLoading) ImGui::TextDisabled("%s", tr("Loading..."));
            else if (scene_->isErrorMesh(mesh)) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Not imported (see the console). Scenes show the error mesh instead."));
            else ImGui::TextDisabled("%s", trf("Size: {:.2f} x {:.2f} x {:.2f}", mx.x - mn.x, mx.y - mn.y, mx.z - mn.z).c_str());
            ImGui::SeparatorText(tr("Use"));
            ImGui::BeginDisabled(play_.running());
            if (ui::button(tr("Place in scene"))) placeAsset(info->id, placementPoint());
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ui::button(tr("Create prefab"))) createPrefabFromModel(info->id, project_.assetsDir() / "Prefabs");
            ui::hint(tr("Tip: drag the model into the view to place it."));
            forEachPackage("drawAssetInspectorExtras", [&](EditorPackage& m) { m.drawAssetInspectorExtras(*info); });
            break;
        }
        case AssetType::Material:
        case AssetType::Texture:
        case AssetType::ShaderGraph: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Enable \"Shader Graph\" in the Package Manager to edit this file."));
            break;
        }
        case AssetType::Animation: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Enable \"Animation\" in the Package Manager to edit this file."));
            break;
        }
        case AssetType::Audio:
        case AssetType::AudioEvent: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Enable \"Audio\" in the Package Manager to edit and play sounds."));
            break;
        }
        case AssetType::UiDocument:
        case AssetType::UiStyleSheet:
        case AssetType::Font: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Enable \"UI\" in the Package Manager to edit UI documents."));
            break;
        }
        case AssetType::Prefab:
            if (info) {
                ImGui::BeginDisabled(play_.running());
                if (ui::button(tr("Place in scene"))) placeAsset(info->id, placementPoint());
                ImGui::EndDisabled();
                ImGui::Spacing();
            }
            drawPrefabInspector();
            break;
        case AssetType::Scene: {
            const bool current = edit_.file() == path;
            const std::string rel = pathToUtf8(path.lexically_relative(project_.root).generic_u8string());
            const bool startup = startupScenePath() == rel;  // the default map's first scene
            if (current) ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("This scene is open."));
            if (startup) ImGui::TextDisabled("%s", tr("Startup scene of the project."));
            ImGui::BeginDisabled(current || play_.running());
            if (ui::button(tr("Open"))) openPath(path);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(startup);
            if (ui::button(tr("Set as startup scene"))) setStartupScene(rel);
            ImGui::EndDisabled();
            break;
        }
        case AssetType::Map: {
            const MapDefinition* map = info ? projectMaps().findById(info->id) : nullptr;
            if (!map) ImGui::TextDisabled("%s", tr("Not one of the project's maps yet (Project Settings > Maps)."));
            else {
                if (projectMaps().defaultMap() == map) ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("Players start in this map."));
                ImGui::TextUnformatted(trf("{}: {}", tr("Instances"), instancingPolicyName(map->policy)).c_str());
                for (const std::string& scene : map->scenes) ImGui::BulletText("%s", scene.c_str());
            }
            if (ui::button(tr("Edit in Project Settings"))) {
                settingsPage_ = "Maps";
                mapsPage_.loaded = false;
                if (map) mapsPage_.selected = map->name;
                focusWindow("ProjectSettings");
            }
            break;
        }
        case AssetType::Folder:
            if (ui::button(tr("Open"))) contentFolder_ = path;
            break;
        default: {
            // asset types of packages (volume profiles, ...): their editor draws the inspector
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (drawn) break;
            if (ui::button(tr("Open"))) openPath(path);
            ImGui::SameLine();
            if (ui::button(tr("Show in folder"))) revealInFileManager(path);
            // preview of text files (scripts, notes, ...)
            if (path.extension() == ".cs" || type == AssetType::Text || type == AssetType::Script) {
                static fs::path cachedPath;
                static std::string cachedText;
                static fs::file_time_type cachedTime{};
                auto time = fs::last_write_time(path, ec);
                if (cachedPath != path || cachedTime != time) {
                    cachedPath = path;
                    cachedTime = time;
                    std::ifstream in(path, std::ios::binary);
                    cachedText.assign(65536, '\0');
                    in.read(cachedText.data(), static_cast<std::streamsize>(cachedText.size()));
                    cachedText.resize(static_cast<size_t>(in.gcount()));
                }
                ImGui::InputTextMultiline("##text", cachedText.data(), cachedText.size() + 1, ImVec2(-FLT_MIN, -FLT_MIN),
                                          ImGuiInputTextFlags_ReadOnly);
            } else if (!isDir) {
                ImGui::TextDisabled("%s", trf("{} KB", fs::file_size(path, ec) / 1024).c_str());
            }
            break;
        }
    }
}

// ============================================================================ network + console

void EditorApp::drawNetworkPanel() {
    if (!ImGui::Begin(windowTitle("Network", "Network").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // statistics
    if (!play_.running()) {
        ImGui::TextDisabled("%s", tr("Statistics appear in play mode."));
        ImGui::End();
        return;
    }
    static const MapInstance::Stats none{};
    const auto& s = play_.viewedInstance() ? play_.viewedInstance()->stats() : none;
    float lastR = reliableKBs_[(statsOffset_ + kHistory - 1) % kHistory];
    float lastU = unreliableKBs_[(statsOffset_ + kHistory - 1) % kHistory];
    ImGui::TextUnformatted(trf("Server: tick {}  |  sent: {:.1f} kB/s reliable, {:.1f} kB/s unreliable  |  snapshots cut by budget: {}",
                               play_.session()->server().currentTick(), lastR, lastU, s.snapshotsTruncated)
                               .c_str());
    float maxValue = 1.0f;
    for (float v : unreliableKBs_) maxValue = std::max(maxValue, v);
    for (float v : reliableKBs_) maxValue = std::max(maxValue, v);
    float plotWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    ImGui::PlotLines("##unrel", unreliableKBs_, kHistory, statsOffset_, tr("unreliable kB/s"), 0, maxValue * 1.1f, ImVec2(plotWidth, 60));
    ImGui::SameLine();
    ImGui::PlotLines("##rel", reliableKBs_, kHistory, statsOffset_, tr("reliable kB/s"), 0, maxValue * 1.1f, ImVec2(plotWidth, 60));

    if (ImGui::BeginTable("clients", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(tr("Client"));
        ImGui::TableSetupColumn(tr("Player"));
        ImGui::TableSetupColumn(tr("Sees entities"));
        ImGui::TableSetupColumn(tr("Snapshots (applied / discarded)"));
        ImGui::TableSetupColumn(tr("Received"));
        ImGui::TableSetupColumn(tr("Server tick / render tick"));
        ImGui::TableSetupColumn(tr("Prediction (corrections / waiting)"));
        ImGui::TableHeadersRow();
        for (int c = 0; c < play_.session()->clientCount(); ++c) {
            ClientHost& client = play_.session()->client(c);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%d", c);
            ImGui::TableNextColumn();
            ImGui::Text("%u%s", client.id(), client.connected() ? "" : tr(" (connecting...)"));
            ImGui::TableNextColumn();
            ImGui::Text("%zu", client.world().entityCount());
            ImGui::TableNextColumn();
            ImGui::Text("%llu / %llu", static_cast<unsigned long long>(client.stats().snapshotsApplied),
                        static_cast<unsigned long long>(client.stats().snapshotsDiscarded));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f kB", client.stats().bytesReceived / 1024.0);
            ImGui::TableNextColumn();
            ImGui::Text("%u / %.1f", client.latestServerTick(), client.renderTick());
            ImGui::TableNextColumn();
            if (client.predictedEntity() != kInvalidEntity) {
                const auto& ps = client.predictionStats();
                ImGui::Text("%llu / %u", static_cast<unsigned long long>(ps.corrections), ps.unacknowledged);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", trf("Corrections: the server disagreed with the prediction and the client replayed its inputs.\nWaiting: inputs not yet confirmed (about the round trip time x 60).\nLast correction: {:.3f} m", ps.lastError).c_str());
            } else {
                ImGui::TextDisabled("-");
            }
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void EditorApp::drawConsole() {
    if (!ImGui::Begin(windowTitle("Console", "Console").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // the log and its filters
    if (ui::button(tr("Clear"))) LogBuffer::instance().clear();
    ImGui::SameLine();
    ImGui::Checkbox(tr("Auto-scroll"), &consoleAutoScroll_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    const char* levels[] = {"debug", "info", "warn", "error"};
    ImGui::Combo("##level", &consoleMinLevel_, levels, 4);
    ImGui::SameLine();
    bool debug = logLevel() == LogLevel::Debug;
    if (ImGui::Checkbox(tr("collect debug"), &debug)) setLogLevel(debug ? LogLevel::Debug : LogLevel::Info);

    // "path\File.cs(12,5): error CS1002: ..." -> double-click opens the file at that line
    static const std::regex location(R"(^\s*(.+?\.cs)\((\d+),(\d+)\))");
    if (ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
        int index = 0;
        std::string openFile, copyText;  // acted on after forEach (it holds the log lock)
        int openLine = 0, openColumn = 0;
        LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
            ++index;
            if (static_cast<int>(line.level) < consoleMinLevel_) return;
            ImVec4 color = line.level == LogLevel::Error  ? ui::colorVec(ui::Role::Bad)
                           : line.level == LogLevel::Warn ? ui::colorVec(ui::Role::Warn)
                           : line.level == LogLevel::Debug ? ui::colorVec(ui::Role::TextDim)
                                                           : ui::colorVec(ui::Role::Text);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::PushID(index);
            ImGui::Selectable(line.text.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && projectOpen_) {
                std::smatch m;
                if (std::regex_search(line.text, m, location)) {
                    openFile = m[1].str();
                    openLine = std::stoi(m[2].str());
                    openColumn = std::stoi(m[3].str());
                }
            }
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem(tr("Copy"))) copyText = line.text;
                ImGui::EndPopup();
            }
            ImGui::PopID();
            ImGui::PopStyleColor();
        });
        if (consoleAutoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
        if (!copyText.empty()) ImGui::SetClipboardText(copyText.c_str());
        if (!openFile.empty()) openScript(pathFromUtf8(openFile), openLine, openColumn);
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace me::editor
