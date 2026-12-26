#include "me/assets/Scene.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetAliases.h"
#include "me/assets/AssetManager.h"
#include "me/core/Curve.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/world/Builtins.h"
#include "me/core/VirtualFiles.h"

namespace me::scene {
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

template <class T>
T load(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}
template <class T>
void store(uint8_t* p, T v) {
    std::memcpy(p, &v, sizeof(T));
}

// Below this (m) what a WorldPosition keeps next to its floats is not worth writing down.
constexpr double kPositionRest = 1e-5;

json fieldToJson(const FieldDesc& f, const uint8_t* p) {
    switch (f.kind) {
        case FieldKind::Bool: return *p != 0;
        case FieldKind::Int:
            switch (f.size) {
                case 1: return load<int8_t>(p);
                case 2: return load<int16_t>(p);
                case 4: return load<int32_t>(p);
                default: return load<int64_t>(p);
            }
        case FieldKind::UInt:
            switch (f.size) {
                case 1: return load<uint8_t>(p);
                case 2: return load<uint16_t>(p);
                case 4: return load<uint32_t>(p);
                default: return load<uint64_t>(p);
            }
        case FieldKind::Float: return f.size == 8 ? json(load<double>(p)) : json(load<float>(p));
        case FieldKind::Vec3:
            if (isWorldPosition(f)) {
                // the rest only where it is worth a file's digits: near the origin positions are written as floats
                const auto at = load<WorldPosition>(p);
                auto axis = [](float v, double exact) { return std::abs(exact - v) > kPositionRest ? json(exact) : json(v); };
                return json::array({axis(at.x, at.exactX()), axis(at.y, at.exactY()), axis(at.z, at.exactZ())});
            }
            return json::array({load<float>(p), load<float>(p + 4), load<float>(p + 8)});
        case FieldKind::Quat: return json::array({load<float>(p), load<float>(p + 4), load<float>(p + 8), load<float>(p + 12)});
        case FieldKind::Asset: return AssetDatabase::idToString(originalAsset(load<uint64_t>(p)));
        case FieldKind::String: return std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), f.size));
        case FieldKind::Curve: return curveToJson(curveOf(load<uint64_t>(p)));
        case FieldKind::Raw:
        default: {
            std::string hex;
            static const char* digits = "0123456789abcdef";
            for (uint32_t i = 0; i < f.size; ++i) {
                hex += digits[p[i] >> 4];
                hex += digits[p[i] & 15];
            }
            return hex;
        }
    }
}

bool jsonToField(const FieldDesc& f, const json& v, uint8_t* p) {
    try {
        switch (f.kind) {
            case FieldKind::Bool: *p = v.get<bool>() ? 1 : 0; return true;
            case FieldKind::Int:
                switch (f.size) {
                    case 1: store(p, v.get<int8_t>()); break;
                    case 2: store(p, v.get<int16_t>()); break;
                    case 4: store(p, v.get<int32_t>()); break;
                    default: store(p, v.get<int64_t>()); break;
                }
                return true;
            case FieldKind::UInt:
                switch (f.size) {
                    case 1: store(p, v.get<uint8_t>()); break;
                    case 2: store(p, v.get<uint16_t>()); break;
                    case 4: store(p, v.get<uint32_t>()); break;
                    default: store(p, v.get<uint64_t>()); break;
                }
                return true;
            case FieldKind::Float:
                if (f.size == 8) store(p, v.get<double>());
                else store(p, v.get<float>());
                return true;
            case FieldKind::Vec3:
                if (!v.is_array() || v.size() != 3) return false;
                if (isWorldPosition(f)) {
                    WorldPosition at = WorldPosition::at(v[0].get<double>(), v[1].get<double>(), v[2].get<double>());
                    for (float* r : {&at.rest.x, &at.rest.y, &at.rest.z})
                        if (std::abs(*r) <= kPositionRest) *r = 0;
                    store(p, at);
                    return true;
                }
                for (int i = 0; i < 3; ++i) store(p + i * 4, v[i].get<float>());
                return true;
            case FieldKind::Quat: {
                if (v.is_object()) {  // {"yaw": degrees, "pitch": degrees, "roll": degrees} (tools, hand-written files)
                    constexpr float k = 3.14159265f / 180.0f;
                    const Quat q = quatFromYawPitchRoll(v.value("yaw", 0.0f) * k, v.value("pitch", 0.0f) * k, v.value("roll", 0.0f) * k);
                    std::memcpy(p, &q, sizeof(q));
                    return true;
                }
                if (!v.is_array() || v.size() != 4) return false;
                Quat q{v[0].get<float>(), v[1].get<float>(), v[2].get<float>(), v[3].get<float>()};
                // Only what is not of unit length yet: normalizing again moves the last digits, so a scene would change
                // each time it is loaded (and undo would not bring back quite the same scene).
                if (!(std::abs(dot(q, q) - 1.0f) < 1e-6f)) q = normalize(q);
                std::memcpy(p, &q, sizeof(q));
                return true;
            }
            case FieldKind::Asset: store(p, AssetDatabase::idFromString(v.get<std::string>())); return true;
            case FieldKind::String: {
                std::string s = v.get<std::string>();
                std::memset(p, 0, f.size);
                std::memcpy(p, s.data(), std::min<size_t>(s.size(), f.size - 1));
                return true;
            }
            case FieldKind::Curve: {
                Curve curve;
                if (!curveFromJson(v, curve)) return false;
                store(p, internCurve(std::move(curve)));
                return true;
            }
            case FieldKind::Raw:
            default: {
                std::string hex = v.get<std::string>();
                if (hex.size() != f.size * 2) return false;
                auto nibble = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
                for (uint32_t i = 0; i < f.size; ++i) p[i] = static_cast<uint8_t>(nibble(hex[i * 2]) << 4 | nibble(hex[i * 2 + 1]));
                return true;
            }
        }
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

json fieldValue(const FieldDesc& field, const uint8_t* fieldData) { return fieldToJson(field, fieldData); }

bool setFieldValue(const FieldDesc& field, const json& value, uint8_t* fieldData) {
    // validate into a copy first: a half-written Vec3 or a bad hex string must not change the field
    std::vector<uint8_t> copy(fieldData, fieldData + field.size);
    if (!jsonToField(field, value, copy.data())) return false;
    std::memcpy(fieldData, copy.data(), field.size);
    return true;
}

json saveEntity(const World& world, EntityId entity, bool withId, bool skipTransient) {
    json components = json::object();
    if (const auto* list = world.componentsOf(entity)) {
        for (ComponentId c : *list) {
            const ComponentDesc& desc = world.registry().get(c);
            if (skipTransient && desc.transient) continue;
            const auto* data = static_cast<const uint8_t*>(world.get(c, entity));
            json fields = json::object();
            for (const FieldDesc& f : desc.fields) {
                if (skipTransient && (f.flags & kFieldTransient)) continue;
                fields[f.name] = fieldToJson(f, data + f.offset);
            }
            components[desc.name] = std::move(fields);
        }
    }
    json out = json::object();
    if (withId) out["id"] = entity;
    out["components"] = std::move(components);
    return out;
}

json saveWorld(const World& world, bool withIds, bool skipTransient) {
    std::vector<EntityId> ids;
    world.forEachEntity([&](EntityId e) { ids.push_back(e); });
    if (skipTransient)
        std::erase_if(ids, [&](EntityId e) {
            const auto* components = world.componentsOf(e);
            return components && std::any_of(components->begin(), components->end(), [&](ComponentId c) { return world.registry().get(c).unsaved; });
        });
    std::sort(ids.begin(), ids.end());
    json entities = json::array();
    for (EntityId e : ids) entities.push_back(saveEntity(world, e, withIds, skipTransient));
    return json{{"version", kVersion}, {"entities", std::move(entities)}};
}

namespace {

bool validEntity(const json& data) {
    return data.is_object() && data.contains("components") && data["components"].is_object();
}

EntityId storedId(const json& data) {
    auto it = data.find("id");
    if (it == data.end() || !it->is_number_unsigned()) return kInvalidEntity;
    return it->get<EntityId>();
}

// The components of a saved entity: add(description) gives the zeroed bytes of each.
template <class Add>
void readComponents(const ComponentRegistry& reg, const json& data, std::vector<std::string>* warnings, Add&& add) {
    for (const auto& [name, fields] : data["components"].items()) {
        const ComponentDesc* desc = reg.find(name);
        if (!desc) {
            if (warnings) warnings->push_back("unknown component " + name);
            continue;
        }
        uint8_t* bytes = add(*desc);
        if (!fields.is_object()) continue;
        for (const FieldDesc& f : desc->fields) {
            auto it = fields.find(f.name);
            if (it == fields.end()) continue;  // keep the default
            if (!jsonToField(f, *it, bytes + f.offset) && warnings)
                warnings->push_back("bad value for " + name + "." + f.name);
        }
        for (const auto& [fieldName, value] : fields.items()) {
            bool known = std::any_of(desc->fields.begin(), desc->fields.end(), [&](const FieldDesc& f) { return f.name == fieldName; });
            if (!known && warnings) warnings->push_back("unknown field " + name + "." + fieldName);
        }
    }
}

void fillEntity(World& world, EntityId e, const json& data, std::vector<std::string>* warnings) {
    readComponents(world.registry(), data, warnings, [&](const ComponentDesc& desc) { return static_cast<uint8_t*>(world.add(desc.id, e)); });
}

}  // namespace

EntityId loadEntity(World& world, const json& data, std::vector<std::string>* warnings, bool keepId) {
    if (!validEntity(data)) return kInvalidEntity;
    EntityId e = keepId ? storedId(data) : kInvalidEntity;
    if (e == kInvalidEntity || !world.createWithId(e)) e = world.create();
    fillEntity(world, e, data, warnings);
    return e;
}

PreparedScene::PreparedScene(const ComponentRegistry& registry, const json& scene, const Filter& wanted, std::vector<std::string>* warnings,
                             const std::function<bool(const json& entity, const std::string& warning)>& warningOf) {
    const auto list = scene.find("entities");
    if (list == scene.end() || !list->is_array()) return;
    std::vector<std::string> own;
    for (const json& data : *list) {
        if (!validEntity(data) || (wanted && !wanted(data))) continue;
        Entity e{storedId(data), static_cast<uint32_t>(components_.size()), 0};
        own.clear();
        readComponents(registry, data, warnings ? &own : nullptr, [&](const ComponentDesc& desc) -> uint8_t* {
            components_.push_back({desc.id, data_.size()});
            data_.resize(data_.size() + desc.stride);
            uint8_t* bytes = data_.data() + components_.back().at;
            if (!desc.defaults.empty()) std::memcpy(bytes, desc.defaults.data(), desc.defaults.size());  // as World::add()
            return bytes;
        });
        e.count = static_cast<uint32_t>(components_.size()) - e.first;
        entities_.push_back(e);
        for (std::string& w : own)
            if (!warningOf || warningOf(data, w)) warnings->push_back(std::move(w));
    }
}

std::vector<EntityId> PreparedScene::place(World& world, bool keepIds) const {
    std::vector<EntityId> created(entities_.size(), kInvalidEntity);
    if (keepIds)  // every stored id first, so entities without one cannot take them
        for (size_t i = 0; i < entities_.size(); ++i)
            if (const EntityId id = entities_[i].stored; id != kInvalidEntity && world.createWithId(id)) created[i] = id;
    std::unordered_map<EntityId, EntityId> fromStored;
    if (!keepIds) fromStored.reserve(entities_.size());
    for (size_t i = 0; i < entities_.size(); ++i) {
        const Entity& entity = entities_[i];
        if (created[i] == kInvalidEntity) created[i] = world.create();
        if (!keepIds && entity.stored != kInvalidEntity) fromStored[entity.stored] = created[i];
        for (uint32_t k = entity.first; k < entity.first + entity.count; ++k) {
            const Component& c = components_[k];
            std::memcpy(world.add(c.id, created[i]), data_.data() + c.at, world.registry().get(c.id).stride);
        }
    }
    if (!keepIds) remapEntityReferences(world, created, fromStored);
    return created;
}

bool loadWorld(World& world, const json& scene, std::vector<EntityId>* created, std::vector<std::string>* warnings,
               bool keepIds) {
    if (!scene.is_object() || !scene.contains("entities") || !scene["entities"].is_array()) return false;
    const json& list = scene["entities"];
    // With keepIds, reserve every stored id first so entities without one cannot take them.
    std::vector<EntityId> ids(list.size(), kInvalidEntity);
    if (keepIds) {
        for (size_t i = 0; i < list.size(); ++i) {
            EntityId id = validEntity(list[i]) ? storedId(list[i]) : kInvalidEntity;
            if (id != kInvalidEntity && world.createWithId(id)) ids[i] = id;
        }
    }
    for (size_t i = 0; i < list.size(); ++i) {
        if (!validEntity(list[i])) continue;
        EntityId e = ids[i] != kInvalidEntity ? ids[i] : world.create();
        fillEntity(world, e, list[i], warnings);
        if (created) created->push_back(e);
    }
    return true;
}

namespace {
struct UpgraderEntry {
    int toVersion;
    std::string name;
    SceneUpgrader upgrade;
};
// 3: Transform's yaw / pitch / roll (radians) became one rotation (a quaternion).
void upgradeTransformRotation(json& components) {
    auto it = components.find(kTransformName);
    if (it == components.end() || !it->is_object()) return;
    json& t = *it;
    if (t.contains("rotation")) return;
    auto angle = [&](const char* name) {
        auto a = t.find(name);
        float v = a != t.end() && a->is_number() ? a->get<float>() : 0.0f;
        if (a != t.end()) t.erase(a);
        return v;
    };
    const float yaw = angle("yaw"), pitch = angle("pitch"), roll = angle("roll");
    const Quat q = quatFromYawPitchRoll(yaw, pitch, roll);
    t["rotation"] = json::array({q.x, q.y, q.z, q.w});
}

std::vector<UpgraderEntry>& upgraders() {
    static std::vector<UpgraderEntry> list{{3, "core.transform.rotation", upgradeTransformRotation}};
    return list;
}
bool sceneLike(const json& j) { return j.is_object() && j.contains("entities") && j["entities"].is_array(); }
}  // namespace

void registerSceneUpgrader(int toVersion, std::string name, SceneUpgrader upgrade) {
    auto& list = upgraders();
    for (UpgraderEntry& e : list)
        if (e.name == name && e.toVersion == toVersion) {
            e.upgrade = std::move(upgrade);
            return;
        }
    list.push_back({toVersion, std::move(name), std::move(upgrade)});
}

void upgradeScene(json& data) {
    if (!sceneLike(data)) return;
    int version = 1;
    if (auto it = data.find("version"); it != data.end() && it->is_number_integer()) version = it->get<int>();
    if (version >= kVersion) return;
    for (int to = version + 1; to <= kVersion; ++to)
        for (const UpgraderEntry& u : upgraders()) {
            if (u.toVersion != to) continue;
            for (json& entity : data["entities"])
                if (entity.is_object() && entity.contains("components") && entity["components"].is_object()) u.upgrade(entity["components"]);
        }
    data["version"] = kVersion;
}

bool readJson(const fs::path& path, json& out, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    try {
        out = json::parse(in);
        // scenes and prefabs of older versions (also a scene inside a play / recovery file)
        if (sceneLike(out)) upgradeScene(out);
        else if (out.is_object() && out.contains("scene") && sceneLike(out["scene"])) upgradeScene(out["scene"]);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
}

bool writeJson(const fs::path& path, const json& data, std::string* error) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    // (replace: bytes in a text that are not UTF-8 must not lose the rest of the file)
    const std::string text = data.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    const auto write = [&](const fs::path& file) {
        std::ofstream out(file, std::ios::trunc);
        out << text;
        out.close();  // the last bytes go to the disk here: a full disk shows now
        return !out.fail();
    };
    // Beside it first, then in its place in one step: a crash or a full disk never leaves half a scene. (A hidden name: a
    // scan of the assets at this moment does not take it for one.)
    const fs::path target = fs::is_symlink(path, ec) ? fs::weakly_canonical(path, ec) : path;
    const fs::path temp = target.parent_path() / (fs::path(".") += target.filename() += ".tmp");
    if (write(temp)) {
        if (const fs::file_status old = fs::status(target, ec); fs::exists(old)) fs::permissions(temp, old.permissions(), ec);
        fs::rename(temp, target, ec);
        if (!ec) return true;
    }
    fs::remove(temp, ec);
    // a folder that takes no new files, or a file another program has open: over the old one, if there is room for it
    const fs::space_info space = fs::space(target.parent_path(), ec);
    const bool full = !ec && space.available < text.size();
    if (!full && write(target)) return true;
    if (error) *error = "cannot write " + path.string() + (full ? " (disk full)" : "");
    return false;
}

void remapEntityReferences(World& world, const std::vector<EntityId>& created, const std::unordered_map<EntityId, EntityId>& fromStored) {
    const ComponentRegistry& registry = world.registry();
    for (ComponentId c = 0; c < registry.count(); ++c) {
        const ComponentDesc& desc = registry.get(c);
        for (const FieldDesc& f : desc.fields) {
            if (!(f.flags & kFieldEntity) || f.size != sizeof(EntityId)) continue;
            for (EntityId e : created) {
                auto* data = static_cast<uint8_t*>(world.get(c, e));
                if (!data) continue;
                EntityId stored;
                std::memcpy(&stored, data + f.offset, sizeof(EntityId));
                if (auto it = fromStored.find(stored); it != fromStored.end()) std::memcpy(data + f.offset, &it->second, sizeof(EntityId));
            }
        }
    }
}

json saveEntityTree(const World& world, EntityId root, std::vector<EntityId>* parts) {
    json list = json::array();
    std::vector<EntityId> order{root};
    for (size_t i = 0; i < order.size() && order.size() < 4096; ++i)
        for (EntityId child : attachedTo(world, order[i]))
            if (std::find(order.begin(), order.end(), child) == order.end()) order.push_back(child);
    for (EntityId e : order) list.push_back(saveEntity(world, e, true));
    if (parts) parts->assign(order.begin() + 1, order.end());
    return json{{"entities", std::move(list)}};
}

std::vector<EntityId> loadPrefabEntities(World& world, const json& prefab, std::vector<std::string>* warnings) {
    std::vector<EntityId> created;
    std::unordered_map<EntityId, EntityId> fromStored;
    auto one = [&](const json& entity) {
        const EntityId e = loadEntity(world, entity, warnings);
        if (e == kInvalidEntity) return;
        if (const EntityId stored = storedId(entity)) fromStored[stored] = e;
        created.push_back(e);
    };
    if (prefab.contains("entities") && prefab["entities"].is_array()) {
        for (const json& entity : prefab["entities"]) one(entity);
    } else {
        one(prefab);  // a single saved entity
    }
    remapEntityReferences(world, created, fromStored);
    return created;
}

namespace {
std::atomic<PrefabSpawnObserver> g_spawnObserver{nullptr};
}  // namespace

void setPrefabSpawnObserver(PrefabSpawnObserver observer) { g_spawnObserver.store(observer); }

namespace detail {
// A .prefab file as the AssetManager keeps it.
struct PrefabAsset {
    json data;
};
}  // namespace detail

namespace {
// (core has no package object: its one loader is registered at first use and stays)
void ensurePrefabLoader() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.kind = AssetType::Prefab;
            options.label = "prefab";
            manager.registerLoader<detail::PrefabAsset>(
                [](const fs::path& file, std::string* error) -> std::shared_ptr<detail::PrefabAsset> {
                    auto asset = std::make_shared<detail::PrefabAsset>();
                    return readJson(file, asset->data, error) ? asset : nullptr;
                },
                [](const detail::PrefabAsset& asset) { return sizeof(detail::PrefabAsset) + asset.data.dump().size(); }, options);
        },
        [](AssetManager& manager) { manager.unregisterLoader<detail::PrefabAsset>(); });
    set.ensure();
}
}  // namespace

EntityId instantiatePrefab(World& world, AssetDatabase& assets, AssetId prefab, const WorldPosition& position, Quat rotation, std::string* error) {
    const AssetInfo* info = assets.find(prefab);
    if (!info || info->type != AssetType::Prefab) {
        if (error) *error = "prefab " + AssetDatabase::idToString(prefab) + " not found";
        return kInvalidEntity;
    }
    // The file is read once and shared; while a project is worked on it is looked at before every spawn (a
    // prefab saved in the editor is what the next spawn places), a built game never looks again.
    ensurePrefabLoader();
    AssetManager& manager = AssetManager::instance();
    const AssetRef<detail::PrefabAsset> ref = &assets == activeAssets() ? manager.loadFresh<detail::PrefabAsset>(prefab)
                                                                         : manager.loadFileFresh<detail::PrefabAsset>(info->path);
    const std::shared_ptr<const detail::PrefabAsset> asset = ref.get();
    if (!asset) {
        if (error) *error = ref.error();
        return kInvalidEntity;
    }
    const json* data = &asset->data;
    const std::vector<EntityId> created = loadPrefabEntities(world, *data);
    if (created.empty()) {
        if (error) *error = "malformed prefab " + info->relative;
        return kInvalidEntity;
    }
    const EntityId e = created.front();
    ComponentId tid = world.registry().idOf(kTransformName);
    auto* t = static_cast<Transform*>(world.add(tid, e));
    t->position = position;
    t->rotation = normalize(rotation);
    if (created.size() > 1) updateAttachments(world);  // the parts take their places around the root
    if (const PrefabSpawnObserver observer = g_spawnObserver.load(std::memory_order_relaxed)) observer(world, prefab);
    return e;
}

}  // namespace me::scene
