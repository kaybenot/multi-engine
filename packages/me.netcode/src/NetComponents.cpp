#include "me/netcode/NetComponents.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"

namespace me {

void registerNetComponents(ComponentRegistry& registry) {
    registry.add<ServerOnly>(kServerOnlyName, {});
    registry.add<ClientOnly>(kClientOnlyName, {});

    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
}

bool isClientOnlyEntity(const nlohmann::json& entity) {
    if (!entity.is_object()) return false;
    auto components = entity.find("components");
    return components != entity.end() && components->is_object() && components->contains(kClientOnlyName);
}

nlohmann::json withoutClientOnly(const nlohmann::json& scene) {
    nlohmann::json out = scene;
    if (auto it = out.find("entities"); it != out.end() && it->is_array()) {
        nlohmann::json kept = nlohmann::json::array();
        for (const auto& e : *it)
            if (!isClientOnlyEntity(e)) kept.push_back(e);
        *it = std::move(kept);
    }
    return out;
}

std::vector<EntityId> loadClientOnlyEntities(World& world, const nlohmann::json& scene, std::vector<std::string>* warnings) {
    std::vector<EntityId> created;
    auto it = scene.find("entities");
    if (it == scene.end() || !it->is_array()) return created;
    for (const auto& e : *it) {
        if (!isClientOnlyEntity(e)) continue;
        const EntityId id = scene::loadEntity(world, e, warnings, false);  // a new local id
        if (id != kInvalidEntity) created.push_back(id);
    }
    return created;
}

}  // namespace me
