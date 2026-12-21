// Prefab instances and nested prefabs in the editor (docs/design/nested-prefabs.md).
//
// The scene keeps an instance's entities in full, with a link to the prefab next to their folder (EntityMeta::link,
// me/assets/PrefabInstances.h). EditScene::save() works out what each instance overrides; here the editor:
//   - follows prefab changes: a prefab saved in the inspector or in the Scene view, or changed on disk, updates the
//     open scene and every scene, cell and prefab file with instances of it (nested prefabs first);
//   - shows an instance in the inspector: which prefab, its overrides, revert / apply / unpack;
//   - opens a prefab in the Scene view, where other prefabs can be placed into it (nesting).
#include <algorithm>
#include <fstream>
#include <iterator>

#include "EditorApp.h"
#include "EditorHelpers.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Platform.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;
using ui::Icon;

namespace {

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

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

bool splitPath(const std::string& path, std::string& component, std::string& field) {
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos || dot == 0) return false;
    component = path.substr(0, dot);
    field = path.substr(dot + 1);
    return true;
}

// What cannot be written into a prefab: links between the scene's entities.
bool appliable(const std::string& component, const std::string& field) { return component != kAttachmentName || (!field.empty() && field != "parent"); }

}  // namespace

void EditorApp::normalizePrefab(json& prefab) const {
    if (!prefab.contains("entities") || !prefab["entities"].is_array()) return;
    ComponentRegistry& reg = edit_.registry();
    World temp(reg);
    for (json& entity : prefab["entities"]) {
        if (!entity.is_object() || !entity.contains("components") || !entity["components"].is_object()) continue;
        json known = json{{"components", json::object()}};
        json unknown = json::object();
        for (const auto& [name, fields] : entity["components"].items()) (reg.find(name) ? known["components"][name] : unknown[name]) = fields;
        const EntityId x = scene::loadEntity(temp, known);
        if (x == kInvalidEntity) continue;
        json components = scene::saveEntity(temp, x)["components"];
        temp.destroy(x);
        for (const auto& [name, fields] : unknown.items()) components[name] = fields;  // a missing script's data, as written
        entity["components"] = std::move(components);
    }
}

// ============================================================================ following prefab changes

int EditorApp::updatePrefabInstanceFiles(std::vector<AssetId>& changed, bool all) {
    if (!projectOpen_) return 0;
    std::vector<fs::path> prefabFiles, sceneFiles, cellFiles;
    std::error_code ec;
    const fs::path open = edit_.file();
    for (auto it = fs::recursive_directory_iterator(project_.assetsDir(), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path& file = it->path();
        if (file == open || (edit_.editingCells() && file.parent_path() == open)) continue;  // the open scene follows in memory
        const fs::path ext = file.extension();
        if (ext == ".prefab") prefabFiles.push_back(file);
        else if (ext == ".scene") sceneFiles.push_back(file);
        else if (ext == ".cell") cellFiles.push_back(file);
    }
    auto mentions = [&](const fs::path& file) {
        if (all) return true;
        const std::string text = readText(file);
        return std::any_of(changed.begin(), changed.end(), [&](AssetId id) { return text.find(AssetDatabase::idToString(id)) != std::string::npos; });
    };
    auto sync = [&](const fs::path& file, bool partial) {
        std::string error;
        const scene::PrefabSyncResult r = scene::syncPrefabInstancesInFile(file, prefabs_, {.partial = partial}, &error);
        if (!error.empty()) logWarn("prefabs: {}", error);
        for (const std::string& w : r.warnings) logWarn("prefabs: {}: {}", pathToUtf8(file.filename()), w);
        return r.changed;
    };
    int written = 0;
    // prefabs that nest the changed ones, then the prefabs that nest those (one level per round)
    for (int round = 0; round < 16; ++round) {  // (deeper nesting than that is not followed in one go)
        bool more = false;
        for (const fs::path& file : prefabFiles) {
            if (!mentions(file) || !sync(file, false)) continue;
            ++written;
            more = true;
            if (const AssetInfo* info = assets_.findByPath(file)) {
                prefabs_.forget(info->id);
                if (std::find(changed.begin(), changed.end(), info->id) == changed.end()) changed.push_back(info->id);
            }
        }
        if (!more || all) break;
    }
    for (const fs::path& file : sceneFiles)
        if (mentions(file) && sync(file, false)) ++written;
    // one cell of a streaming map at a time: parts of an instance may lie in other cells, so a part the prefab gained
    // appears when the map is opened in the editor
    for (const fs::path& file : cellFiles)
        if (mentions(file) && sync(file, true)) ++written;
    return written;
}

void EditorApp::prefabsChanged(const std::vector<AssetId>& changed) {
    if (changed.empty()) return;
    if (!projectOpen_) {
        for (AssetId id : changed) prefabs_.forget(id);
        return;
    }
    json before = edit_.save();  // what the open scene's instances override, against the prefabs it followed so far
    const bool wasDirty = edit_.dirty();
    for (AssetId id : changed) prefabs_.forget(id);
    std::vector<AssetId> all = changed;
    const int files = updatePrefabInstanceFiles(all, false);
    const scene::PrefabSyncResult r = edit_.syncPrefabInstances(std::move(before));
    if (r.changed) {
        logInfo("{}", trf("Prefab instances in the open scene updated: {} entities changed, {} added, {} removed", r.updated, r.created, r.deleted));
        selection_.dropDead(edit_.world());
        if (!wasDirty) scenes_.save();  // it had no other changes: the file follows too
    }
    if (files) logInfo("{}", trf("Prefab instances updated in {} file(s)", files));
    prefabListsRevision_ = ~0ull;
}

void EditorApp::updateAllPrefabInstances() {
    if (!projectOpen_ || play_.running()) return;
    json before = edit_.save();
    const bool wasDirty = edit_.dirty();
    prefabs_.forgetAll();
    std::vector<AssetId> none;
    const int files = updatePrefabInstanceFiles(none, true);
    const scene::PrefabSyncResult r = edit_.syncPrefabInstances(std::move(before));
    if (r.changed) {
        selection_.dropDead(edit_.world());
        if (!wasDirty) scenes_.save();
    }
    logInfo("{}", trf("Prefab instances updated in {} file(s){}", files, r.changed ? tr(" and in the open scene") : ""));
}

void EditorApp::checkPrefabFiles(float dt) {
    if (!projectOpen_ || play_.running() || loadTask_) return;
    prefabCheckTimer_ += dt;
    if (prefabCheckTimer_ < 1.5f) return;
    prefabCheckTimer_ = 0;
    const std::vector<AssetId> changed = prefabs_.changedOnDisk();  // edited by hand, by an AI assistant, by git
    if (!changed.empty()) prefabsChanged(changed);
}

// ============================================================================ instances in the inspector

const json* EditorApp::prefabEntityOf(EntityId e) {
    const auto link = edit_.meta(e).prefabLink();
    if (!link || !link->linked()) return nullptr;
    const json* prefab = prefabs_.get(link->asset);
    if (!prefab || !prefab->contains("entities")) return nullptr;
    for (const json& entity : (*prefab)["entities"])
        if (entity.value("id", kInvalidEntity) == link->source) return &entity;
    return nullptr;
}

void EditorApp::editPrefabLinks(EntityId e, bool wholeInstance, const std::function<void(scene::PrefabLink&, bool)>& edit) {
    const auto link = edit_.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    json all = edit_.save();
    for (json& entity : all["entities"]) {
        auto l = scene::readPrefabLink(entity);
        const EntityId id = entity.value("id", kInvalidEntity);
        if (!l || l->instance != link->instance || l->asset != link->asset || (!wholeInstance && id != e)) continue;
        edit(*l, id == l->instance);
        scene::writePrefabLink(entity, *l);
    }
    edit_.syncPrefabInstances(std::move(all), {link->asset}, tr("Revert Prefab Override"));
    selection_.dropDead(edit_.world());
}

bool EditorApp::applyToPrefab(EntityId e, const std::string& component, const std::string& field, bool remove, bool wholeInstance) {
    const auto link = edit_.meta(e).prefabLink();
    if (!link || !link->linked()) return false;
    const AssetInfo* info = assets_.find(link->asset);
    json file;
    std::string error;
    if (!info || !scene::readJson(info->path, file, &error)) {
        logError("{}", error.empty() ? trf("Prefab {} not found", AssetDatabase::idToString(link->asset)) : error);
        return false;
    }
    const json all = edit_.save();
    int applied = 0, failed = 0;
    auto count = [&](bool ok) { ok ? ++applied : ++failed; };
    for (const json& entity : all["entities"]) {
        const auto l = scene::readPrefabLink(entity);
        const EntityId id = entity.value("id", kInvalidEntity);
        if (!l || l->instance != link->instance || l->asset != link->asset || (!wholeInstance && id != e)) continue;
        const json& components = entity["components"];
        if (wholeInstance && component.empty()) {
            for (const std::string& path : l->overrides) {
                std::string c, f;
                if (splitPath(path, c, f) && appliable(c, f) && components.contains(c) && components[c].contains(f))
                    count(scene::setPrefabFieldValue(file, l->source, c, f, components[c][f]));
            }
            for (const std::string& c : l->added)
                if (appliable(c, {})) count(scene::setPrefabComponent(file, l->source, c, components[c]));
            for (const std::string& c : l->removed) count(scene::removePrefabComponent(file, l->source, c));
        } else if (!field.empty()) {
            if (components.contains(component) && components[component].contains(field))
                count(scene::setPrefabFieldValue(file, l->source, component, field, components[component][field]));
        } else if (remove) {
            count(scene::removePrefabComponent(file, l->source, component));
        } else if (components.contains(component)) {
            count(scene::setPrefabComponent(file, l->source, component, components[component]));
        }
    }
    if (failed) logWarn("{}", trf("{} override(s) could not be applied: the prefab file is older than the prefabs it nests (open and save it first).", failed));
    if (!applied) return false;
    if (!scene::writeJson(info->path, file, &error)) {
        logError("{}", error);
        return false;
    }
    logInfo("{}", trf("Applied to prefab {}: {} change(s)", pathToUtf8(info->path.filename()), applied));
    if (prefabFile_ == info->path) loadPrefabForEditing(prefabFile_);
    prefabsChanged({link->asset});
    return true;
}

void EditorApp::unpackPrefab(EntityId e) {
    const auto link = edit_.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    json all = edit_.save();
    scene::unpackPrefabInstance(all, link->instance);
    edit_.load(all);
    edit_.markChanged(tr("Unpack Prefab"));
}

void EditorApp::openPrefab(const fs::path& file) {
    if (play_.running()) stopPlay();
    savePrefabIfChanged();
    scenes_.runOrAskToSave([this, file] {
        if (scenes_.open(file)) logInfo("{}", tr("Editing the prefab in the Scene view: place parts and other prefabs, then save (Ctrl+S) to update its instances."));
    });
}

void EditorApp::drawPrefabInstanceBar(EntityId e) {
    const auto link = edit_.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    const AssetInfo* info = assets_.find(link->asset);
    const bool root = link->instance == e;
    if (prefabListsRevision_ != edit_.revision() || prefabListsEntity_ != e) {
        prefabLists_ = json::array();
        const json all = edit_.save();
        for (const json& entity : all["entities"])
            if (const auto l = scene::readPrefabLink(entity); l && l->instance == link->instance && l->asset == link->asset) prefabLists_.push_back(entity);
        prefabListsRevision_ = edit_.revision();
        prefabListsEntity_ = e;
    }
    size_t overrides = 0;
    for (const json& entity : prefabLists_)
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
        if (ui::smallButton(tr("Select"), tr("Show the prefab in the inspector"))) action = [this, path = info->path] { selectAsset(path); };
        ImGui::SameLine();
        if (ui::smallButton(tr("Open"), tr("Edit the prefab in the Scene view (its parts, prefabs nested in it)")))
            action = [this, path = info->path] { openPrefab(path); };
        ImGui::SameLine();
    }
    if (ui::smallButton(trf("Overrides ({})", overrides).c_str(), tr("What this instance changed: revert it, or apply it to the prefab (every instance gets it)")))
        ImGui::OpenPopup("overrides");
    ImGui::SameLine();
    if (ui::smallButton(tr("Unpack"), tr("Plain entities that no longer follow the prefab"))) action = [this, e] { unpackPrefab(e); };

    if (ImGui::BeginPopup("overrides")) {
        if (overrides == 0) ImGui::TextDisabled("%s", tr("No overrides: this instance is the prefab (only where it stands is its own)."));
        for (const json& entity : prefabLists_) {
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
                        editPrefabLinks(id, kind == 3, [&](scene::PrefabLink& link, bool linkRoot) {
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
                    ImGui::BeginDisabled(!appliable(component, field) || (kind == 1 && component == kAttachmentName));
                    if (ui::smallButton(tr("Apply"))) action = [this, id, component, field, kind] { applyToPrefab(id, component, field, kind == 2); };
                    ImGui::EndDisabled();
                }
                ImGui::PopID();
            };
            for (const std::string& path : l->overrides) {
                std::string c, f;
                if (splitPath(path, c, f)) row(shortPath(path), c, f, 0);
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
                    editPrefabLinks(e, true, [](scene::PrefabLink& link, bool) {
                        link.overrides.clear();
                        link.added.clear();
                        link.removed.clear();
                        link.removedParts.clear();
                    });
                };
            ImGui::SameLine();
            if (ui::button(tr("Apply all"), Icon::Check, tr("Write every override into the prefab file: all its instances get them")))
                action = [this, e] { applyToPrefab(e, {}, {}, false, true); };
        }
        if (action) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::Spacing();
    if (action) action();
}

}  // namespace me::editor
