#include "SceneEditing.h"

#include <algorithm>
#include <filesystem>

#include "EditScene.h"
#include "EditorHelpers.h"
#include "PlayService.h"
#include "SceneService.h"
#include "SelectionService.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/netcode/NetComponents.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/RenderComponents.h"
#include "me/runtime/Project.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;

void SceneEditing::syncSelection() { selection_.sync(scenes_.scene().world(), play_.running()); }

void SceneEditing::click(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order) {
    syncSelection();
    selectedFolder_.clear();
    selection_.click(e, ctrl, shift, order);
}

void SceneEditing::deleteSelection() {
    if (play_.running()) return;
    for (EntityId e : selection_.entities()) scenes_.scene().destroy(e);
    selection_.clearEntities();
}

void SceneEditing::duplicateSelection() {
    if (play_.running()) return;
    std::vector<EntityId> copies;
    for (EntityId e : selection_.entities()) {
        const EntityId copy = scenes_.scene().duplicate(e);
        if (copy != kInvalidEntity) copies.push_back(copy);
    }
    if (copies.empty()) return;
    selection_.selectAll(copies);
}

void SceneEditing::moveToFolder(const std::vector<EntityId>& entities, const std::string& folder) {
    EditScene& edit = scenes_.scene();
    for (EntityId e : entities) {
        EntityMeta m = edit.meta(e);
        m.folder = folder;
        edit.setMeta(e, m);
    }
    if (!folder.empty()) edit.addFolder(folder);
}

// Entities that all show the same model, as one Foliage entity (the copies in a .foliage file).
bool SceneEditing::convertToFoliage(const std::vector<EntityId>& entities) {
    EditScene& edit = scenes_.scene();
    World& world = edit.world();
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName), modelId = reg.idOf(kModelName), foliageId = reg.idOf(kFoliageName);
    if (entities.size() < 2 || modelId == kInvalidComponent || foliageId == kInvalidComponent) return false;
    uint64_t mesh = 0, material = 0;
    Vec3 center;
    for (EntityId e : entities) {
        const auto* m = static_cast<const Model*>(world.get(modelId, e));
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!m || !t || (mesh && m->mesh != mesh)) return false;
        mesh = m->mesh;
        material = m->material;
        center = center + t->position * (1.0f / static_cast<float>(entities.size()));
    }
    std::vector<FoliageInstance> instances;
    for (EntityId e : entities) {
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        instances.push_back({t->position - center, yawOf(t->rotation), t->scale.y});
    }
    const std::string base = editor_.assets().find(mesh) ? pathToUtf8(editor_.assets().find(mesh)->path.stem()) : std::string("Foliage");
    fs::path file;
    for (int i = 1;; ++i) {
        file = editor_.project().assetsDir() / "Foliage" / pathFromUtf8(i == 1 ? base + ".foliage" : base + " " + std::to_string(i) + ".foliage");
        std::error_code ec;
        if (!fs::exists(file, ec)) break;
    }
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::string error;
    if (!writeFoliage(file, instances, &error)) {
        logError("{}", error);
        return false;
    }
    const AssetId id = editor_.assets().ensure(file);
    invalidateFolderListings();
    const EntityId foliage = editor_.createEntity(trf("{} (foliage)", base).c_str());
    static_cast<Transform*>(world.get(transformId, foliage))->position = center;
    auto* f = static_cast<Foliage*>(world.add(foliageId, foliage));
    f->instances = id;
    f->mesh = mesh;
    f->material = material;
    if (const ComponentId staticId = reg.idOf(kStaticName); staticId != kInvalidComponent) world.add(staticId, foliage);  // part of the level
    for (EntityId e : entities) edit.destroy(e);
    edit.markChanged();
    click(foliage, false, false);
    logInfo("{}", trf("{} entities -> {} ({} instances)", entities.size(), pathToUtf8(file.filename()), instances.size()));
    return true;
}

void SceneEditing::setStatic(const std::vector<EntityId>& entities, bool isStatic) {
    EditScene& edit = scenes_.scene();
    World& world = edit.world();
    const ComponentRegistry& reg = world.registry();
    const ComponentId staticId = reg.idOf(kStaticName);
    if (staticId == kInvalidComponent) return;  // package me.netcode is off
    const ComponentId serverOnly = reg.idOf(kServerOnlyName), clientOnly = reg.idOf(kClientOnlyName);
    bool changed = false;
    for (EntityId e : entities) {
        if (!world.alive(e) || world.has(staticId, e) == isStatic) continue;
        if (isStatic && ((serverOnly != kInvalidComponent && world.has(serverOnly, e)) || (clientOnly != kInvalidComponent && world.has(clientOnly, e)))) continue;
        if (isStatic) world.add(staticId, e);
        else world.remove(staticId, e);
        changed = true;
    }
    if (changed) edit.markChanged();
}

std::string SceneEditing::newFolderName(const std::string& parent) const {
    const std::string base = tr("New Folder");
    for (int i = 1;; ++i) {
        const std::string name = i == 1 ? base : base + " " + std::to_string(i);
        const std::string path = parent.empty() ? name : parent + "/" + name;
        const auto& folders = scenes_.scene().folders();
        if (std::find(folders.begin(), folders.end(), path) == folders.end()) return path;
    }
}

std::string SceneEditing::currentCreateFolder() const {
    if (play_.running()) return {};
    if (!selectedFolder_.empty()) return selectedFolder_;
    if (selection_.hasEntity()) return scenes_.scene().meta(selection_.primary()).folder;
    return {};
}

void SceneEditing::putInCurrentFolder(EntityId e) {
    EditScene& edit = scenes_.scene();
    if (e == kInvalidEntity || play_.running()) return;
    const std::string folder = currentCreateFolder();
    if (folder.empty()) return;
    EntityMeta m = edit.meta(e);
    m.folder = folder;
    edit.setMeta(e, m);
}

void SceneEditing::attach(const std::vector<EntityId>& entities, EntityId parent) {
    EditScene& edit = scenes_.scene();
    World& world = edit.world();
    const Transform* pt = world.get<Transform>(parent);
    if (!pt) return;
    for (EntityId e : entities) {
        if (e == parent || !world.alive(e)) continue;
        bool loop = false;  // the parent must not hang on e (or further down)
        for (EntityId up = parent; up && !loop;) {
            const Attachment* a = world.get<Attachment>(up);
            up = a && world.alive(a->parent) ? a->parent : kInvalidEntity;
            loop = up == e;
        }
        if (loop) {
            logWarn("{}", tr("Cannot attach an entity to one that hangs on it."));
            continue;
        }
        const Transform* t = world.get<Transform>(e);
        if (!t) continue;
        Attachment* a = world.add<Attachment>(e);
        a->parent = parent;
        attachKeepingPlace(*a, *pt, *t);  // stays where it is
    }
    edit.markChanged();
}

}  // namespace me::editor
