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

namespace {
bool serverWants(const nlohmann::json& entity, const ComponentRegistry& registry) {
    const SceneLayer layer = sceneLayer(entity);
    if (layer == SceneLayer::ClientOnly) return false;
    if (layer != SceneLayer::Static) return true;
    for (const auto& [name, value] : componentsOf(entity)->items())
        if (const ComponentDesc* desc = registry.find(name); desc && desc->serverStatic) return true;
    return false;
}
}  // namespace

nlohmann::json serverPart(const nlohmann::json& scene, const ComponentRegistry& registry) {
    nlohmann::json out = scene;
    auto it = out.find("entities");
    if (it == out.end() || !it->is_array()) return out;
    nlohmann::json kept = nlohmann::json::array();
    for (auto& e : *it)
        if (serverWants(e, registry)) kept.push_back(std::move(e));
    *it = std::move(kept);
    return out;
}

scene::PreparedScene prepareServerPart(const nlohmann::json& scene, const ComponentRegistry& registry, std::vector<std::string>* warnings) {
    return scene::PreparedScene(registry, scene, [&](const nlohmann::json& e) { return serverWants(e, registry); }, warnings);
}

scene::PreparedScene prepareClientPart(const nlohmann::json& scene, const ComponentRegistry& registry, std::vector<std::string>* warnings) {
    return scene::PreparedScene(
        registry, scene,
        [](const nlohmann::json& e) {
            const SceneLayer layer = sceneLayer(e);
            return layer == SceneLayer::ClientOnly || layer == SceneLayer::Static;
        },
        warnings,
        [](const nlohmann::json& e, const std::string& w) {  // server components of static entities are not the client's business
            return sceneLayer(e) != SceneLayer::Static || w.rfind("unknown component ", 0) != 0;
        });
}

std::vector<EntityId> loadClientPart(World& world, const nlohmann::json& scene, std::vector<std::string>* warnings) {
    return prepareClientPart(scene, world.registry(), warnings).place(world, false);
}

}  // namespace me
