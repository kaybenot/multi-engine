// The Inspector of a prefab instance: which prefab it comes from and what it changed (revert, apply to the prefab, unpack).
// What happens then is PrefabService's (PrefabEditing.cpp).
#include <algorithm>
#include <string>
#include <vector>

#include <imgui.h>

#include "EditScene.h"
#include "EditorHelpers.h"
#include "InspectorPanel.h"
#include "PrefabService.h"
#include "SceneService.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/world/Builtins.h"

namespace me::editor {
using nlohmann::json;
using ui::Icon;

namespace {

std::string entityName(const json& entity) {
    if (entity.contains("components") && entity["components"].contains(kNameName) && entity["components"][kNameName].is_object())
        if (std::string text = entity["components"][kNameName].value("text", std::string()); !text.empty()) return text;
    return "#" + std::to_string(entity.value("id", kInvalidEntity));
}

// "MultiEngine.Transform.scale" -> "Transform.scale"
std::string shortPath(const std::string& path) {
    const size_t dot = path.rfind('.');
    const size_t start = dot == std::string::npos || dot == 0 ? std::string::npos : path.rfind('.', dot - 1);
    return start == std::string::npos ? path : path.substr(start + 1);
}

}  // namespace

void InspectorPanel::drawPrefabInstanceBar(EntityId e) {
    const EditScene& edit = context_.scenes.scene();
    const auto link = edit.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    const AssetInfo* info = context_.editor.assets().find(link->asset);
    const bool root = link->instance == e;
    if (listsRevision_ != edit.revision() || listsPrefabs_ != prefabs_.revision() || listsEntity_ != e) {
        lists_ = json::array();
        const json all = edit.save();
        for (const json& entity : all["entities"])
            if (const auto l = scene::readPrefabLink(entity); l && l->instance == link->instance && l->asset == link->asset) lists_.push_back(entity);
        listsRevision_ = edit.revision();
        listsPrefabs_ = prefabs_.revision();
        listsEntity_ = e;
    }
    size_t overrides = 0;
    for (const json& entity : lists_)
        if (const auto l = scene::readPrefabLink(entity))
            overrides += l->overrides.size() + l->added.size() + l->removed.size() + (l->instance == entity.value("id", kInvalidEntity) ? l->removedParts.size() : 0);

    const std::string name = info ? pathToUtf8(info->path.stem()) : AssetDatabase::idToString(link->asset);
    ImGui::PushID("prefabInstance");
    ui::icon(Icon::Prefab, ui::assetColor(5));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (root) ImGui::TextUnformatted(trf("Prefab instance: {}", name).c_str());
    else ImGui::TextUnformatted(trf("Part of the prefab instance: {} (root #{})", name, link->instance).c_str());
    if (!info) {
        ImGui::SameLine();
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("(the prefab file is missing: the instance stays as it is)"));
    }
    std::function<void()> action;  // done after drawing (it reloads the scene)
    if (info) {
        if (ui::smallButton(tr("Select"), tr("Show the prefab in the inspector"))) action = [this, path = info->path] { context_.editor.selectFile(path); };
        ImGui::SameLine();
        if (ui::smallButton(tr("Open"), tr("Edit the prefab in the Scene view (its parts, prefabs nested in it)")))
            action = [this, path = info->path] { host_.openPrefab(path); };
        ImGui::SameLine();
    }
    if (ui::smallButton(trf("Overrides ({})", overrides).c_str(), tr("What this instance changed: revert it, or apply it to the prefab (every instance gets it)")))
        ImGui::OpenPopup("overrides");
    ImGui::SameLine();
    if (ui::smallButton(tr("Unpack"), tr("Plain entities that no longer follow the prefab"))) action = [this, e] { prefabs_.unpack(e); };

    if (ImGui::BeginPopup("overrides")) {
        if (overrides == 0) ImGui::TextDisabled("%s", tr("No overrides: this instance is the prefab (only where it stands is its own)."));
        for (const json& entity : lists_) {
            const auto l = scene::readPrefabLink(entity);
            if (!l) continue;
            const EntityId id = entity.value("id", kInvalidEntity);
            const bool isRoot = l->instance == id;
            if (l->overrides.empty() && l->added.empty() && l->removed.empty() && (!isRoot || l->removedParts.empty())) continue;
            ImGui::PushID(static_cast<int>(id));
            ImGui::SeparatorText(entityName(entity).c_str());
            auto row = [&](const std::string& label, const std::string& component, const std::string& field, int kind) {
                // kind: 0 field, 1 added component, 2 removed component, 3 removed part
                ImGui::PushID(label.c_str());
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(label.c_str());
                ImGui::SameLine();
                if (ui::smallButton(tr("Revert"))) {
                    action = [this, id, component, field, kind, part = field] {
                        prefabs_.editOverrides(id, kind == 3, [&](scene::PrefabLink& link, bool linkRoot) {
                            auto drop = [](std::vector<std::string>& list, const std::string& s) { list.erase(std::remove(list.begin(), list.end(), s), list.end()); };
                            if (kind == 0) drop(link.overrides, component + "." + field);
                            else if (kind == 1) drop(link.added, component);
                            else if (kind == 2) drop(link.removed, component);
                            else if (linkRoot) {
                                const EntityId gone = static_cast<EntityId>(std::stoul(part));
                                link.removedParts.erase(std::remove(link.removedParts.begin(), link.removedParts.end(), gone), link.removedParts.end());
                            }
                        });
                    };
                }
                if (kind != 3) {
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!PrefabService::appliable(component, field) || (kind == 1 && component == kAttachmentName));
                    if (ui::smallButton(tr("Apply"))) action = [this, id, component, field, kind] { prefabs_.applyOverrides(id, component, field, kind == 2); };
                    ImGui::EndDisabled();
                }
                ImGui::PopID();
            };
            for (const std::string& path : l->overrides) {
                std::string c, f;
                if (PrefabService::splitPath(path, c, f)) row(shortPath(path), c, f, 0);
            }
            for (const std::string& c : l->added) row("+ " + std::string(componentShortName(c)), c, {}, 1);
            for (const std::string& c : l->removed) row("- " + std::string(componentShortName(c)), c, {}, 2);
            if (isRoot)
                for (EntityId part : l->removedParts) row(trf("- part #{} (deleted here)", part), {}, std::to_string(part), 3);
            ImGui::PopID();
        }
        if (overrides) {
            ImGui::Separator();
            if (ui::button(tr("Revert all"), Icon::Refresh))
                action = [this, e] {
                    prefabs_.editOverrides(e, true, [](scene::PrefabLink& link, bool) {
                        link.overrides.clear();
                        link.added.clear();
                        link.removed.clear();
                        link.removedParts.clear();
                    });
                };
            ImGui::SameLine();
            if (ui::button(tr("Apply all"), Icon::Check, tr("Write every override into the prefab file: all its instances get them")))
                action = [this, e] { prefabs_.applyOverrides(e, {}, {}, false, true); };
        }
        if (action) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::Spacing();
    if (action) action();
}

}  // namespace me::editor
