#pragma once
#include <cstdint>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// Engine-level components (always present). C# mirrors them in Engine.Managed/Builtins
// (MultiEngine.Transform, MultiEngine.Model, ...) with the same names and memory layout.
// Modules add their own (physics: me/physics/PhysicsComponents.h).

// Placement in the world. Interest management uses `position`; clients interpolate
// position/yaw between snapshots. pitch/roll/scale change rarely, so they go reliably.
struct Transform {
    Vec3 position;
    float yaw = 0.0f;    // radians, around +Y
    float pitch = 0.0f;  // radians, around +X (applied after yaw)
    float roll = 0.0f;   // radians, around +Z
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// What to draw for an entity: a mesh imported from the project's Assets (by asset id).
struct Model {
    uint64_t mesh = 0;           // AssetId of a model file; 0 = placeholder cube
    uint32_t tint = 0xFFFFFFFF;  // RGBA8 multiplied with the mesh colors
    uint32_t flags = 0;
};

// Marker: the entity exists only on the server (spawners, player starts, triggers, ...).
// It keeps its Transform for the editor, but is never sent to clients.
struct ServerOnly {
    uint8_t reserved = 0;
};

// Editor/debug name. Never sent to clients.
struct Name {
    char text[48] = {};
};

// Marker: replicated to every client regardless of distance (terrain, huge static colliders,
// global objects). Use sparingly: these entities cost bandwidth for everyone.
struct AlwaysRelevant {
    uint8_t reserved = 0;
};

inline constexpr const char* kTransformName = "MultiEngine.Transform";
inline constexpr const char* kModelName = "MultiEngine.Model";
inline constexpr const char* kNameName = "MultiEngine.Name";
inline constexpr const char* kServerOnlyName = "MultiEngine.ServerOnly";
inline constexpr const char* kAlwaysRelevantName = "MultiEngine.AlwaysRelevant";

// World bounds used for position quantization: +/- 16 km, 24 bits per axis (~2 mm).
inline constexpr float kWorldExtent = 16384.0f;

void registerBuiltins(ComponentRegistry& registry);

}  // namespace me
