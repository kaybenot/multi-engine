#include "EditScene.h"

#include <algorithm>
#include <cstring>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/replication/RpcRegistry.h"
#include "me/world/Builtins.h"

namespace me::editor {
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
constexpr size_t kMaxUndo = 200;
}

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
    world_ = std::make_unique<World>(*registry_);
    missing_.clear();
    file_.clear();
    resetHistory();
}

bool EditScene::loadFile(const fs::path& file, std::string* error) {
    json data;
    if (!scene::readJson(file, data, error)) return false;
    if (!data.is_object() || !data.contains("entities")) {
        if (error) *error = file.string() + ": not a scene";
        return false;
    }
    std::vector<std::string> warnings;
    load(data, &warnings);
    for (const auto& w : warnings)
        if (w.rfind("unknown component", 0) != 0) logWarn("scene: {}", w);
    size_t missingCount = 0;
    for (const auto& [e, comps] : missing_) missingCount += comps.size();
    if (missingCount) logWarn("scene: {} component(s) of unknown type - data kept (scripts not built, or a package is disabled?)", missingCount);
    file_ = file;
    resetHistory();
    return true;
}

bool EditScene::saveFile(const fs::path& file, std::string* error) {
    if (!scene::writeJson(file, save(), error)) return false;
    file_ = file;
    commit();
    saved_ = committed_;
    return true;
}

json EditScene::saveEntity(EntityId e) const {
    json data = scene::saveEntity(*world_, e, true);
    if (auto it = missing_.find(e); it != missing_.end())
        for (const auto& [name, fields] : it->second.items()) data["components"][name] = fields;
    return data;
}

json EditScene::save() const {
    std::vector<EntityId> ids;
    world_->forEachEntity([&](EntityId e) { ids.push_back(e); });
    std::sort(ids.begin(), ids.end());
    json entities = json::array();
    for (EntityId e : ids) entities.push_back(saveEntity(e));
    return json{{"version", scene::kVersion}, {"entities", std::move(entities)}};
}

void EditScene::load(const json& sceneData, std::vector<std::string>* warnings) {
    world_ = std::make_unique<World>(*registry_);
    missing_.clear();
    if (!sceneData.is_object() || !sceneData.contains("entities") || !sceneData["entities"].is_array()) return;

    // Split known components from missing ones; load the known part keeping entity ids.
    json known = json{{"version", scene::kVersion}, {"entities", json::array()}};
    std::vector<json> unknown;
    for (const json& entity : sceneData["entities"]) {
        if (!entity.is_object() || !entity.contains("components") || !entity["components"].is_object()) continue;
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
    for (size_t i = 0; i < created.size() && i < unknown.size(); ++i)
        if (!unknown[i].empty()) missing_[created[i]] = std::move(unknown[i]);
}

EntityId EditScene::createEntity(const char* name) {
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
    if (e != kInvalidEntity) markChanged();
    return e;
}

EntityId EditScene::duplicate(EntityId e) {
    if (!world_->alive(e)) return kInvalidEntity;
    return instantiate(saveEntity(e));
}

void EditScene::destroy(EntityId e) {
    world_->destroy(e);
    missing_.erase(e);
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

void EditScene::commit() {
    if (!pending_) return;
    pending_ = false;
    std::string now = save().dump();
    if (now == committed_) return;
    undo_.push_back(std::move(committed_));
    if (undo_.size() > kMaxUndo) undo_.erase(undo_.begin());
    redo_.clear();
    committed_ = std::move(now);
}

bool EditScene::undo() {
    commit();
    if (undo_.empty()) return false;
    redo_.push_back(std::move(committed_));
    committed_ = std::move(undo_.back());
    undo_.pop_back();
    load(json::parse(committed_));
    return true;
}

void EditScene::revert() {
    pending_ = false;
    if (!committed_.empty()) load(json::parse(committed_));
}

bool EditScene::redo() {
    commit();
    if (redo_.empty()) return false;
    undo_.push_back(std::move(committed_));
    committed_ = std::move(redo_.back());
    redo_.pop_back();
    load(json::parse(committed_));
    return true;
}

void EditScene::resetHistory() {
    undo_.clear();
    redo_.clear();
    pending_ = false;
    committed_ = save().dump();
    saved_ = committed_;
}

}  // namespace me::editor
