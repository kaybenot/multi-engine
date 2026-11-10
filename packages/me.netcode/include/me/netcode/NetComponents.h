#pragma once
// Components of package me.netcode that steer replication.
#include <cstdint>

#include "me/world/ComponentRegistry.h"

namespace me {

// Marker: the entity exists only on the server (spawners, player starts, triggers, ...).
// It keeps its Transform for the editor, but is never sent to clients.
struct ServerOnly {
    uint8_t reserved = 0;
};

// Marker: replicated to every client regardless of distance (terrain, huge static colliders,
// global objects). Use sparingly: these entities cost bandwidth for everyone.
struct AlwaysRelevant {
    uint8_t reserved = 0;
};

inline constexpr const char* kServerOnlyName = "MultiEngine.ServerOnly";
inline constexpr const char* kAlwaysRelevantName = "MultiEngine.AlwaysRelevant";


void registerNetComponents(ComponentRegistry& registry);

}  // namespace me
