#include "EditScene.h"

#include <algorithm>
#include <cstring>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/replication/RpcRegistry.h"
#include "me/world/Builtins.h"

namespace me::editor {
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
constexpr size_t kMaxUndo = 200;

json metaToJson(const EntityMeta& m) {
    json j = json::object();
    if (!m.folder.empty()) j["folder"] = m.folder;
    if (m.link.is_object()) j["prefab"] = m.link;  // linked to its prefab (me/assets/PrefabInstances.h)
    else if (m.prefab) j["prefab"] = AssetDatabase::idToString(m.prefab);  // a copy that only remembers it
    if (m.hidden) j["hidden"] = true;
    if (m.locked) j["locked"] = true;
    return j;
}

EntityMeta metaFromJson(const json& entity) {
    EntityMeta m;
    auto it = entity.find("editor");
    if (it == entity.end() || !it->is_object()) return m;
    if (auto f = it->find("folder"); f != it->end() && f->is_string()) m.folder = f->get<std::string>();
    if (auto p = it->find("prefab"); p != it->end() && p->is_string()) m.prefab = AssetDatabase::idFromString(p->get<std::string>());
    else if (p != it->end() && p->is_object())
        if (const auto link = scene::prefabLinkFromJson(*p)) {
            m.link = *p;
            m.prefab = link->asset;
        }
    m.hidden = it->value("hidden", false);
    m.locked = it->value("locked", false);
    return m;
}

// "a/b/c" -> "a", "a/b", "a/b/c"
void addWithParents(std::vector<std::string>& out, const std::string& path) {
    if (path.empty()) return;
    size_t pos = 0;
    while (true) {
        pos = path.find('/', pos);
        out.push_back(path.substr(0, pos));
        if (pos == std::string::npos) break;
        ++pos;
    }
}

std::string cleanFolder(std::string path) {
    std::string out;
    bool slash = true;
    for (char c : path) {
        if (c == '\\') c = '/';
        if (c == '/') {
            if (!slash) out += '/';
            slash = true;
        } else {
            out += c;
            slash = false;
        }
    }
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

bool inFolder(const std::string& path, const std::string& folder) {  // path == folder or below it
    return path == folder || (path.size() > folder.size() && path.compare(0, folder.size(), folder) == 0 && path[folder.size()] == '/');
}
}  // namespace

EditScene::EditScene() { rebuildTypes(nullptr); }
EditScene::~EditScene() {
    world_.reset();  // the world references the registry
}

void EditScene::rebuildTypes(IGameModule* module, const PackageSet* modules) {
    json content = world_ ? save() : json{{"version", scene::kVersion}, {"entities", json::array()}};
    const bool wasClean = !world_ || !dirty();

    auto registry = std::make_unique<ComponentRegistry>();
    auto rpcs = std::make_unique<RpcRegistry>();
    registerBuiltins(*registry);
    if (modules) modules->registerComponents(*registry);
    if (module && !module->registerTypes(*registry, *rpcs)) logError("C#: registering components failed (see above)");
    registry->finalize();

    world_.reset();
    registry_ = std::move(registry);
    rpcs_ = std::move(rpcs);
    world_ = std::make_unique<World>(*registry_);
    missing_.clear();

    std::vector<std::string> warnings;
    load(content, &warnings);
    // Missing components are expected here (kept as data), so only show other problems.
    for (const auto& w : warnings)
        if (w.rfind("unknown component", 0) != 0) logWarn("scene: {}", w);
    // Rebuilding types is not an edit: keep history and the saved state comparable.
    if (!pending_) committed_ = save().dump();
    if (wasClean) saved_ = committed_;
}

void EditScene::clear() {
    ++revision_;
    world_ = std::make_unique<World>(*registry_);
    missing_.clear();
    meta_.clear();
    folders_.clear();
    file_.clear();
    cells_ = {};
    resetHistory();
}

bool EditScene::loadFile(const fs::path& file, std::string* error) {
    json data;
    if (!scene::readJson(file, data, error)) return false;
    return loadData(data, file, error);
}

bool EditScene::loadData(const json& data, const fs::path& file, std::string* error) {
    if (!data.is_object() || !data.contains("entities")) {
        if (error) *error = file.string() + ": not a scene";
        return false;
    }
    std::vector<std::string> warnings;
    json synced = data;
    syncLoadedPrefabs(synced, false);
    load(synced, &warnings);
    for (const auto& w : warnings)
        if (w.rfind("unknown component", 0) != 0) logWarn("scene: {}", w);
    size_t missingCount = 0;
    for (const auto& [e, comps] : missing_) missingCount += comps.size();
    if (missingCount) logWarn("scene: {} component(s) of unknown type - data kept (scripts not built, or a package is disabled?)", missingCount);
    file_ = file;
    cells_ = {};
    prefabRoot_ = kInvalidEntity;
    if (editingPrefab() && !synced["entities"].empty() && synced["entities"][0].is_object())
        prefabRoot_ = synced["entities"][0].value("id", kInvalidEntity);
    resetHistory();
    if (synced != data) markChanged(tr("Update Prefab Instances"));  // the file is older than its prefabs: saving keeps the update
    return true;
}

// A file read from disk: its instances follow their prefabs' current content, with the lists the file stored.
void EditScene::syncLoadedPrefabs(json& data, bool partial) {
    if (!prefabSource_ || scene::linkedPrefabs(data).empty()) return;
    const scene::PrefabSyncResult r = scene::syncPrefabInstances(data, prefabSource_, {.partial = partial});
    for (const std::string& w : r.warnings) logWarn("prefabs: {}", w);
    if (r.changed)
        logInfo("{}", trf("Prefab instances brought up to date: {} entities changed, {} added, {} removed", r.updated, r.created, r.deleted));
}

bool EditScene::editingPrefab() const {
    return !cells_.active && AssetDatabase::typeFromExtension(file_) == AssetType::Prefab;
}

scene::PrefabSyncResult EditScene::syncPrefabInstances(json sceneData, const std::unordered_set<AssetId>& only, const std::string& stepName) {
    scene::PrefabSyncResult r;
    if (!prefabSource_) return r;
    r = scene::syncPrefabInstances(sceneData, prefabSource_, {.partial = partialScene()}, only);
    for (const std::string& w : r.warnings) logWarn("prefabs: {}", w);
    if (!r.changed) return r;
    load(sceneData);
    markChanged(stepName.empty() ? std::string(tr("Update Prefab Instances")) : stepName);
    return r;
}

bool EditScene::loadCells(const fs::path& folder, float cellSize, const CellRegion* region, std::string* error) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) fs::create_directories(folder, ec);  // a new streaming map: no cells yet
    if (!fs::is_directory(folder, ec)) {
        if (error) *error = "cannot create " + folder.string();
        return false;
    }
    std::vector<CellCoord> loaded;
    std::vector<std::string> warnings;
    json data = me::loadCells(folder, region, &loaded, &warnings);
    const json read = data;
    syncLoadedPrefabs(data, region != nullptr);
    load(data, &warnings);
    for (const auto& w : warnings)
        if (w.rfind("unknown component", 0) != 0) logWarn("cells: {}", w);
    file_ = folder;
    cells_ = {true, cellSize > 0.0f ? cellSize : 256.0f, region != nullptr, region ? *region : CellRegion{}, std::move(loaded), {}};
    prefabRoot_ = kInvalidEntity;
    resetHistory();
    if (data != read) markChanged(tr("Update Prefab Instances"));
    return true;
}

bool EditScene::saveFile(const fs::path& file, std::string* error) {
    if (cells_.active && file == file_) {  // a streaming map: back into its cells
        const CellSplit split = splitIntoCells(save(), cells_.cellSize, registry_.get());
        if (!saveCells(file_, split, cells_.cellSize, cellRegion(), error, &cells_.moved)) return false;
        cells_.loaded.clear();
        for (const auto& [c, s] : split.cells)
            if (!cells_.hasRegion || cells_.region.contains(c)) cells_.loaded.push_back(c);
    } else {
        json out = save();
        if (AssetDatabase::typeFromExtension(file) == AssetType::Prefab) {  // a prefab edited in the Scene view
            scene::putPrefabRootFirst(out, prefabRoot_);
            if (!out["entities"].empty()) prefabRoot_ = out["entities"][0].value("id", kInvalidEntity);
        }
        if (!scene::writeJson(file, out, error)) return false;
        cells_ = {};  // "Save As" a scene: no longer the cells
    }
    file_ = file;
    commit();
    saved_ = committed_;
    return true;
}

json EditScene::saveEntity(EntityId e) const {
    const HidePreviews hidden(*this);
    json data = scene::saveEntity(*world_, e, true);
    if (auto it = missing_.find(e); it != missing_.end())
        for (const auto& [name, fields] : it->second.items()) data["components"][name] = fields;
    if (auto it = meta_.find(e); it != meta_.end() && !it->second.empty()) data["editor"] = metaToJson(it->second);
    return data;
}

const EntityMeta& EditScene::meta(EntityId e) const {
    static const EntityMeta none;
    auto it = meta_.find(e);
    return it == meta_.end() ? none : it->second;
}

void EditScene::setMeta(EntityId e, const EntityMeta& m) {
    EntityMeta clean = m;
    clean.folder = cleanFolder(clean.folder);
    if (clean.empty()) meta_.erase(e);
    else meta_[e] = clean;
    if (!clean.folder.empty()) addFolder(clean.folder);
    markChanged();
}

void EditScene::normalizeFolders() {
    std::vector<std::string> all;
    for (const std::string& f : folders_) addWithParents(all, f);
    for (const auto& [e, m] : meta_) addWithParents(all, m.folder);
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    folders_ = std::move(all);
}

void EditScene::addFolder(const std::string& path) {
    nameStep(tr("Create Folder"));
    const std::string clean = cleanFolder(path);  // (a copy before folders_ changes)
    if (clean.empty()) return;
    if (std::find(folders_.begin(), folders_.end(), clean) != folders_.end()) return;
    folders_.push_back(clean);
    normalizeFolders();
    markChanged();
}

void EditScene::renameFolder(const std::string& fromPath, const std::string& toPath) {
    nameStep(tr("Rename Folder"));
    const std::string from = fromPath;  // a copy: the argument may be an element of folders_
    const std::string to = cleanFolder(toPath);
    if (from.empty() || to.empty() || from == to || inFolder(to, from)) return;  // not into itself
    for (std::string& f : folders_)
        if (inFolder(f, from)) f = to + f.substr(from.size());
    for (auto& [e, m] : meta_)
        if (inFolder(m.folder, from)) m.folder = to + m.folder.substr(from.size());
    normalizeFolders();
    markChanged();
}

void EditScene::removeFolder(const std::string& pathArg) {
    nameStep(tr("Delete Folder"));
    const std::string path = pathArg;  // a copy: the argument may be an element of folders_
    const size_t slash = path.rfind('/');
    const std::string parent = slash == std::string::npos ? std::string() : path.substr(0, slash);
    auto reparent = [&](const std::string& f) { return parent.empty() ? f.substr(path.size() + (f.size() > path.size() ? 1 : 0)) : parent + f.substr(path.size()); };
    std::vector<std::string> kept;
    for (const std::string& f : folders_) {
        if (f == path) continue;
        kept.push_back(inFolder(f, path) ? reparent(f) : f);
    }
    folders_ = std::move(kept);
    for (auto it = meta_.begin(); it != meta_.end();) {
        if (it->second.folder == path) it->second.folder = parent;
        else if (inFolder(it->second.folder, path)) it->second.folder = reparent(it->second.folder);
        if (it->second.empty()) it = meta_.erase(it);
        else ++it;
    }
    normalizeFolders();
    markChanged();
}

EditScene::HidePreviews::HidePreviews(const EditScene& s) : scene(s) {
    if (scene.previewsHidden_++ == 0)
        for (const auto& [key, p] : scene.previews_)
            if (p.hide) p.hide();
}

EditScene::HidePreviews::~HidePreviews() {
    if (--scene.previewsHidden_ == 0)
        for (const auto& [key, p] : scene.previews_)
            if (p.show) p.show();
}

void EditScene::setPreview(const std::string& key, std::function<void()> hide, std::function<void()> show) {
    previews_[key] = {std::move(hide), std::move(show)};
}

void EditScene::removePreview(const std::string& key) { previews_.erase(key); }

json EditScene::save() const {
    const HidePreviews hidden(*this);  // the scene's own values, not a package's preview
    std::vector<EntityId> ids;
    world_->forEachEntity([&](EntityId e) { ids.push_back(e); });
    std::sort(ids.begin(), ids.end());
    json entities = json::array();
    for (EntityId e : ids) entities.push_back(saveEntity(e));
    json out{{"version", scene::kVersion}, {"entities", std::move(entities)}};
    if (!folders_.empty()) out["folders"] = folders_;  // the Hierarchy's folders (editor only)
    // what each prefab instance changed, against its prefab as the scene last followed it
    if (prefabSource_) scene::updatePrefabOverrides(out, prefabSource_, {.partial = partialScene()});
    return out;
}

void EditScene::load(const json& sceneData, std::vector<std::string>* warnings) {
    ++revision_;
    world_ = std::make_unique<World>(*registry_);
    missing_.clear();
    meta_.clear();
    folders_.clear();
    if (!sceneData.is_object() || !sceneData.contains("entities") || !sceneData["entities"].is_array()) return;
    if (auto it = sceneData.find("folders"); it != sceneData.end() && it->is_array())
        for (const json& f : *it)
            if (f.is_string() && !cleanFolder(f.get<std::string>()).empty()) folders_.push_back(cleanFolder(f.get<std::string>()));

    // Split known components from missing ones; load the known part keeping entity ids.
    json known = json{{"version", scene::kVersion}, {"entities", json::array()}};
    std::vector<json> unknown;
    std::vector<EntityMeta> metas;
    for (const json& entity : sceneData["entities"]) {
        if (!entity.is_object() || !entity.contains("components") || !entity["components"].is_object()) continue;
        metas.push_back(metaFromJson(entity));
        json k = entity;
        json u = json::object();
        for (const auto& [name, fields] : entity["components"].items())
            if (!registry_->find(name)) u[name] = fields;
        for (const auto& [name, fields] : u.items()) k["components"].erase(name);
        known["entities"].push_back(std::move(k));
        unknown.push_back(std::move(u));
    }
    std::vector<EntityId> created;
    scene::loadWorld(*world_, known, &created, warnings, true);
    for (size_t i = 0; i < created.size() && i < unknown.size(); ++i) {
        if (!unknown[i].empty()) missing_[created[i]] = std::move(unknown[i]);
        if (created[i] != kInvalidEntity && !metas[i].empty()) meta_[created[i]] = metas[i];
    }
    normalizeFolders();
}

EntityId EditScene::createEntity(const char* name) {
    nameStep(tr("Create Entity"));
    EntityId e = world_->create();
    world_->add<Transform>(e);
    if (name && *name) std::strncpy(world_->add<Name>(e)->text, name, sizeof(Name::text) - 1);
    markChanged();
    return e;
}

EntityId EditScene::instantiate(const json& entityData, std::vector<std::string>* warnings) {
    json k = entityData;
    k.erase("id");
    json u = json::object();
    if (k.contains("components") && k["components"].is_object()) {
        for (const auto& [name, fields] : k["components"].items())
            if (!registry_->find(name)) u[name] = fields;
        for (const auto& [name, fields] : u.items()) k["components"].erase(name);
    }
    EntityId e = scene::loadEntity(*world_, k, warnings);
    if (e != kInvalidEntity && !u.empty()) missing_[e] = std::move(u);
    if (e != kInvalidEntity) {
        EntityMeta m = metaFromJson(entityData);
        m.hidden = m.locked = false;  // a copy starts visible
        m.link = nullptr;             // and is not a part of the instance it was copied from (placeAsset links its own)
        if (!m.empty()) meta_[e] = m;
        normalizeFolders();
    }
    if (e != kInvalidEntity) markChanged();
    return e;
}

EntityId EditScene::duplicate(EntityId e) {
    nameStep(tr("Duplicate Entity"));
    if (!world_->alive(e)) return kInvalidEntity;
    const EntityId copy = instantiate(saveEntity(e));
    if (copy == kInvalidEntity) return copy;
    // identifiers of parts (kFieldUniqueOnCopy, e.g. AnimationTarget): the copy is another part, with an id of its own
    if (const auto* comps = copy != kInvalidEntity ? world_->componentsOf(copy) : nullptr)
        for (ComponentId c : std::vector<ComponentId>(*comps))
            for (const FieldDesc& f : registry_->get(c).fields) {
                if (!(f.flags & kFieldUniqueOnCopy) || f.size != 8) continue;
                auto* data = static_cast<uint8_t*>(world_->get(c, copy)) + f.offset;
                uint64_t value = 0;
                std::memcpy(&value, data, 8);
                if (value == 0) continue;
                do value = AssetDatabase::newId();
                while (value == 0);
                std::memcpy(data, &value, 8);
            }
    // a copy of an instance's root is another instance, with the same overrides and all its parts
    const auto link = meta(e).prefabLink();
    if (link && link->linked() && link->instance == e && prefabSource_) {
        json all = save();  // (the lists as they are now: also the original's removed parts)
        std::optional<scene::PrefabLink> current;
        for (const json& entity : all["entities"])
            if (entity.value("id", kInvalidEntity) == e) current = scene::readPrefabLink(entity);
        for (json& entity : all["entities"])
            if (entity.value("id", kInvalidEntity) == copy && current) {
                scene::PrefabLink own = *current;
                own.instance = copy;
                scene::writePrefabLink(entity, own);
            }
        scene::syncPrefabInstances(all, prefabSource_, {.partial = partialScene()}, {link->asset});
        load(all);
        markChanged();
    }
    return copy;
}

void EditScene::destroy(EntityId e) {
    nameStep(tr("Delete Entity"));
    world_->destroy(e);
    missing_.erase(e);
    meta_.erase(e);
    markChanged();
}

const json* EditScene::missing(EntityId e) const {
    auto it = missing_.find(e);
    return it == missing_.end() || it->second.empty() ? nullptr : &it->second;
}

void EditScene::removeMissing(EntityId e, const std::string& component) {
    auto it = missing_.find(e);
    if (it == missing_.end()) return;
    it->second.erase(component);
    if (it->second.empty()) missing_.erase(it);
    markChanged();
}

std::string EditScene::captureExtras() const {
    if (participants_.empty()) return {};
    json all = json::object();
    for (const auto& [key, p] : participants_) all[key] = p.capture();
    return all.dump();
}

void EditScene::restoreExtras(const std::string& extras) {
    if (extras.empty() || participants_.empty()) return;
    const json all = json::parse(extras, nullptr, false);
    if (!all.is_object()) return;
    for (const auto& [key, p] : participants_)
        if (all.contains(key)) p.restore(all[key]);
}

void EditScene::addUndoParticipant(const std::string& key, std::function<json()> capture, std::function<void(const json&)> restore) {
    participants_[key] = {std::move(capture), std::move(restore)};
    committedExtras_ = captureExtras();
}

void EditScene::removeUndoParticipant(const std::string& key) {
    participants_.erase(key);
    committedExtras_ = captureExtras();
}

std::string EditScene::undoName(size_t i) const {
    if (pending_) {
        if (i == 0) return pendingName_.empty() ? std::string(tr("Change Scene")) : pendingName_;
        --i;
    }
    return i < undoNames_.size() ? undoNames_[undoNames_.size() - 1 - i] : std::string();
}

std::string EditScene::redoName(size_t i) const { return i < redoNames_.size() ? redoNames_[redoNames_.size() - 1 - i] : std::string(); }

void EditScene::commit() {
    if (!pending_) {
        if (!namedExplicitly_) pendingName_.clear();  // a widget's name with no change after it (a search field)
        return;
    }
    pending_ = false;
    std::string name = std::move(pendingName_);
    pendingName_.clear();
    namedExplicitly_ = false;
    std::string now = save().dump();
    std::string nowExtras = captureExtras();
    if (now == committed_ && nowExtras == committedExtras_) return;
    undo_.push_back(std::move(committed_));
    undoExtras_.push_back(std::move(committedExtras_));
    undoNames_.push_back(name.empty() ? std::string(tr("Change Scene")) : std::move(name));
    if (undo_.size() > kMaxUndo) {
        undo_.erase(undo_.begin());
        undoExtras_.erase(undoExtras_.begin());
        undoNames_.erase(undoNames_.begin());
    }
    redo_.clear();
    redoExtras_.clear();
    redoNames_.clear();
    committed_ = std::move(now);
    committedExtras_ = std::move(nowExtras);
}

bool EditScene::undo() {
    commit();
    if (undo_.empty()) return false;
    redo_.push_back(std::move(committed_));
    redoExtras_.push_back(std::move(committedExtras_));
    redoNames_.push_back(std::move(undoNames_.back()));
    committed_ = std::move(undo_.back());
    committedExtras_ = std::move(undoExtras_.back());
    undo_.pop_back();
    undoExtras_.pop_back();
    undoNames_.pop_back();
    load(json::parse(committed_));
    restoreExtras(committedExtras_);
    return true;
}

void EditScene::revert() {
    pending_ = false;
    pendingName_.clear();
    namedExplicitly_ = false;
    if (!committed_.empty()) load(json::parse(committed_));
    restoreExtras(committedExtras_);
}

bool EditScene::redo() {
    commit();
    if (redo_.empty()) return false;
    undo_.push_back(std::move(committed_));
    undoExtras_.push_back(std::move(committedExtras_));
    undoNames_.push_back(std::move(redoNames_.back()));
    committed_ = std::move(redo_.back());
    committedExtras_ = std::move(redoExtras_.back());
    redo_.pop_back();
    redoExtras_.pop_back();
    redoNames_.pop_back();
    load(json::parse(committed_));
    restoreExtras(committedExtras_);
    return true;
}

void EditScene::resetHistory() {
    undo_.clear();
    redo_.clear();
    undoExtras_.clear();
    redoExtras_.clear();
    undoNames_.clear();
    redoNames_.clear();
    pendingName_.clear();
    namedExplicitly_ = false;
    pending_ = false;
    committed_ = save().dump();
    committedExtras_ = captureExtras();
    saved_ = committed_;
}

}  // namespace me::editor
