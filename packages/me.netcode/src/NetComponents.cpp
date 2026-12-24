#include "me/netcode/NetComponents.h"
#include "me/netcode/NetGroups.h"
#include "me/netcode/StateHistory.h"

#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"

namespace me {

void registerNetComponents(ComponentRegistry& registry) {
    registry.add<ServerOnly>(kServerOnlyName, {});
    registry.add<ClientOnly>(kClientOnlyName, {});
    registry.add<Static>(kStaticName, {});
    registry.add<Relevance>(kRelevanceName, {ME_FIELD(Relevance, radius, Float, None)});
    registry.add<CrowdMember>(kCrowdMemberName, {ME_FIELD(CrowdMember, distance, Float, None)});

    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kServerOnlyName, "Network");
    registry.setCategory(kClientOnlyName, "Network");
    registry.setCategory(kStaticName, "Network");
    registry.setCategory(kRelevanceName, "Network");
    registry.setCategory(kCrowdMemberName, "Network");
    registry.setCategory(kAlwaysRelevantName, "Network");
    // fast interactions (docs/design/realtime-interactions.md): server only, never sent (no schema change)
    registry.add<NetFidelity>(kNetFidelityName, {ME_FIELD(NetFidelity, reach, Float, None)});
    registry.add<HistoryShape>(kHistoryShapeName, {ME_FIELD(HistoryShape, radius, Float, None), ME_FIELD(HistoryShape, height, Float, None),
                                                   ME_FIELD(HistoryShape, offset, Vec3, None)});
    registry.setCategory(kNetFidelityName, "Network");
    registry.setCategory(kHistoryShapeName, "Network");
}

namespace {
const nlohmann::json* componentsOf(const nlohmann::json& entity) {
    if (!entity.is_object()) return nullptr;
    auto it = entity.find("components");
    return it != entity.end() && it->is_object() ? &*it : nullptr;
}
}  // namespace

SceneLayer sceneLayer(const nlohmann::json& entity) {
    const nlohmann::json* components = componentsOf(entity);
    if (!components) return SceneLayer::Replicated;
    if (components->contains(kClientOnlyName)) return SceneLayer::ClientOnly;
    if (components->contains(kServerOnlyName)) return SceneLayer::ServerOnly;
    if (components->contains(kStaticName)) return SceneLayer::Static;
    return SceneLayer::Replicated;
}

nlohmann::json serverPart(const nlohmann::json& scene, const ComponentRegistry& registry) {
    nlohmann::json out = scene;
    auto it = out.find("entities");
    if (it == out.end() || !it->is_array()) return out;
    auto neededByServer = [&](const nlohmann::json& entity) {
        for (const auto& [name, value] : componentsOf(entity)->items())
            if (const ComponentDesc* desc = registry.find(name); desc && desc->serverStatic) return true;
        return false;
    };
    nlohmann::json kept = nlohmann::json::array();
    for (auto& e : *it) {
        const SceneLayer layer = sceneLayer(e);
        if (layer == SceneLayer::ClientOnly || (layer == SceneLayer::Static && !neededByServer(e))) continue;
        kept.push_back(std::move(e));
    }
    *it = std::move(kept);
    return out;
}

std::vector<EntityId> loadClientPart(World& world, const nlohmann::json& scene, std::vector<std::string>* warnings) {
    std::vector<EntityId> created;
    auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return created;
    std::vector<std::string> own;
    std::unordered_map<EntityId, EntityId> fromStored;  // they get new ids: what they refer to in each other follows
    for (const auto& e : *it) {
        const SceneLayer layer = sceneLayer(e);
        if (layer != SceneLayer::ClientOnly && layer != SceneLayer::Static) continue;
        own.clear();
        const EntityId id = scene::loadEntity(world, e, &own, false);  // a new local id
        if (id != kInvalidEntity) {
            created.push_back(id);
            if (auto stored = e.find("id"); stored != e.end() && stored->is_number_unsigned()) fromStored[stored->get<EntityId>()] = id;
        }
        if (!warnings) continue;
        for (std::string& w : own)  // server components of static entities are not the client's business
            if (layer != SceneLayer::Static || w.rfind("unknown component ", 0) != 0) warnings->push_back(std::move(w));
    }
    scene::remapEntityReferences(world, created, fromStored);
    return created;
}

}  // namespace me
