#pragma once
// Components of package me.rendering: what to draw (Model) and how the scene is lit. They are
// plain data, registered on the server too (scenes and replication need them); the GPU side is
// in me.graphics / me.render.universal. C# mirrors them (MultiEngine.Model, MultiEngine.PointLight, ...).
#include <cstdint>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// What to draw for an entity: a mesh imported from the project's Assets (by asset id), and
// how to shade it: a material (.mat) or a shader graph (.shadergraph, used with its defaults).
struct Model {
    uint64_t mesh = 0;           // AssetId of a model file; 0 = placeholder cube
    uint32_t tint = 0xFFFFFFFF;  // RGBA8 (sRGB) multiplied with the mesh colors
    uint32_t flags = 0;          // ModelFlags
    uint64_t material = 0;       // AssetId of a .mat / .shadergraph; 0 = the engine's default lit material
    uint32_t layers = 1;         // rendering layers (bit mask): renderer features draw chosen layers again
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

enum class CameraProjection : uint32_t { Perspective = 0, Orthographic = 1 };

// A view of the world: the client draws what its camera entity sees, from the entity's Transform
// (looking along its forward axis, -Z). Cameras are client-side: put them in scenes as ClientOnly
// entities (Entity > Camera does that) or create them from client systems, so every player has
// their own and game code moves it (follow the player, orbit, cutscenes). With several cameras
// the one with the highest priority draws; ties go to the oldest entity. Without any camera the
// client shows "No camera".
struct Camera {
    uint32_t projection = 0;          // CameraProjection
    float fieldOfView = 60.0f;        // degrees, vertical (perspective)
    float orthographicSize = 5.0f;    // half of the view's height in meters (orthographic)
    float nearClip = 0.1f;            // meters
    float farClip = 2000.0f;
    int32_t priority = 0;             // the highest draws
    uint32_t clearColor = 0xFF241F1C; // background, RGBA8 (sRGB)
};

inline constexpr const char* kModelName = "MultiEngine.Model";
inline constexpr const char* kDirectionalLightName = "MultiEngine.DirectionalLight";
inline constexpr const char* kAmbientLightName = "MultiEngine.AmbientLight";
inline constexpr const char* kPointLightName = "MultiEngine.PointLight";
inline constexpr const char* kSpotLightName = "MultiEngine.SpotLight";
inline constexpr const char* kAreaLightName = "MultiEngine.AreaLight";
inline constexpr const char* kCameraName = "MultiEngine.Camera";

void registerRenderComponents(ComponentRegistry& registry);

}  // namespace me
