#include "me/assets/PrefabInstances.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "me/assets/Scene.h"
#include "me/world/Builtins.h"

namespace me::scene {
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr const char* kLinkKey = "prefab";
constexpr const char* kEditorKey = "editor";

EntityId idOf(const json& entity) {
    auto it = entity.find("id");
    return it != entity.end() && it->is_number_unsigned() ? it->get<EntityId>() : kInvalidEntity;
}

bool hasComponents(const json& entity) { return entity.is_object() && entity.contains("components") && entity["components"].is_object(); }

bool contains(const std::vector<std::string>& list, const std::string& s) { return std::find(list.begin(), list.end(), s) != list.end(); }

json* entitiesOf(json& scene) {
    if (!scene.is_object()) return nullptr;
    auto it = scene.find("entities");
    return it != scene.end() && it->is_array() ? &*it : nullptr;
}
const json* entitiesOf(const json& scene) {
    if (!scene.is_object()) return nullptr;
    auto it = scene.find("entities");
    return it != scene.end() && it->is_array() ? &*it : nullptr;
}

// Entities without a stored id get the next free ones, in file order (the same file always gives the same ids).
void assignIds(json& prefab) {
    json* list = entitiesOf(prefab);
    if (!list) return;
    EntityId next = 1;
    for (const json& e : *list) next = std::max<EntityId>(next, idOf(e) + 1);
    for (json& e : *list)
        if (e.is_object() && idOf(e) == kInvalidEntity) e["id"] = next++;
}

// "Game.Shared.Health.Max" -> "Game.Shared.Health", "Max" (field names have no dots, component names do)
bool splitPath(const std::string& path, std::string& component, std::string& field) {
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == path.size()) return false;
    component = path.substr(0, dot);
    field = path.substr(dot + 1);
    return true;
}

bool isPlacement(const std::string& component, const std::string& field) {
    return component == kTransformName && (field == "position" || field == "rotation");
}

// Where an entity stands is its own when it is an instance's root (placed in the scene) or when it hangs on another
// entity (its Attachment puts it there): never an override, never taken from the prefab.
bool ownsPlacement(const json& components, bool root) {
    if (root) return true;
    auto a = components.find(kAttachmentName);
    if (a == components.end() || !a->is_object()) return false;
    auto p = a->find("parent");
    return p != a->end() && p->is_number_unsigned() && p->get<EntityId>() != kInvalidEntity;
}

std::vector<std::string> stringList(const json& link, const char* key) {
    std::vector<std::string> out;
    if (auto it = link.find(key); it != link.end() && it->is_array())
        for (const json& v : *it)
            if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

// One instance in a scene: its root and its members (by the prefab entity they come from).
struct Instance {
    static constexpr size_t kNoRoot = static_cast<size_t>(-1);
    size_t root = kNoRoot;  // index in the scene's entities; kNoRoot: not in this (partial) scene
    PrefabLink link;        // the root's (without a root: the first member's)
    std::map<EntityId, size_t> bySource;
    std::vector<size_t> members;     // root included
    std::vector<size_t> duplicates;  // a second entity from the same prefab entity
    bool hasRoot() const { return root != kNoRoot; }
};

// withoutRoot: also the parts whose root is not in the scene (a partial scene), as instances without a root.
std::vector<Instance> findInstances(const json& list, bool withoutRoot = false) {
    std::vector<Instance> out;
    std::unordered_map<EntityId, size_t> rootOf;  // root entity id -> index in out
    for (size_t i = 0; i < list.size(); ++i) {
        const auto link = readPrefabLink(list[i]);
        if (!link || !link->linked() || idOf(list[i]) != link->instance) continue;
        if (rootOf.count(link->instance)) continue;
        rootOf[link->instance] = out.size();
        Instance inst;
        inst.root = i;
        inst.link = *link;
        out.push_back(std::move(inst));
    }
    for (size_t i = 0; i < list.size(); ++i) {
        const auto link = readPrefabLink(list[i]);
        if (!link || !link->linked()) continue;
        auto it = rootOf.find(link->instance);
        if (it == rootOf.end()) {
            if (!withoutRoot) continue;
            it = rootOf.emplace(link->instance, out.size()).first;
            Instance inst;
            inst.link = *link;
            inst.link.removedParts.clear();
            out.push_back(std::move(inst));
        }
        Instance& inst = out[it->second];
        if (link->asset != inst.link.asset) continue;
        if (inst.hasRoot() && i != inst.root && link->source == inst.link.source) {  // a second root: not a member
            inst.duplicates.push_back(i);
            continue;
        }
        if (inst.bySource.count(link->source)) {
            inst.duplicates.push_back(i);
            continue;
        }
        inst.bySource[link->source] = i;
        inst.members.push_back(i);
    }
    return out;
}

std::unordered_map<EntityId, size_t> prefabIndex(const json& prefabList) {
    std::unordered_map<EntityId, size_t> out;
    for (size_t i = 0; i < prefabList.size(); ++i)
        if (const EntityId id = idOf(prefabList[i]); id != kInvalidEntity) out.emplace(id, i);
    return out;
}

const json* field(const json& components, const std::string& component, const std::string& name) {
    auto c = components.find(component);
    if (c == components.end() || !c->is_object()) return nullptr;
    auto f = c->find(name);
    return f == c->end() ? nullptr : &*f;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- links

json prefabLinkToJson(const PrefabLink& link) {
    json j = json::object();
    j["asset"] = AssetDatabase::idToString(link.asset);
    j["source"] = link.source;
    j["instance"] = link.instance;
    if (!link.overrides.empty()) j["overrides"] = link.overrides;
    if (!link.added.empty()) j["added"] = link.added;
    if (!link.removed.empty()) j["removed"] = link.removed;
    if (!link.removedParts.empty()) j["removedParts"] = link.removedParts;
    return j;
}

std::optional<PrefabLink> prefabLinkFromJson(const json& j) {
    if (!j.is_object()) return std::nullopt;
    PrefabLink link;
    if (auto a = j.find("asset"); a != j.end() && a->is_string()) link.asset = AssetDatabase::idFromString(a->get<std::string>());
    if (auto s = j.find("source"); s != j.end() && s->is_number_unsigned()) link.source = s->get<EntityId>();
    if (auto r = j.find("instance"); r != j.end() && r->is_number_unsigned()) link.instance = r->get<EntityId>();
    link.overrides = stringList(j, "overrides");
    link.added = stringList(j, "added");
    link.removed = stringList(j, "removed");
    if (auto p = j.find("removedParts"); p != j.end() && p->is_array())
        for (const json& v : *p)
            if (v.is_number_unsigned()) link.removedParts.push_back(v.get<EntityId>());
    if (!link.asset) return std::nullopt;
    return link;
}

std::optional<PrefabLink> readPrefabLink(const json& entity) {
    if (!entity.is_object()) return std::nullopt;
    auto ed = entity.find(kEditorKey);
    if (ed == entity.end() || !ed->is_object()) return std::nullopt;
    auto it = ed->find(kLinkKey);
    if (it == ed->end()) return std::nullopt;
    return prefabLinkFromJson(*it);
}

void writePrefabLink(json& entity, const PrefabLink& link) {
    if (!entity.is_object()) return;
    if (!entity.contains(kEditorKey) || !entity[kEditorKey].is_object()) entity[kEditorKey] = json::object();
    entity[kEditorKey][kLinkKey] = prefabLinkToJson(link);
}

void removePrefabLink(json& entity) {
    if (!entity.is_object()) return;
    auto ed = entity.find(kEditorKey);
    if (ed == entity.end() || !ed->is_object()) return;
    ed->erase(kLinkKey);
    if (ed->empty()) entity.erase(kEditorKey);
}

bool prefabValuesEqual(const json& a, const json& b) {
    if (a.is_number() && b.is_number()) {
        if (a.is_number_integer() && b.is_number_integer()) {
            if (a.is_number_unsigned() && b.is_number_unsigned()) return a.get<uint64_t>() == b.get<uint64_t>();
            return a.get<int64_t>() == b.get<int64_t>();
        }
        const double x = a.get<double>(), y = b.get<double>();
        return std::abs(x - y) <= 1e-6 * std::max({1.0, std::abs(x), std::abs(y)});
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!prefabValuesEqual(a[i], b[i])) return false;
        return true;
    }
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            auto it = b.find(k);
            if (it == b.end() || !prefabValuesEqual(v, *it)) return false;
        }
        return true;
    }
    return a == b;
}

// ---------------------------------------------------------------------------------------------- overrides

void updatePrefabOverrides(json& scene, const PrefabSource& prefabs, PrefabSyncOptions options) {
    json* list = entitiesOf(scene);
    if (!list) return;
    const std::vector<Instance> instances = findInstances(*list, options.partial);
    std::vector<bool> member(list->size(), false);
    for (const Instance& inst : instances) {
        for (size_t i : inst.members) member[i] = true;
        for (size_t i : inst.duplicates) removePrefabLink((*list)[i]);  // a copy of a part: no longer a part
    }
    // parts whose root is gone: plain entities (unless the root may be in a cell that is not loaded)
    if (!options.partial)
        for (size_t i = 0; i < list->size(); ++i)
            if (!member[i] && readPrefabLink((*list)[i])) {
                const auto link = readPrefabLink((*list)[i]);
                if (link->linked()) removePrefabLink((*list)[i]);
            }

    for (const Instance& inst : instances) {
        const json* prefab = prefabs ? prefabs(inst.link.asset) : nullptr;
        const json* prefabList = prefab ? entitiesOf(*prefab) : nullptr;
        if (!prefabList) continue;  // the prefab is gone: keep what was recorded
        const auto pIndex = prefabIndex(*prefabList);
        std::unordered_map<EntityId, EntityId> sceneIdOf;  // prefab entity -> scene entity
        for (const auto& [source, i] : inst.bySource) sceneIdOf[source] = idOf((*list)[i]);

        for (size_t i : inst.members) {
            json& entity = (*list)[i];
            PrefabLink link = *readPrefabLink(entity);
            auto pe = pIndex.find(link.source);
            if (pe == pIndex.end() || !hasComponents(entity)) continue;  // the prefab lost it: the next sync deletes it
            const json& theirs = (*prefabList)[pe->second]["components"];
            const json& ours = entity["components"];
            const bool isRoot = inst.hasRoot() && i == inst.root;
            const bool placed = ownsPlacement(ours, isRoot);
            link.overrides.clear();
            link.added.clear();
            link.removed.clear();
            for (const auto& [name, fields] : ours.items()) {
                auto t = theirs.find(name);
                if (t == theirs.end()) {
                    link.added.push_back(name);
                    continue;
                }
                if (!fields.is_object() || !t->is_object()) {
                    if (!prefabValuesEqual(fields, *t)) link.added.push_back(name);  // (not a field list: the whole component)
                    continue;
                }
                for (const auto& [fieldName, value] : fields.items()) {
                    if (placed && isPlacement(name, fieldName)) continue;  // where it stands is its own
                    auto tv = t->find(fieldName);
                    if (tv == t->end()) continue;  // the prefab does not spell it: the instance's anyway
                    if (name == kAttachmentName && fieldName == "parent" && tv->is_number_unsigned()) {
                        const EntityId stored = tv->get<EntityId>();
                        const EntityId expected = stored == kInvalidEntity ? kInvalidEntity : sceneIdOf.count(stored) ? sceneIdOf[stored] : kInvalidEntity;
                        if (stored != kInvalidEntity && !sceneIdOf.count(stored)) continue;  // its parent is not here (partial)
                        if (!value.is_number_unsigned() || value.get<EntityId>() != expected) link.overrides.push_back(name + "." + fieldName);
                        continue;
                    }
                    if (!prefabValuesEqual(value, *tv)) link.overrides.push_back(name + "." + fieldName);
                }
            }
            for (const auto& [name, fields] : theirs.items())
                if (!ours.contains(name)) link.removed.push_back(name);
            if (isRoot && !options.partial) {
                link.removedParts.clear();
                for (const json& p : *prefabList) {
                    const EntityId source = idOf(p);
                    if (source != kInvalidEntity && source != link.source && !inst.bySource.count(source)) link.removedParts.push_back(source);
                }
            }
            if (!isRoot) link.removedParts.clear();
            writePrefabLink(entity, link);
        }
    }
}

// ---------------------------------------------------------------------------------------------- sync

PrefabSyncResult syncPrefabInstances(json& scene, const PrefabSource& prefabs, PrefabSyncOptions options, const std::unordered_set<AssetId>& only) {
    PrefabSyncResult result;
    json* list = entitiesOf(scene);
    if (!list) return result;
    EntityId nextId = 1;
    for (const json& e : *list) nextId = std::max<EntityId>(nextId, idOf(e) + 1);

    const std::vector<Instance> instances = findInstances(*list, options.partial);
    std::vector<size_t> toDelete;
    std::unordered_map<EntityId, EntityId> reattach;  // deleted part -> its instance's root

    for (const Instance& found : instances) {
        if (!only.empty() && !only.count(found.link.asset)) continue;
        const json* prefab = prefabs ? prefabs(found.link.asset) : nullptr;
        const json* prefabList = prefab ? entitiesOf(*prefab) : nullptr;
        if (!prefabList || prefabList->empty()) {
            result.warnings.push_back("prefab " + AssetDatabase::idToString(found.link.asset) + " not found: its instance #" +
                                      std::to_string(found.link.instance) + " stays as it is");
            continue;
        }
        ++result.instances;
        Instance inst = found;
        const auto pIndex = prefabIndex(*prefabList);
        const EntityId rootId = inst.link.instance;

        // parts the prefab gained (or that this instance never had)
        std::unordered_set<size_t> created;
        if (!options.partial && inst.hasRoot()) {
            json folder;
            if (auto ed = (*list)[inst.root].find(kEditorKey); ed != (*list)[inst.root].end() && ed->is_object() && ed->contains("folder"))
                folder = (*ed)["folder"];
            for (const json& p : *prefabList) {
                const EntityId source = idOf(p);
                if (source == kInvalidEntity || inst.bySource.count(source) || !hasComponents(p)) continue;
                if (std::find(inst.link.removedParts.begin(), inst.link.removedParts.end(), source) != inst.link.removedParts.end()) continue;
                json entity = json::object();
                entity["id"] = nextId++;
                entity["components"] = p["components"];
                if (!folder.is_null()) entity[kEditorKey] = json{{"folder", folder}};
                PrefabLink link;
                link.asset = inst.link.asset;
                link.source = source;
                link.instance = rootId;
                writePrefabLink(entity, link);
                list->push_back(std::move(entity));
                const size_t index = list->size() - 1;
                inst.bySource[source] = index;
                inst.members.push_back(index);
                created.insert(index);
                ++result.created;
            }
        }
        std::unordered_map<EntityId, EntityId> sceneIdOf;
        for (const auto& [source, i] : inst.bySource) sceneIdOf[source] = idOf((*list)[i]);

        for (size_t i : inst.members) {
            json& entity = (*list)[i];
            const PrefabLink link = *readPrefabLink(entity);
            auto pe = pIndex.find(link.source);
            if (pe == pIndex.end()) {  // the prefab lost this part
                if (inst.hasRoot() && i == inst.root) continue;  // (the root stays: it is where the instance is)
                toDelete.push_back(i);
                reattach[idOf(entity)] = rootId;
                continue;
            }
            if (!hasComponents(entity)) continue;
            const json& theirs = (*prefabList)[pe->second]["components"];
            const json& ours = entity["components"];
            json rebuilt = theirs;
            for (const std::string& name : link.removed) rebuilt.erase(name);
            for (const auto& [name, fields] : ours.items()) {
                auto t = theirs.find(name);
                if (t == theirs.end()) {
                    if (contains(link.added, name)) rebuilt[name] = fields;  // the instance's own component
                    continue;                                               // (otherwise the prefab removed it)
                }
                if (contains(link.added, name)) {
                    rebuilt[name] = fields;
                    continue;
                }
                if (fields.is_object() && t->is_object())
                    for (const auto& [fieldName, value] : fields.items())
                        if (!t->contains(fieldName)) rebuilt[name][fieldName] = value;
            }
            for (const std::string& path : link.overrides) {
                std::string component, fieldName;
                if (!splitPath(path, component, fieldName)) continue;
                const json* value = field(ours, component, fieldName);
                auto r = rebuilt.find(component);
                if (value && r != rebuilt.end() && r->is_object()) (*r)[fieldName] = *value;
            }
            if (!created.count(i) && ownsPlacement(ours, inst.hasRoot() && i == inst.root))
                for (const char* placement : {"position", "rotation"})
                    if (const json* value = field(ours, kTransformName, placement); value && rebuilt.contains(kTransformName) && rebuilt[kTransformName].is_object())
                        rebuilt[kTransformName][placement] = *value;
            // parts hang on the entities of this instance, not on the prefab's stored ids
            if (auto a = rebuilt.find(kAttachmentName); a != rebuilt.end() && a->is_object() && !contains(link.overrides, std::string(kAttachmentName) + ".parent") &&
                                                         !contains(link.added, kAttachmentName)) {
                const json* stored = field(theirs, kAttachmentName, "parent");
                if (stored && stored->is_number_unsigned() && stored->get<EntityId>() != kInvalidEntity) {
                    auto mapped = sceneIdOf.find(stored->get<EntityId>());
                    if (mapped != sceneIdOf.end()) (*a)["parent"] = mapped->second;
                    else if (const json* current = field(ours, kAttachmentName, "parent"); current && !created.count(i)) (*a)["parent"] = *current;
                    else (*a)["parent"] = kInvalidEntity;
                }
            }
            if (rebuilt != ours) {
                entity["components"] = std::move(rebuilt);
                if (!created.count(i)) ++result.updated;
            }
        }
    }

    // parts the prefabs lost; what the scene hung on them moves to their instance's root
    if (!toDelete.empty()) {
        std::sort(toDelete.begin(), toDelete.end());
        toDelete.erase(std::unique(toDelete.begin(), toDelete.end()), toDelete.end());
        for (json& entity : *list) {
            if (!hasComponents(entity)) continue;
            auto a = entity["components"].find(kAttachmentName);
            if (a == entity["components"].end() || !a->is_object()) continue;
            auto p = a->find("parent");
            if (p == a->end() || !p->is_number_unsigned()) continue;
            auto it = reattach.find(p->get<EntityId>());
            if (it != reattach.end()) *p = it->second;
        }
        for (auto it = toDelete.rbegin(); it != toDelete.rend(); ++it) list->erase(list->begin() + static_cast<std::ptrdiff_t>(*it));
        result.deleted = static_cast<int>(toDelete.size());
    }
    result.changed = result.updated || result.created || result.deleted;
    return result;
}

std::vector<EntityId> addPrefabInstance(json& scene, AssetId asset, const json& prefab) {
    std::vector<EntityId> out;
    json* list = entitiesOf(scene);
    const json* prefabList = entitiesOf(prefab);
    if (!list || !prefabList || prefabList->empty()) return out;
    EntityId nextId = 1;
    for (const json& e : *list) nextId = std::max<EntityId>(nextId, idOf(e) + 1);
    std::unordered_map<EntityId, EntityId> fromStored;
    for (const json& p : *prefabList)
        if (hasComponents(p) && idOf(p) != kInvalidEntity) fromStored[idOf(p)] = nextId++;
    if (fromStored.empty()) return out;
    const EntityId root = fromStored[idOf((*prefabList)[0])];
    for (const json& p : *prefabList) {
        if (!hasComponents(p) || idOf(p) == kInvalidEntity) continue;
        json entity = json::object();
        entity["id"] = fromStored[idOf(p)];
        entity["components"] = p["components"];
        if (auto a = entity["components"].find(kAttachmentName); a != entity["components"].end() && a->is_object())
            if (auto parent = a->find("parent"); parent != a->end() && parent->is_number_unsigned()) {
                auto mapped = fromStored.find(parent->get<EntityId>());
                *parent = mapped != fromStored.end() ? mapped->second : kInvalidEntity;
            }
        PrefabLink link;
        link.asset = asset;
        link.source = idOf(p);
        link.instance = root;
        writePrefabLink(entity, link);
        out.push_back(entity["id"].get<EntityId>());
        list->push_back(std::move(entity));
    }
    return out;
}

std::vector<AssetId> linkedPrefabs(const json& scene) {
    std::vector<AssetId> out;
    const json* list = entitiesOf(scene);
    if (!list) return out;
    for (const json& e : *list)
        if (const auto link = readPrefabLink(e); link && link->linked() && std::find(out.begin(), out.end(), link->asset) == out.end())
            out.push_back(link->asset);
    return out;
}

std::vector<EntityId> prefabInstanceMembers(const json& scene, EntityId root) {
    std::vector<EntityId> out;
    const json* list = entitiesOf(scene);
    if (!list) return out;
    for (const Instance& inst : findInstances(*list)) {
        if (inst.link.instance != root) continue;
        out.push_back(root);
        for (size_t i : inst.members)
            if (i != inst.root) out.push_back(idOf((*list)[i]));
    }
    return out;
}

void clearPrefabOverrides(json& scene, EntityId root) {
    json* list = entitiesOf(scene);
    if (!list) return;
    for (json& e : *list) {
        auto link = readPrefabLink(e);
        if (!link || link->instance != root) continue;
        link->overrides.clear();
        link->added.clear();
        link->removed.clear();
        link->removedParts.clear();
        writePrefabLink(e, *link);
    }
}

void unpackPrefabInstance(json& scene, EntityId root) {
    json* list = entitiesOf(scene);
    if (!list) return;
    for (json& e : *list)
        if (auto link = readPrefabLink(e); link && link->instance == root) removePrefabLink(e);
}

// ---------------------------------------------------------------------------------------------- applying to a prefab

namespace {
json* prefabEntity(json& prefab, EntityId source) {
    assignIds(prefab);
    json* list = entitiesOf(prefab);
    if (!list) return nullptr;
    for (json& e : *list)
        if (idOf(e) == source && hasComponents(e)) return &e;
    return nullptr;
}
}  // namespace

bool setPrefabFieldValue(json& prefab, EntityId source, const std::string& component, const std::string& fieldName, const json& value) {
    json* e = prefabEntity(prefab, source);
    if (!e) return false;
    json& components = (*e)["components"];
    if (!components.contains(component) || !components[component].is_object()) return false;
    components[component][fieldName] = value;
    if (auto link = readPrefabLink(*e); link && link->linked() && !contains(link->added, component)) {
        const std::string path = component + "." + fieldName;
        if (!contains(link->overrides, path)) link->overrides.push_back(path);
        writePrefabLink(*e, *link);
    }
    return true;
}

bool setPrefabComponent(json& prefab, EntityId source, const std::string& component, const json& fields) {
    json* e = prefabEntity(prefab, source);
    if (!e) return false;
    (*e)["components"][component] = fields;
    if (auto link = readPrefabLink(*e); link && link->linked()) {
        link->removed.erase(std::remove(link->removed.begin(), link->removed.end(), component), link->removed.end());
        if (!contains(link->added, component)) link->added.push_back(component);
        writePrefabLink(*e, *link);
    }
    return true;
}

bool removePrefabComponent(json& prefab, EntityId source, const std::string& component) {
    json* e = prefabEntity(prefab, source);
    if (!e || !(*e)["components"].contains(component)) return false;
    (*e)["components"].erase(component);
    if (auto link = readPrefabLink(*e); link && link->linked()) {
        if (contains(link->added, component)) link->added.erase(std::remove(link->added.begin(), link->added.end(), component), link->added.end());
        else if (!contains(link->removed, component)) link->removed.push_back(component);
        writePrefabLink(*e, *link);
    }
    return true;
}

void putPrefabRootFirst(json& prefab, EntityId root) {
    json* list = entitiesOf(prefab);
    if (!list || list->empty()) return;
    size_t at = list->size();
    for (size_t i = 0; i < list->size(); ++i)
        if (root != kInvalidEntity && idOf((*list)[i]) == root) at = i;
    if (at == list->size())
        for (size_t i = 0; i < list->size() && at == list->size(); ++i)
            if (hasComponents((*list)[i]) && !(*list)[i]["components"].contains(kAttachmentName)) at = i;
    if (at == 0 || at == list->size()) return;
    json first = std::move((*list)[at]);
    list->erase(list->begin() + static_cast<std::ptrdiff_t>(at));
    list->insert(list->begin(), std::move(first));
}

// ---------------------------------------------------------------------------------------------- library

PrefabLibrary::PrefabLibrary(Locate locate, Normalize normalize) : locate_(std::move(locate)), normalize_(std::move(normalize)) {}

const json* PrefabLibrary::get(AssetId prefab) {
    if (auto it = cache_.find(prefab); it != cache_.end()) return it->second.ok ? &it->second.data : nullptr;
    if (resolving_.count(prefab)) {
        error_ = "prefab " + AssetDatabase::idToString(prefab) + " contains itself";
        return nullptr;
    }
    const fs::path file = locate_ ? locate_(prefab) : fs::path();
    if (file.empty()) {
        error_ = "prefab " + AssetDatabase::idToString(prefab) + " not found";
        return nullptr;
    }
    Entry entry;
    entry.file = file;
    std::error_code ec;
    entry.time = fs::last_write_time(file, ec);
    if (!readJson(file, entry.data, &error_)) return nullptr;
    if (!entitiesOf(entry.data)) {  // a single saved entity
        if (!hasComponents(entry.data)) {
            error_ = file.string() + ": not a prefab";
            return nullptr;
        }
        entry.data = json{{"version", kVersion}, {"entities", json::array({entry.data})}};
    }
    assignIds(entry.data);
    entry.nested = linkedPrefabs(entry.data);
    if (!entry.nested.empty()) {
        resolving_.insert(prefab);
        syncPrefabInstances(entry.data, source());
        resolving_.erase(prefab);
    }
    if (normalize_) normalize_(entry.data);
    entry.ok = true;
    auto [it, inserted] = cache_.insert_or_assign(prefab, std::move(entry));
    return &it->second.data;
}

void PrefabLibrary::forget(AssetId prefab) {
    std::unordered_set<AssetId> gone{prefab};
    bool more = true;
    while (more) {
        more = false;
        for (const auto& [id, entry] : cache_)
            if (!gone.count(id) && std::any_of(entry.nested.begin(), entry.nested.end(), [&](AssetId n) { return gone.count(n) != 0; })) {
                gone.insert(id);
                more = true;
            }
    }
    for (AssetId id : gone) cache_.erase(id);
}

std::vector<AssetId> PrefabLibrary::changedOnDisk() const {
    std::vector<AssetId> out;
    for (const auto& [id, entry] : cache_) {
        std::error_code ec;
        const auto time = fs::last_write_time(entry.file, ec);
        if (ec || time != entry.time) out.push_back(id);
    }
    return out;
}

bool PrefabLibrary::nests(AssetId outer, AssetId inner) {
    std::vector<AssetId> stack{outer};
    std::unordered_set<AssetId> seen;
    while (!stack.empty()) {
        const AssetId id = stack.back();
        stack.pop_back();
        if (id == inner) return true;
        if (!seen.insert(id).second) continue;
        if (!get(id)) continue;
        auto it = cache_.find(id);
        if (it != cache_.end()) stack.insert(stack.end(), it->second.nested.begin(), it->second.nested.end());
    }
    return false;
}

PrefabSyncResult syncPrefabInstancesInFile(const fs::path& file, PrefabLibrary& prefabs, PrefabSyncOptions options, std::string* error) {
    PrefabSyncResult result;
    json data;
    if (!readJson(file, data, error)) return result;
    if (linkedPrefabs(data).empty()) return result;
    result = syncPrefabInstances(data, prefabs.source(), options);
    if (result.changed && !writeJson(file, data, error)) result.warnings.push_back("cannot write " + file.string());
    return result;
}

}  // namespace me::scene
