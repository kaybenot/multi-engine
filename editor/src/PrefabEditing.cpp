// Prefab instances and nested prefabs in the editor (docs/design/nested-prefabs.md).
//
// The scene keeps an instance's entities in full, with a link to the prefab next to their folder (EntityMeta::link,
// me/assets/PrefabInstances.h). EditScene::save() works out what each instance overrides; here the editor:
//   - follows prefab changes: a prefab saved in the inspector or in the Scene view, or changed on disk, updates the
//     open scene and every scene, cell and prefab file with instances of it (nested prefabs first);
//   - reverts an instance's overrides, writes them into the prefab, or unpacks it. The Inspector shows them
//     (InspectorPrefab.cpp). A prefab opened in the Scene view gets other prefabs placed into it (nesting).
#include <algorithm>
#include <fstream>
#include <iterator>

#include "EditScene.h"
#include "PlayService.h"
#include "PrefabService.h"
#include "SceneService.h"
#include "SelectionService.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/Project.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

PrefabService::PrefabService(EditorContext& editor, SceneService& scenes, SelectionService& selection, PlayService& play)
    : editor_(editor),
      scenes_(scenes),
      selection_(selection),
      play_(play),
      library_(
          [this](AssetId id) {
              const AssetInfo* info = editor_.assets().find(id);
              return info && info->type == AssetType::Prefab ? info->path : fs::path();
          },
          [this](json& prefab) { normalize(prefab); }) {}

bool PrefabService::splitPath(const std::string& path, std::string& component, std::string& field) {
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos || dot == 0) return false;
    component = path.substr(0, dot);
    field = path.substr(dot + 1);
    return true;
}

bool PrefabService::appliable(const std::string& component, const std::string& field) {
    return component != kAttachmentName || (!field.empty() && field != "parent");
}

void PrefabService::normalize(json& prefab) const {
    if (!prefab.contains("entities") || !prefab["entities"].is_array()) return;
    ComponentRegistry& reg = scenes_.scene().registry();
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

int PrefabService::updateFiles(std::vector<AssetId>& changed, bool all) {
    EditScene& edit = scenes_.scene();
    if (!project()) return 0;
    std::vector<fs::path> prefabFiles, sceneFiles, cellFiles;
    std::error_code ec;
    const fs::path open = edit.file();
    for (auto it = fs::recursive_directory_iterator(project()->assetsDir(), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path& file = it->path();
        if (file == open || (edit.editingCells() && file.parent_path() == open)) continue;  // the open scene follows in memory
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
        const scene::PrefabSyncResult r = scene::syncPrefabInstancesInFile(file, library_, {.partial = partial}, &error);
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
            if (const AssetInfo* info = editor_.assets().findByPath(file)) {
                library_.forget(info->id);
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

void PrefabService::changed(const std::vector<AssetId>& prefabs) {
    EditScene& edit = scenes_.scene();
    if (prefabs.empty()) return;
    if (!project()) {
        for (AssetId id : prefabs) library_.forget(id);
        return;
    }
    json before = edit.save();  // what the open scene's instances override, against the prefabs it followed so far
    const bool wasDirty = edit.dirty();
    for (AssetId id : prefabs) library_.forget(id);
    std::vector<AssetId> all = prefabs;
    const int files = updateFiles(all, false);
    const scene::PrefabSyncResult r = edit.syncPrefabInstances(std::move(before));
    if (r.changed) {
        logInfo("{}", trf("Prefab instances in the open scene updated: {} entities changed, {} added, {} removed", r.updated, r.created, r.deleted));
        selection_.dropDead(edit.world());
        if (!wasDirty) scenes_.save();  // it had no other changes: the file follows too
    }
    if (files) logInfo("{}", trf("Prefab instances updated in {} file(s)", files));
    ++revision_;
}

void PrefabService::updateAll() {
    EditScene& edit = scenes_.scene();
    if (!project() || play_.running()) return;
    json before = edit.save();
    const bool wasDirty = edit.dirty();
    library_.forgetAll();
    std::vector<AssetId> none;
    const int files = updateFiles(none, true);
    const scene::PrefabSyncResult r = edit.syncPrefabInstances(std::move(before));
    if (r.changed) {
        selection_.dropDead(edit.world());
        if (!wasDirty) scenes_.save();
    }
    logInfo("{}", trf("Prefab instances updated in {} file(s){}", files, r.changed ? tr(" and in the open scene") : ""));
}

void PrefabService::checkFiles(float dt) {
    if (!project() || play_.running()) return;
    checkTimer_ += dt;
    if (checkTimer_ < 1.5f) return;
    checkTimer_ = 0;
    const std::vector<AssetId> files = library_.changedOnDisk();  // edited by hand, by an AI assistant, by git
    if (!files.empty()) changed(files);
}

// ============================================================================ an instance and its prefab

const json* PrefabService::sourceOf(EntityId e) {
    const auto link = scenes_.scene().meta(e).prefabLink();
    if (!link || !link->linked()) return nullptr;
    const json* prefab = library_.get(link->asset);
    if (!prefab || !prefab->contains("entities")) return nullptr;
    for (const json& entity : (*prefab)["entities"])
        if (entity.value("id", kInvalidEntity) == link->source) return &entity;
    return nullptr;
}

void PrefabService::editOverrides(EntityId e, bool wholeInstance, const std::function<void(scene::PrefabLink&, bool)>& change) {
    EditScene& edit = scenes_.scene();
    const auto link = edit.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    json all = edit.save();
    for (json& entity : all["entities"]) {
        auto l = scene::readPrefabLink(entity);
        const EntityId id = entity.value("id", kInvalidEntity);
        if (!l || l->instance != link->instance || l->asset != link->asset || (!wholeInstance && id != e)) continue;
        change(*l, id == l->instance);
        scene::writePrefabLink(entity, *l);
    }
    edit.syncPrefabInstances(std::move(all), {link->asset}, tr("Revert Prefab Override"));
    selection_.dropDead(edit.world());
}

bool PrefabService::applyOverrides(EntityId e, const std::string& component, const std::string& field, bool remove, bool wholeInstance) {
    EditScene& edit = scenes_.scene();
    const auto link = edit.meta(e).prefabLink();
    if (!link || !link->linked()) return false;
    const AssetInfo* info = editor_.assets().find(link->asset);
    json file;
    std::string error;
    if (!info || !scene::readJson(info->path, file, &error)) {
        logError("{}", error.empty() ? trf("Prefab {} not found", AssetDatabase::idToString(link->asset)) : error);
        return false;
    }
    const json all = edit.save();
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
    host_.fileWritten(info->path);
    changed({link->asset});
    return true;
}

void PrefabService::unpack(EntityId e) {
    EditScene& edit = scenes_.scene();
    const auto link = edit.meta(e).prefabLink();
    if (!link || !link->linked()) return;
    json all = edit.save();
    scene::unpackPrefabInstance(all, link->instance);
    edit.load(all);
    edit.markChanged(tr("Unpack Prefab"));
}



}  // namespace me::editor
