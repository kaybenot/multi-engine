#pragma once
// Components of package me.netcode that steer replication.
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {

// Marker: the entity exists only on the server (spawners, player starts, triggers, ...).
// It keeps its Transform for the editor, but is never sent to clients.
struct ServerOnly {
    uint8_t reserved = 0;
};

// Marker: the entity exists only on clients. A scene's ClientOnly entities are not created on the
// server; every client creates its own copy instead (with a local id), when it starts: cameras,
// client-side decoration, effects, UI anchors. Client code changes them freely, nothing is sent.
struct ClientOnly {
    uint8_t reserved = 0;
};

// Marker: replicated to every client regardless of distance (terrain, huge static colliders,
// global objects). Use sparingly: these entities cost bandwidth for everyone.
struct AlwaysRelevant {
    uint8_t reserved = 0;
};

inline constexpr const char* kServerOnlyName = "MultiEngine.ServerOnly";
inline constexpr const char* kAlwaysRelevantName = "MultiEngine.AlwaysRelevant";
inline constexpr const char* kClientOnlyName = "MultiEngine.ClientOnly";


void registerNetComponents(ComponentRegistry& registry);

// Scenes in a networked game: the server loads the scene without its ClientOnly entities, every
// client loads only those (with new local ids).
bool isClientOnlyEntity(const nlohmann::json& entity);    // an entity of a scene file
nlohmann::json withoutClientOnly(const nlohmann::json& scene);
// Returns the entities created; warnings: unknown components and the like.
std::vector<EntityId> loadClientOnlyEntities(World& world, const nlohmann::json& scene, std::vector<std::string>* warnings = nullptr);

}  // namespace me
