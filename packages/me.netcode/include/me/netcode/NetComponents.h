#pragma once
// Components of package me.netcode that steer replication.
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/Scene.h"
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

// Marker: part of the level that never moves and has no logic (terrain, rocks, buildings, trees).
// Never replicated: the server and every client load it from the scene themselves. The server
// keeps only static entities it simulates with (a component marked with
// ComponentRegistry::setServerStatic: colliders, terrain), clients keep all of them (with local
// ids: a static entity has no identity on the network). ClientOnly and ServerOnly win over it.
struct Static {
    uint8_t reserved = 0;
};

// How far away players see this entity (interest management), instead of the server's view
// distance (Project Settings > Network). Bigger for landmarks, bosses, big ships; smaller for
// small things nobody notices from afar (saves bandwidth). Server only: never sent.
struct Relevance {
    float radius = 0.0f;  // m; 0 = the view distance
};

// Marker: one of many (a passer-by, a zombie of a horde, a fish of a shoal). Far from a player it is sent simplified:
// its place comes a few times a second together with everybody's around it (about 4 bytes each), and that player's client
// knows only the components that make up its look (ComponentDesc::crowdLook). Closer it is an entity like any other.
// Players without a snapshot budget (a local game) always get everything. Server only: never sent.
struct CrowdMember {
    float distance = 0.0f;  // m: farther from a player than this it is simplified; 0 = Project Settings > Network > Crowds
};

inline constexpr const char* kServerOnlyName = "MultiEngine.ServerOnly";
inline constexpr const char* kAlwaysRelevantName = "MultiEngine.AlwaysRelevant";
inline constexpr const char* kClientOnlyName = "MultiEngine.ClientOnly";
inline constexpr const char* kStaticName = "MultiEngine.Static";
inline constexpr const char* kRelevanceName = "MultiEngine.Relevance";
inline constexpr const char* kCrowdMemberName = "MultiEngine.CrowdMember";

void registerNetComponents(ComponentRegistry& registry);  // + NetFidelity, HistoryShape (NetGroups.h, StateHistory.h)

// Where an entity of a scene file lives in a networked game.
enum class SceneLayer : uint8_t {
    Replicated,  // created on the server, sent to the clients that see it
    ServerOnly,  // only on the server
    ClientOnly,  // every client creates its own copy
    Static,      // loaded by both sides from the scene, never sent
};
SceneLayer sceneLayer(const nlohmann::json& entity);  // an entity of a scene file

// The server's part of a scene: without ClientOnly entities, and with only those Static entities
// that have a server-static component of `registry` (collision, terrain).
nlohmann::json serverPart(const nlohmann::json& scene, const ComponentRegistry& registry);
// Clients: creates the scene's ClientOnly and Static entities in `world` with new local ids.
// Returns the entities created; warnings: unknown components and the like (components a client
// does not know on static entities are server data and skipped silently).
std::vector<EntityId> loadClientPart(World& world, const nlohmann::json& scene, std::vector<std::string>* warnings = nullptr);
// The same parts, ready to be placed (me/assets/Scene.h, any thread): place(world, true) on a server, place(world, false)
// in a client.
scene::PreparedScene prepareServerPart(const nlohmann::json& scene, const ComponentRegistry& registry, std::vector<std::string>* warnings = nullptr);
scene::PreparedScene prepareClientPart(const nlohmann::json& scene, const ComponentRegistry& registry, std::vector<std::string>* warnings = nullptr);

}  // namespace me
