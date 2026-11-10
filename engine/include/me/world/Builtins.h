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

// What to draw for an entity: a mesh imported from the project's Assets (by asset id), and
// how to shade it: a material (.mat) or a shader graph (.shadergraph, used with its defaults).
struct Model {
    uint64_t mesh = 0;           // AssetId of a model file; 0 = placeholder cube
    uint32_t tint = 0xFFFFFFFF;  // RGBA8 (sRGB) multiplied with the mesh colors
    uint32_t flags = 0;          // ModelFlags
    uint64_t material = 0;       // AssetId of a .mat / .shadergraph; 0 = the engine's default lit material
};

// Model::flags bits. Zero is the common case, so a new model casts shadows.
enum ModelFlags : uint32_t {
    kModelNoShadowCasting = 1u << 0,  // not drawn into shadow maps (small props, effects, the sky)
};

// The sun: light coming from one direction, with no position. The entity's Transform aims it
// (yaw/pitch; the light travels along the entity's forward axis, -Z). The renderer uses the
// first one it finds; shaders read it as the "Main Light" (Shader Graph: Main Light node).
// Lights are replicated to every client regardless of distance.
// Shadows: only the main light gets them (cascaded shadow maps, Project Settings > Rendering).
struct DirectionalLight {
    uint32_t color = 0xFFE5F2FF;  // RGBA8 (sRGB), a slightly warm white
    float intensity = 1.0f;
    uint32_t castShadows = 1;     // 1: the main light casts shadows
    float shadowStrength = 1.0f;  // 0 = no darkening, 1 = full shadow
};

// Local lights. Their Transform places them (position; spot and area lights shine along the
// entity's forward axis, -Z). Intensity 1 is roughly "the sun" one meter away; the light fades
// out smoothly at `range` (nothing beyond it is affected, which keeps clustered lighting cheap).
// Unlike the sun they are ordinary positioned entities: clients receive them by distance.
// Shadows are off by default: a shadow-casting point or area light renders the scene 6 times
// (a spot light once) whenever something in its range changes.
struct PointLight {
    uint32_t color = 0xFFFFFFFF;  // RGBA8 (sRGB)
    float intensity = 1.0f;
    float range = 10.0f;          // meters
    uint32_t castShadows = 0;
    float shadowStrength = 1.0f;
};

struct SpotLight {
    uint32_t color = 0xFFFFFFFF;
    float intensity = 2.0f;
    float range = 15.0f;
    float innerAngle = 0.35f;     // radians from the axis: full light inside
    float outerAngle = 0.55f;     // radians: no light outside, smooth in between
    uint32_t castShadows = 0;
    float shadowStrength = 1.0f;
};

enum class AreaShape : uint32_t { Rectangle = 0, Disc = 1 };

// Light from a surface (windows, screens, panels): softer highlights than a point light.
struct AreaLight {
    uint32_t color = 0xFFFFFFFF;
    float intensity = 1.0f;
    float range = 15.0f;
    float width = 2.0f;           // meters (disc: diameter)
    float height = 1.0f;
    uint32_t shape = 0;           // AreaShape
    uint32_t twoSided = 0;        // 1: lights both sides
    uint32_t castShadows = 0;     // shadows from the light's center (like a point light)
    float shadowStrength = 1.0f;
};

// Light coming from everywhere (sky / horizon / ground gradient), the "Ambient" of shaders.
struct AmbientLight {
    uint32_t skyColor = 0xFFB99678;      // RGBA8 (sRGB)
    uint32_t equatorColor = 0xFF736E69;
    uint32_t groundColor = 0xFF3A4046;
    float intensity = 1.0f;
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
inline constexpr const char* kDirectionalLightName = "MultiEngine.DirectionalLight";
inline constexpr const char* kAmbientLightName = "MultiEngine.AmbientLight";
inline constexpr const char* kPointLightName = "MultiEngine.PointLight";
inline constexpr const char* kSpotLightName = "MultiEngine.SpotLight";
inline constexpr const char* kAreaLightName = "MultiEngine.AreaLight";

// World bounds used for position quantization: +/- 16 km, 24 bits per axis (~2 mm).
inline constexpr float kWorldExtent = 16384.0f;

void registerBuiltins(ComponentRegistry& registry);

}  // namespace me
