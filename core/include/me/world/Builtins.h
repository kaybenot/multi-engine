#pragma once
#include <cstdint>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// Core components (always present). C# mirrors them in Engine.Managed/Builtins
// (MultiEngine.Transform, MultiEngine.Name) with the same names and memory layout.
// Packages add their own: me.rendering (Model, lights: me/rendering/RenderComponents.h),
// me.netcode (ServerOnly, AlwaysRelevant: me/netcode/NetComponents.h), me.physics, ...

// Placement in the world. Interest management uses `position`; clients interpolate
// position/yaw between snapshots. pitch/roll/scale change rarely, so they go reliably.
struct Transform {
    Vec3 position;
    float yaw = 0.0f;    // radians, around +Y
    float pitch = 0.0f;  // radians, around +X (applied after yaw)
    float roll = 0.0f;   // radians, around +Z
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// Editor/debug name. Never sent to clients.
struct Name {
    char text[48] = {};
};

inline constexpr const char* kTransformName = "MultiEngine.Transform";
inline constexpr const char* kNameName = "MultiEngine.Name";

// World bounds used for position quantization: +/- 16 km, 24 bits per axis (~2 mm).
inline constexpr float kWorldExtent = 16384.0f;

// Registers the core components (Transform, Name). Packages add theirs.
void registerBuiltins(ComponentRegistry& registry);

}  // namespace me
