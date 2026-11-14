#pragma once
#include <cstdint>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// Core components (always present). C# mirrors them in Engine.Managed/Builtins
// (MultiEngine.Transform, MultiEngine.Name) with the same names and memory layout.
// Packages add their own: me.rendering (Model, lights: me/rendering/RenderComponents.h),
// me.netcode (ServerOnly, AlwaysRelevant: me/netcode/NetComponents.h), me.physics, ...

// Placement in the world. Interest management uses `position`; clients interpolate position and
// rotation (slerp) between snapshots. Both go over the unreliable channel (the rotation as
// "smallest three", 32 bits); scale changes rarely, so it goes reliably.
// Yaw / pitch / roll helpers: me/core/Math.h (quatFromYawPitchRoll, toYawPitchRoll, yawOf).
struct Transform {
    Vec3 position;
    Quat rotation;  // unit quaternion; forward is -Z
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
