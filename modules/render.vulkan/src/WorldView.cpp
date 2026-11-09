#include "me/render/WorldView.h"

#include "me/replication/ClientHost.h"

namespace me::render {

void collectDrawItems(const World& world, SceneRenderer& renderer, const ClientHost* client, std::vector<DrawItem>& out) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId modelId = reg.idOf(kModelName);
    const ComponentId colliderId = reg.idOf(kColliderName);
    if (transformId == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(transformId)) {
        const Model* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr;
        if (!model && colliderId != kInvalidComponent && world.has(colliderId, e)) continue;  // collision only: invisible
        Transform t = *static_cast<const Transform*>(world.get(transformId, e));
        if (client) client->sampleTransform(e, t);
        out.push_back(makeDrawItem(renderer, t, model));
    }
}

EntityId findOwnEntity(const World& world, const ClientHost& client) {
    if (client.id() == kNoClient) return kInvalidEntity;
    const ComponentId transformId = world.registry().idOf(kTransformName);
    if (transformId == kInvalidComponent) return kInvalidEntity;
    for (EntityId e : world.entitiesWith(transformId))
        if (world.owner(e) == client.id()) return e;
    return kInvalidEntity;
}

}  // namespace me::render
