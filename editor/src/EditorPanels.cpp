// Hierarchy, Inspector, Play settings, Network and Console panels.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <regex>

#include "EditorApp.h"
#include "me/editor/Widgets.h"
#include "LogBuffer.h"
#include "me/editor/Platform.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetworkSettings.h"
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
    if (name == kServerOnlyName || name == kClientOnlyName) return 3;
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
        case AssetType::Folder: return tr("Folder");
        default: return tr("File");
    }
}

}  // namespace

// ============================================================================ play settings

void EditorApp::drawPlaySettings() {
    if (!ImGui::Begin(windowTitle("Play settings", "PlaySettings").c_str())) {
        ImGui::End();
        return;
    }
    const bool running = session_ != nullptr;

    ImGui::SeparatorText(tr("Session"));
    ImGui::BeginDisabled(running);
    ui::sliderInt(tr("Clients"), &playSettings_.clientCount, 0, 16, "%d", 0, 256);
    ImGui::EndDisabled();
    // Server settings belong to the project (game builds use them too).
    const NetworkSettings& net = project_.settings.get<NetworkSettings>();
    ImGui::TextDisabled("%s", trf("Server: {} Hz, view distance {:.0f} m", net.tickRate, net.interestRadius).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Project Settings..."))) {
        settingsPage_ = "Network";
        focusWindow("ProjectSettings");
    }

    ImGui::SeparatorText(tr("Simulated network (live)"));
    float latency = static_cast<float>(playSettings_.network.latencyMs);
    float jitter = static_cast<float>(playSettings_.network.jitterMs);
    float loss = static_cast<float>(playSettings_.network.lossPercent);
    bool changed = ui::sliderFloat(tr("Latency"), &latency, 0, 500, "%.0f ms", 0, 60000, 1.0f);
    changed |= ui::sliderFloat("Jitter", &jitter, 0, 200, "%.0f ms", 0, 10000, 1.0f);
    changed |= ui::sliderFloat(tr("Packet loss"), &loss, 0, 50, "%.1f %%", 0, 100, 0.1f);
    if (changed) {
        playSettings_.network = {.latencyMs = latency, .jitterMs = jitter, .lossPercent = loss};
        if (session_) session_->setNetworkConditions(playSettings_.network);
    }
    ui::sliderFloat(tr("Time scale"), &timeScale_, 0.1f, 4.0f, "x%.3f", 0.001f, 100.0f, 0.01f);

    if (running) {
        ImGui::SeparatorText(tr("Clients"));
        if (ImGui::Button(tr("+ add client"))) session_->addClient();
        ImGui::SameLine();
        ImGui::BeginDisabled(session_->clientCount() == 0);
        if (ImGui::Button(tr("- remove last"))) {
            inputClient_ = nullptr;  // re-assigned next frame
            for (int i = 0; i < session_->clientCount(); ++i) session_->client(i).setInput(nullptr);
            session_->removeClient(session_->clientCount() - 1);
            viewedPlayWorld_ = std::min(viewedPlayWorld_, session_->clientCount());
        }
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("C#");
    ImGui::BeginDisabled(buildState_ == 1);
    if (ImGui::Button(buildState_ == 1 ? tr("Building...") : tr("Build scripts (Ctrl+R)"))) startScriptBuild();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("automatically"), &settings_.autoBuildScripts)) saveSettings();
    ImGui::TextDisabled("%s", running ? tr("Playing: code changes reload live, component changes apply after Stop.")
                                      : tr("Changed components appear in the inspector after the build."));
    ImGui::End();
}

// ============================================================================ hierarchy

void EditorApp::drawHierarchy() {
    if (!ImGui::Begin(windowTitle("Hierarchy", "Hierarchy").c_str())) {
        ImGui::End();
        return;
    }
    if (session_) drawPlayHierarchy();
    else drawEditHierarchy();
    ImGui::End();
}

void EditorApp::drawEditHierarchy() {
    World& world = edit_.world();
    // toolbar
    if (ImGui::Button(tr("+ Create"))) ImGui::OpenPopup("create");
    if (ImGui::BeginPopup("create")) {
        Vec3 at = placementPoint();
        auto make = [&](const char* name) {
            selected_ = edit_.createEntity(name);
            world.get<Transform>(selected_)->position = at;
            inspectAsset_ = false;
        };
        if (ImGui::MenuItem(tr("Empty entity"))) make("Entity");
        if (ImGui::MenuItem(tr("3D object (cube)"))) {
            make("Object");
            world.add<Model>(selected_);
        }
        if (ImGui::MenuItem(tr("Camera"))) selected_ = createCamera();
        if (ImGui::MenuItem(tr("Server-only marker (spawner, start point, ...)"))) {
            make("Marker");
            world.add(edit_.registry().idOf(kServerOnlyName), selected_);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", tr("search (name, component, #id)"), hierarchyFilter_, sizeof(hierarchyFilter_));

    ImGui::TextDisabled("%s", trf("{}: {} entities", sceneDisplayName(), world.entityCount()).c_str());

    std::vector<EntityId> ids;
    world.forEachEntity([&](EntityId e) { ids.push_back(e); });
    std::sort(ids.begin(), ids.end());
    const std::string filter = lower(hierarchyFilter_);
    const ComponentId serverOnly = edit_.registry().idOf(kServerOnlyName);

    if (ImGui::BeginChild("entities", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        const bool focused = ImGui::IsWindowFocused();
        EntityId toDelete = kInvalidEntity, toDuplicate = kInvalidEntity;
        for (EntityId e : ids) {
            std::string label = entityLabel(world, e);
            std::string comps;
            for (ComponentId c : sortedComponents(world, e)) {
                std::string_view n = shortName(world.registry().get(c).name);
                if (n == "Name" || n == "Transform") continue;
                if (!comps.empty()) comps += ", ";
                comps += n;
            }
            if (const json* missing = edit_.missing(e))
                for (const auto& [name, v] : missing->items()) comps += (comps.empty() ? "" : ", ") + std::string(shortName(name)) + "?";
            if (!filter.empty()) {
                std::string hay = lower(label + " " + comps + " #" + std::to_string(e));
                if (hay.find(filter) == std::string::npos) continue;
            }
            ImGui::PushID(static_cast<int>(e));
            const bool isMarker = serverOnly != kInvalidComponent && world.has(serverOnly, e);
            if (isMarker) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.8f, 0.6f, 1.0f, 1));
            if (ImGui::Selectable(label.c_str(), e == selected_ && !inspectAsset_, ImGuiSelectableFlags_AllowDoubleClick)) {
                selected_ = e;
                inspectAsset_ = false;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) focusRequested_ = true;
            }
            if (isMarker) ImGui::PopStyleColor();
            // drag an entity into the content browser = make a prefab
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload("ME_ENTITY", &e, sizeof(e));
                ImGui::TextUnformatted(trf("{} -> drop on a folder to make a prefab", label).c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginPopupContextItem()) {
                selected_ = e;
                inspectAsset_ = false;
                if (ImGui::MenuItem(tr("Rename"), "F2")) renameEntityRequested_ = true;
                if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) toDuplicate = e;
                if (ImGui::MenuItem(tr("Create prefab"))) createPrefabFromEntity(e, inAssets(contentFolder_) ? contentFolder_ : project_.assetsDir() / "Prefabs");
                if (ImGui::MenuItem(tr("Show in view"), "F")) focusRequested_ = true;
                ImGui::Separator();
                if (ImGui::MenuItem(tr("Delete"), "Del")) toDelete = e;
                ImGui::EndPopup();
            }
            if (!comps.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", comps.c_str());
            }
            ImGui::PopID();
        }
        if (focused && !ImGui::GetIO().WantTextInput && selected_ != kInvalidEntity && !inspectAsset_) {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) toDelete = selected_;
            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) toDuplicate = selected_;
            if (ImGui::IsKeyPressed(ImGuiKey_F2)) renameEntityRequested_ = true;
        }
        if (ImGui::BeginPopupContextWindow("bg", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            if (ImGui::MenuItem(tr("Empty entity"))) {
                selected_ = edit_.createEntity("Entity");
                world.get<Transform>(selected_)->position = placementPoint();
                inspectAsset_ = false;
            }
            ImGui::EndPopup();
        }
        if (toDuplicate != kInvalidEntity) {
            selected_ = edit_.duplicate(toDuplicate);
            inspectAsset_ = false;
        }
        if (toDelete != kInvalidEntity) {
            edit_.destroy(toDelete);
            if (selected_ == toDelete) selected_ = kInvalidEntity;
        }
    }
    ImGui::EndChild();
    // dropping a model/prefab on the hierarchy places it in front of the camera
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) placeAsset(*static_cast<const AssetId*>(p->Data), placementPoint());
        ImGui::EndDragDropTarget();
    }
}

void EditorApp::drawPlayHierarchy() {
    if (viewedPlayWorld_ >= playWorldCount()) viewedPlayWorld_ = 0;
    if (ImGui::BeginCombo(tr("World"), playWorldName(viewedPlayWorld_).c_str())) {
        for (int i = 0; i < playWorldCount(); ++i)
            if (ImGui::Selectable(playWorldName(i).c_str(), i == viewedPlayWorld_)) viewedPlayWorld_ = i;
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", tr("search (name, component, #id)"), hierarchyFilter_, sizeof(hierarchyFilter_));

    World* world = playWorld(viewedPlayWorld_);
    if (!world) return;
    ClientHost* viewer = playClient(viewedPlayWorld_);
    const auto& reg = world->registry();

    std::vector<EntityId> ids;
    ids.reserve(world->entityCount());
    world->forEachEntity([&](EntityId e) { ids.push_back(e); });
    std::sort(ids.begin(), ids.end());

    const std::string filter = lower(hierarchyFilter_);
    std::vector<std::pair<EntityId, std::string>> rows;
    rows.reserve(ids.size());
    for (EntityId e : ids) {
        std::string label = entityLabel(*world, e);
        std::string comps;
        for (ComponentId c : sortedComponents(*world, e)) {
            std::string_view n = shortName(reg.get(c).name);
            if (n == "Name" || n == "Transform") continue;
            if (!comps.empty()) comps += ", ";
            comps += n;
        }
        std::string full = label + "   " + comps;
        if (!filter.empty() && lower(full + " #" + std::to_string(e)).find(filter) == std::string::npos) continue;
        rows.emplace_back(e, std::move(full));
    }
    ImGui::TextDisabled("%s", trf("{} / {} entities", rows.size(), ids.size()).c_str());

    if (ImGui::BeginChild("entities", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                EntityId e = rows[i].first;
                ClientId owner = world->owner(e);
                ImVec4 color = owner == kNoClient ? ImVec4(0.85f, 0.85f, 0.85f, 1)
                               : (viewer && owner == viewer->id()) ? ImVec4(0.45f, 0.95f, 0.45f, 1)
                                                                   : ImVec4(0.5f, 0.7f, 1.0f, 1);
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::PushID(static_cast<int>(e));
                if (ImGui::Selectable(rows[i].second.c_str(), e == selected_ && !inspectAsset_, ImGuiSelectableFlags_AllowDoubleClick)) {
                    selected_ = e;
                    inspectAsset_ = false;
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) focusRequested_ = true;
                }
                ImGui::PopID();
                ImGui::PopStyleColor();
            }
        }
    }
    ImGui::EndChild();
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
    if (isTransform && (f.name == "yaw" || f.name == "pitch" || f.name == "roll")) widget.kind = FieldWidget::Kind::Degrees;
    else if (isModel && f.name == "tint") widget.kind = FieldWidget::Kind::Color;
    else if (isLight && f.name.find("olor") != std::string::npos) widget.kind = FieldWidget::Kind::Color;
    else if (isLight && f.name.find("Angle") != std::string::npos) widget.kind = FieldWidget::Kind::Degrees;
    else if (isLight && f.name == "shape") {
        widget.kind = FieldWidget::Kind::Enum;
        widget.options = kAreaShapes;
    } else if (isLight && (f.name == "twoSided" || f.name == "castShadows")) widget.kind = FieldWidget::Kind::Checkbox;
    else if (isCamera && f.name == "projection") {
        widget.kind = FieldWidget::Kind::Enum;
        widget.options = kProjections;
    } else if (isCamera && f.name == "clearColor") widget.kind = FieldWidget::Kind::Color;
    else if (isCamera && f.name == "priority") widget.tooltip = "With several cameras the one with the highest priority draws.";
    else
        for (const ActivePackage& m : editorPackages_)
            if (!m.faulted && m.module && m.module->customizeField(desc, f, data, widget)) break;
    return widget;
}

bool EditorApp::drawComponentFields(const ComponentDesc& desc, uint8_t* data, const uint8_t* serverData, bool readOnly, bool showSync) {
    bool changed = false;
    if (desc.fields.empty()) {
        ImGui::TextDisabled("%s", desc.name == kServerOnlyName   ? tr("This entity exists only on the server (never sent to clients).")
                                  : desc.name == kClientOnlyName ? tr("This entity exists only on clients: each client creates its own copy (cameras, client-side effects).")
                                                                 : tr("(no fields)"));
        return false;
    }
    const bool isModel = desc.name == kModelName;
    const bool isLight = desc.name == kDirectionalLightName || desc.name == kAmbientLightName || desc.name == kPointLightName ||
                         desc.name == kSpotLightName || desc.name == kAreaLightName;
    ImGui::BeginDisabled(readOnly);
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        const FieldDesc& f = desc.fields[i];
        uint8_t* p = data + f.offset;
        const FieldWidget widget = fieldWidget(desc, f, data);
        if (widget.kind == FieldWidget::Kind::Hidden) continue;
        ImGui::PushID(static_cast<int>(i));

        if (showSync) {
            ImGui::TextColored(syncColor(f.mode), "%s", syncLetter(f.mode));
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", syncDescription(f.mode));
            ImGui::SameLine();
        }

        // Play mode, client world: highlight values that have not arrived from the server yet.
        bool differs = serverData && f.mode != SyncMode::None && std::memcmp(p, serverData + f.offset, f.size) != 0;
        if (differs && f.quantBits) {  // quantized values never match bit-for-bit; compare with tolerance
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
        if (differs) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.4f, 1));

        const char* label = f.name.c_str();
        ImGui::SetNextItemWidth(-ImGui::CalcTextSize(label).x - 12.0f);
        if (isModel && f.name == "flags" && f.kind == FieldKind::UInt && f.size == 4) {  // bits as checkboxes
            uint32_t flags;
            std::memcpy(&flags, p, 4);
            bool cast = (flags & kModelNoShadowCasting) == 0;
            if (ImGui::Checkbox(tr("Cast shadows"), &cast)) {
                flags = cast ? flags & ~uint32_t{kModelNoShadowCasting} : flags | kModelNoShadowCasting;
                std::memcpy(p, &flags, 4);
                changed = true;
            }
            if (differs) ImGui::PopStyleColor();
            ImGui::PopID();
            continue;
        }
        if (isModel && f.name == "layers" && f.kind == FieldKind::UInt && f.size == 4) {  // rendering layers: a bit mask
            uint32_t mask;
            std::memcpy(&mask, p, 4);
            if (ui::layerMask(tr("Rendering layers"), mask)) {
                std::memcpy(p, &mask, 4);
                changed = true;
            }
            if (differs) ImGui::PopStyleColor();
            ImGui::PopID();
            continue;
        }
        switch (f.kind) {
            case FieldKind::Bool: {
                bool b = *p != 0;
                if (ImGui::Checkbox(label, &b)) {
                    *p = b ? 1 : 0;
                    changed = true;
                }
                break;
            }
            case FieldKind::Int: changed |= ImGui::DragScalar(label, intType(f.size, true), p, 0.2f); break;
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
                    if (ImGui::ColorEdit4(label, rgba)) {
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
                } else if (isLight && f.name == "shadowStrength") {
                    changed |= ui::sliderFloat(label, reinterpret_cast<float*>(p), 0.0f, 1.0f, "%.2f", 0.0f, 1.0f, 0.01f);
                } else if (isLight) {  // intensity, range, sizes: never negative
                    changed |= ui::dragFloat(label, reinterpret_cast<float*>(p), 0.05f, 0.0f, FLT_MAX, "%.3f");
                } else {
                    changed |= ImGui::DragFloat(label, reinterpret_cast<float*>(p), 0.05f);
                }
                break;
            case FieldKind::Vec3: changed |= ImGui::DragFloat3(label, reinterpret_cast<float*>(p), 0.05f); break;
            case FieldKind::Asset: {
                uint64_t id;
                std::memcpy(&id, p, 8);
                std::string shown = id == 0 ? std::string(tr("(none)")) : assets_.displayName(id);
                if (const AssetInfo* info = assets_.find(id)) shown += std::string("  [") + assetTypeLabel(info->type) + "]";
                float w = ImGui::CalcItemWidth();
                if (ImGui::Button((shown + "##asset").c_str(), ImVec2(w, 0))) {
                    assetFilter_.clear();
                    ImGui::OpenPopup("pick");
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", tr("Drag a file here from the content browser, click to pick, right-click to clear."));
                if (!readOnly && ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                        std::memcpy(p, payload->Data, 8);
                        changed = true;
                    }
                    ImGui::EndDragDropTarget();
                }
                if (!readOnly && ImGui::BeginPopupContextItem("clear")) {
                    if (ImGui::MenuItem(tr("Clear"))) {
                        std::memset(p, 0, 8);
                        changed = true;
                    }
                    if (id && ImGui::MenuItem(tr("Show in content browser")))
                        if (const AssetInfo* info = assets_.find(id)) {
                            contentFolder_ = info->path.parent_path();
                            selectAsset(info->path);
                        }
                    ImGui::EndPopup();
                }
                if (ImGui::BeginPopup("pick")) {
                    char buf[64];
                    std::strncpy(buf, assetFilter_.c_str(), sizeof(buf) - 1);
                    buf[sizeof(buf) - 1] = 0;
                    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
                    if (ImGui::InputTextWithHint("##f", tr("search"), buf, sizeof(buf))) assetFilter_ = buf;
                    if (ImGui::Selectable(tr("(none)"))) {
                        std::memset(p, 0, 8);
                        changed = true;
                    }
                    std::vector<const AssetInfo*> list = assets_.all();
                    std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
                    std::string fl = lower(assetFilter_);
                    ImGui::BeginChild("list", ImVec2(420, 300));
                    for (const AssetInfo* info : list) {
                        if (info->type == AssetType::Folder) continue;
                        if (f.name == "material" && info->type != AssetType::Material && info->type != AssetType::ShaderGraph) continue;
                        if (f.name == "mesh" && info->type != AssetType::Model) continue;
                        // AnimationPlayer.clips: a model with clips, or a blend tree
                        if (f.name == "clips" && info->type != AssetType::Model && info->type != AssetType::Animation) continue;
                        if (!fl.empty() && lower(info->relative).find(fl) == std::string::npos) continue;
                        std::string row = info->relative + "  [" + assetTypeLabel(info->type) + "]";
                        if (ImGui::Selectable(row.c_str(), info->id == id)) {
                            std::memcpy(p, &info->id, 8);
                            changed = true;
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndChild();
                    ImGui::EndPopup();
                }
                ImGui::SameLine(0, 4);
                ImGui::TextUnformatted(label);
                break;
            }
            case FieldKind::String:
                changed |= ImGui::InputText(label, reinterpret_cast<char*>(p), f.size);
                break;
            default: {
                std::string hex;
                for (uint32_t b = 0; b < std::min<uint32_t>(f.size, 16); ++b) hex += std::format("{:02x} ", p[b]);
                ImGui::LabelText(label, "%s%s", hex.c_str(), f.size > 16 ? "..." : "");
                break;
            }
        }
        if (widget.tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr(widget.tooltip));
        if (differs) {
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", tr("Differs from the server: the update has not arrived yet\n(or the field is OwnerOnly and this client is not the owner)."));
        }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    return changed;
}

bool EditorApp::drawEditableComponents(World& world, EntityId e, const json* missing,
                                       const std::function<void(const std::string&)>& removeMissing) {
    bool changed = false;
    const ComponentRegistry& reg = world.registry();
    ComponentId toRemove = kInvalidComponent;
    // A ClientOnly entity never goes through the network: no "sent to clients / server only" marks.
    const ComponentId clientOnlyId = reg.idOf(kClientOnlyName);
    const bool clientOnly = clientOnlyId != kInvalidComponent && world.has(clientOnlyId, e);
    for (ComponentId c : sortedComponents(world, e)) {
        const ComponentDesc& desc = reg.get(c);
        if (desc.name == kNameName) continue;  // edited in the header
        ImGui::PushID(c);
        bool open = true;
        std::string header = std::string(shortName(desc.name)) + "##hdr";
        bool expanded = ImGui::CollapsingHeader(header.c_str(), &open, ImGuiTreeNodeFlags_DefaultOpen);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n%s", desc.name.c_str(), clientOnly ? tr("only on clients") : desc.replicated() ? tr("replicated to clients") : tr("server only"));
        if (!open) toRemove = c;
        if (expanded) {
            changed |= drawComponentFields(desc, static_cast<uint8_t*>(world.get(c, e)), nullptr, false, !clientOnly);
            forEachPackage("drawComponentExtras", [&](EditorPackage& m) { changed |= m.drawComponentExtras(world, e, desc); });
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
            bool open = true;
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.5f, 0.25f, 0.2f, 0.8f));
            bool expanded = ImGui::CollapsingHeader((std::string(shortName(name)) + "  " + tr("(missing script)") + "##m").c_str(), &open);
            ImGui::PopStyleColor();
            if (!open) removeName = name;
            if (expanded) {
                ImGui::TextWrapped("%s", trf("The C# type {} does not exist (renamed, deleted or not compiled). Its data is kept: build the scripts or remove the component.", name).c_str());
                ImGui::TextDisabled("%s", fields.dump().c_str());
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
    if (ImGui::Button(tr("Add component"), ImVec2(w, 0))) {
        assetFilter_.clear();
        ImGui::OpenPopup("add");
    }
    if (ImGui::BeginPopup("add")) {
        char buf[64];
        std::strncpy(buf, assetFilter_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint("##f", tr("search"), buf, sizeof(buf))) assetFilter_ = buf;
        std::string fl = lower(assetFilter_);
        std::vector<const ComponentDesc*> engine, game;
        for (size_t i = 0; i < reg.count(); ++i) {
            const ComponentDesc& d = reg.get(static_cast<ComponentId>(i));
            if (world.has(d.id, e)) continue;
            if (!fl.empty() && lower(d.name).find(fl) == std::string::npos) continue;
            (d.name.rfind("MultiEngine.", 0) == 0 ? engine : game).push_back(&d);
        }
        auto byName = [](const ComponentDesc* a, const ComponentDesc* b) {
            return lower(std::string(shortName(a->name))) < lower(std::string(shortName(b->name)));
        };
        std::sort(engine.begin(), engine.end(), byName);
        std::sort(game.begin(), game.end(), byName);
        auto list = [&](const char* title, const std::vector<const ComponentDesc*>& items) {
            if (items.empty()) return;
            ImGui::SeparatorText(title);
            for (const ComponentDesc* d : items) {
                if (ImGui::Selectable(std::string(shortName(d->name)).c_str())) {
                    world.add(d->id, e);
                    changed = true;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) {
                    std::string fields;
                    for (const auto& f : d->fields) fields += "\n  " + f.name + "  (" + syncLetter(f.mode) + ")";
                    ImGui::SetTooltip("%s%s%s", d->name.c_str(), d->replicated() ? tr("\nreplicated to clients") : tr("\nserver only"), fields.c_str());
                }
            }
        };
        list(tr("Game (C#)"), game);
        list(tr("Engine"), engine);
        if (game.empty() && engine.empty()) ImGui::TextDisabled("%s", tr("nothing found"));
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
    if (inspectAsset_ && !selectedAsset_.empty()) drawAssetInspector();
    else if (session_) drawPlayEntityInspector();
    else if (selected_ != kInvalidEntity && edit_.world().alive(selected_)) drawEditEntityInspector(selected_);
    else ImGui::TextDisabled("%s", tr("Select an entity in the hierarchy or the view, or a file in the content browser."));
    ImGui::End();
}

void EditorApp::drawEditEntityInspector(EntityId e) {
    World& world = edit_.world();
    // Name (an editor-only component: never sent to clients)
    Name* name = world.get<Name>(e);
    char buffer[sizeof(Name::text)] = {};
    if (name) std::memcpy(buffer, name->text, sizeof(buffer));
    if (renameEntityRequested_) {
        ImGui::SetKeyboardFocusHere();
        renameEntityRequested_ = false;
    }
    ImGui::SetNextItemWidth(-90);
    if (ImGui::InputTextWithHint("##name", tr("name"), buffer, sizeof(buffer))) {
        if (!name) name = world.add<Name>(e);
        std::memcpy(name->text, buffer, sizeof(buffer));
        edit_.markChanged();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("#%u", e);
    ImGui::Separator();

    // A camera on a server entity would never reach the players: cameras are client-side.
    const ComponentId cameraId = edit_.registry().idOf(kCameraName), clientOnlyId = edit_.registry().idOf(kClientOnlyName);
    if (cameraId != kInvalidComponent && clientOnlyId != kInvalidComponent && world.has(cameraId, e) && !world.has(clientOnlyId, e)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.3f, 1.0f));
        ImGui::TextWrapped("%s", tr("Cameras are client-side: without ClientOnly this entity is created on the server and the players never get its camera."));
        ImGui::PopStyleColor();
        if (ImGui::SmallButton(tr("Add ClientOnly"))) {
            world.add(clientOnlyId, e);
            edit_.markChanged();
        }
        ImGui::Separator();
    }

    bool changed = drawEditableComponents(world, e, edit_.missing(e), [this, e](const std::string& n) { edit_.removeMissing(e, n); });
    if (changed) edit_.markChanged();
}

void EditorApp::drawPlayEntityInspector() {
    World* world = playWorld(viewedPlayWorld_);
    if (!world || selected_ == kInvalidEntity) {
        ImGui::TextDisabled("%s", tr("Select an entity in the hierarchy or click it in the view."));
        return;
    }
    if (!world->alive(selected_)) {
        ImGui::Text("%s", trf("Entity #{}", selected_).c_str());
        ImGui::TextDisabled("%s", trf("does not exist in: {}", playWorldName(viewedPlayWorld_)).c_str());
        if (viewedPlayWorld_ > 0) ImGui::TextWrapped("%s", tr("This client does not see it (out of view range, server-only, or not arrived yet)."));
        return;
    }
    const bool isServer = viewedPlayWorld_ == 0;
    ClientId owner = world->owner(selected_);
    ImGui::Text("%s", entityLabel(*world, selected_).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("#%u  %s", selected_, playWorldName(viewedPlayWorld_).c_str());
    if (owner != kNoClient) ImGui::TextColored(ImVec4(0.5f, 0.7f, 1.0f, 1), "%s", trf("owner: player {}", owner).c_str());
    if (isServer) {
        int visibleOn = 0;
        for (int c = 0; c < session_->clientCount(); ++c)
            if (session_->server().knows(session_->client(c).id(), selected_)) ++visibleOn;
        ImGui::TextDisabled("%s", trf("visible on {} of {} clients", visibleOn, session_->clientCount()).c_str());
    }
    const bool local = !isServer && selected_ >= kFirstLocalEntity;  // ClientOnly from the scene, or made by client code
    ImGui::TextDisabled("%s", isServer ? tr("Server: changes to [Sync] fields are sent to clients. Play mode changes are not saved.")
                              : local  ? tr("This client's own entity (ClientOnly, or created by client code): changes stay on this client.")
                                       : tr("Client: read only (state from the server)."));
    ImGui::Separator();

    World* server = isServer || local ? nullptr : playWorld(0);
    for (ComponentId c : sortedComponents(*world, selected_)) {
        const ComponentDesc& desc = world->registry().get(c);
        ImGui::PushID(c);
        if (ImGui::CollapsingHeader((std::string(shortName(desc.name)) + "##h").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            const uint8_t* serverData = server && server->alive(selected_) ? static_cast<const uint8_t*>(server->get(c, selected_)) : nullptr;
            drawComponentFields(desc, static_cast<uint8_t*>(world->get(c, selected_)), serverData, !isServer && !local, !local);
        }
        ImGui::PopID();
    }
}

void EditorApp::drawPrefabInspector() {
    if (!prefabWorld_ || prefabEntity_ == kInvalidEntity) {
        ImGui::TextDisabled("%s", tr("Cannot read this prefab."));
        return;
    }
    Name* name = prefabWorld_->get<Name>(prefabEntity_);
    char buffer[sizeof(Name::text)] = {};
    if (name) std::memcpy(buffer, name->text, sizeof(buffer));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##name", tr("name"), buffer, sizeof(buffer))) {
        if (!name) name = prefabWorld_->add<Name>(prefabEntity_);
        std::memcpy(name->text, buffer, sizeof(buffer));
        prefabChanged_ = true;
    }
    ImGui::TextDisabled("%s", tr("Changes are saved to the prefab file. Spawners and World.Instantiate use the new values; entities already placed in scenes are copies and stay as they are."));
    ImGui::Separator();
    json* missing = prefabMissing_.empty() ? nullptr : &prefabMissing_;
    if (drawEditableComponents(*prefabWorld_, prefabEntity_, missing, [this](const std::string& n) { prefabMissing_.erase(n); }))
        prefabChanged_ = true;
}

void EditorApp::drawAssetInspector() {
    const fs::path& path = selectedAsset_;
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
                ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("No importer for models: enable \"Model import (assimp)\" in the Package Manager."));
            render::MeshHandle mesh = scene_->meshFor(info->id);
            Vec3 mn, mx;
            scene_->meshBounds(mesh, mn, mx);
            if (mesh == 0) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", tr("Not imported (see the console). A cube is shown instead."));
            else ImGui::TextDisabled("%s", trf("Size: {:.2f} x {:.2f} x {:.2f}", mx.x - mn.x, mx.y - mn.y, mx.z - mn.z).c_str());
            ImGui::SeparatorText(tr("Use"));
            ImGui::BeginDisabled(session_ != nullptr);
            if (ImGui::Button(tr("Place in scene"))) placeAsset(info->id, placementPoint());
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(tr("Create prefab"))) createPrefabFromModel(info->id, project_.assetsDir() / "Prefabs");
            ImGui::TextDisabled("%s", tr("Tip: drag the model into the view to place it."));
            break;
        }
        case AssetType::Material:
        case AssetType::Texture:
        case AssetType::ShaderGraph: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Enable \"Shader Graph\" in the Package Manager to edit this file."));
            break;
        }
        case AssetType::Animation: {
            bool drawn = false;
            if (info) forEachPackage("drawAssetInspector", [&](EditorPackage& m) { drawn = drawn || m.drawAssetInspector(*info); });
            if (!drawn) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Enable \"Animation\" in the Package Manager to edit this file."));
            break;
        }
        case AssetType::Prefab:
            if (info) {
                ImGui::BeginDisabled(session_ != nullptr);
                if (ImGui::Button(tr("Place in scene"))) placeAsset(info->id, placementPoint());
                ImGui::EndDisabled();
                ImGui::Spacing();
            }
            drawPrefabInspector();
            break;
        case AssetType::Scene: {
            const bool current = edit_.file() == path;
            const bool startup = project_.startupScene == pathToUtf8(path.lexically_relative(project_.root).generic_u8string());
            if (current) ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.45f, 1), "%s", tr("This scene is open."));
            if (startup) ImGui::TextDisabled("%s", tr("Startup scene of the project."));
            ImGui::BeginDisabled(current || session_);
            if (ImGui::Button(tr("Open"))) openPath(path);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(startup);
            if (ImGui::Button(tr("Set as startup scene"))) {
                project_.startupScene = pathToUtf8(path.lexically_relative(project_.root).generic_u8string());
                std::string error;
                if (!project_.save(&error)) logError("{}", error);
            }
            ImGui::EndDisabled();
            break;
        }
        case AssetType::Folder:
            if (ImGui::Button(tr("Open"))) contentFolder_ = path;
            break;
        default: {
            if (ImGui::Button(tr("Open"))) openPath(path);
            ImGui::SameLine();
            if (ImGui::Button(tr("Show in folder"))) revealInFileManager(path);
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
    if (!session_) {
        ImGui::TextDisabled("%s", tr("Statistics appear in play mode."));
        ImGui::End();
        return;
    }
    const auto& s = session_->server().stats();
    float lastR = reliableKBs_[(statsOffset_ + kHistory - 1) % kHistory];
    float lastU = unreliableKBs_[(statsOffset_ + kHistory - 1) % kHistory];
    ImGui::TextUnformatted(trf("Server: tick {}  |  sent: {:.1f} kB/s reliable, {:.1f} kB/s unreliable  |  snapshots cut by budget: {}",
                               session_->server().currentTick(), lastR, lastU, s.snapshotsTruncated)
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
        for (int c = 0; c < session_->clientCount(); ++c) {
            ClientHost& client = session_->client(c);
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
    if (ImGui::Button(tr("Clear"))) LogBuffer::instance().clear();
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
            ImVec4 color = line.level == LogLevel::Error  ? ImVec4(1.0f, 0.45f, 0.4f, 1)
                           : line.level == LogLevel::Warn ? ImVec4(1.0f, 0.8f, 0.35f, 1)
                           : line.level == LogLevel::Debug ? ImVec4(0.6f, 0.6f, 0.6f, 1)
                                                           : ImVec4(0.9f, 0.9f, 0.9f, 1);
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
