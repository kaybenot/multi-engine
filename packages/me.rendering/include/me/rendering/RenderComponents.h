#pragma once
// Components of package me.rendering: what to draw (Model) and how the scene is lit. They are
// plain data, registered on the server too (scenes and replication need them); the GPU side is
// in me.graphics / me.render.universal. C# mirrors them (MultiEngine.Model, MultiEngine.PointLight, ...).
#include <cstdint>

#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/core/Types.h"
#include "me/rendering/BlendShapes.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// What to draw for an entity: a mesh (a model imported from the project's Assets, or a built-in one) and
// how to shade it: a material (.mat), a shader graph (.shadergraph, used with its defaults) or a built-in
// material. A new Model is the built-in cube with Default Lit. 0 means "none" and is never filled in
// silently: no mesh draws nothing (the inspector warns), no material draws the error material (a magenta
// checker, with a warning in the console). Scenes saved before version 4 had 0 for the cube and for the
// model's own materials; loading them turns those into Cube and Default Lit (which draws imported models with their
// own materials, like 0 did).
struct Model {
    uint64_t mesh = static_cast<uint64_t>(BuiltinMesh::Cube);  // AssetId of a model file or a BuiltinMesh; 0 = none
    uint32_t tint = 0xFFFFFFFF;  // RGBA8 (sRGB) multiplied with the mesh colors
    uint32_t flags = 0;          // ModelFlags
    uint64_t material = static_cast<uint64_t>(BuiltinMaterial::DefaultLit);  // a .mat / .shadergraph / BuiltinMaterial; 0 = none (error material)
    uint32_t layers = 1;         // rendering layers (bit mask): renderer features draw chosen layers again
};

// An entity's own values for properties of its Model's material, without a material per entity:
// team colors, a hit flash, a dissolve amount. Up to four properties, named by their reference
// ("_BaseColor", as in the shader graph's blackboard); an empty name is an unused slot, a name the
// material does not have is ignored. Values are written as in .mat files (colors in sRGB). A slot that
// names a texture of the material takes its texture (a texture or render texture asset; 0: the
// material's own). Entities with different values are still drawn together (instancing and GPU
// culling keep working): each gets a copy of the material's values with these changed. Those with
// different textures are too where the device has texture tables (rhi::Caps::resourceTables).
// Only shader graph materials read them (the built-in Default Lit has no properties: use Model::tint).
struct MaterialValues {
    char property0[64] = {};
    float value0[4] = {0, 0, 0, 0};
    char property1[64] = {};
    float value1[4] = {0, 0, 0, 0};
    char property2[64] = {};
    float value2[4] = {0, 0, 0, 0};
    char property3[64] = {};
    float value3[4] = {0, 0, 0, 0};
    uint64_t texture0 = 0;  // AssetId, when property0 is a texture
    uint64_t texture1 = 0;
    uint64_t texture2 = 0;
    uint64_t texture3 = 0;

    static constexpr int kSlots = 4;
    const char* property(int i) const { return i == 0 ? property0 : i == 1 ? property1 : i == 2 ? property2 : property3; }
    const float* value(int i) const { return i == 0 ? value0 : i == 1 ? value1 : i == 2 ? value2 : value3; }
    uint64_t texture(int i) const { return i == 0 ? texture0 : i == 1 ? texture1 : i == 2 ? texture2 : texture3; }
};
static_assert(sizeof(MaterialValues) == 352);

// Model::flags bits. Zero is the common case, so a new model casts shadows.
enum ModelFlags : uint32_t {
    kModelNoShadowCasting = 1u << 0,  // not drawn into shadow maps (small props, effects, the sky)
    kModelPointerPasses = 1u << 1,    // the pointer reaches in-game screens behind it (the player's own hands or weapon)
};

// Light units are physical: the sun and the ambient light in lux, local lights in
// lumens, the camera's exposure in EV100 (Volume > Exposure). Scenes saved before (version 1,
// where intensity 1 meant "the sun") are converted when they are loaded.

// What a light does once the scene's light is baked (lightmaps, light probes); docs/design/base-light.md. Without a bake
// every light is live.
enum class LightMode : uint32_t {
    Live = 0,   // drawn every frame, light and shadows; only screen-space GI bounces it. It may move and change
    Mixed = 1,  // drawn every frame; its bounced light is baked. It must not move, small changes of it are fine
    Baked = 2,  // all of it is in the bake: costs nothing while the game runs, lights moving objects through light probes
};

// The sun: light coming from one direction, with no position. The entity's Transform aims it
// (yaw/pitch; the light travels along the entity's forward axis, -Z). The renderer uses the
// first one it finds; shaders read it as the "Main Light" (Shader Graph: Main Light node).
// Lights are replicated to every client regardless of distance: rotating it on the server is
// the time of day every player sees.
// Shadows: only the main light gets them (cascaded shadow maps, Project Settings > Rendering).
// With a Physically Based Sky the intensity is the sun above the atmosphere: the air makes it
// weaker and redder near the horizon, and it lights the sky.
struct DirectionalLight {
    uint32_t color = 0xFFE5F2FF;  // RGBA8 (sRGB), a slightly warm white
    float intensity = 100000.0f;  // lux (a clear day ~100000, overcast ~10000, full moon ~0.3)
    uint32_t castShadows = 1;     // 1: the main light casts shadows
    float shadowStrength = 1.0f;  // 0 = no darkening, 1 = full shadow
    uint32_t mode = 0;            // LightMode
    float cookieSize = 10.0f;     // meters: the cookie repeats every so far
    uint64_t cookie = 0;          // AssetId of a texture: a pattern over the light (leaves, clouds, a grating); it moves with the entity
    uint32_t lensFlare = 1;       // 0: never a lens flare
    float fogIntensity = 1.0f;    // how strongly volumetric fog shows the light: 0 = not at all
};

// Local lights. Their Transform places them (position; spot and area lights shine along the
// entity's forward axis, -Z). Intensity is the light's power in lumens (a candle ~13, a 60 W
// bulb ~800, a street lamp ~20000); the light fades out smoothly at `range` (nothing beyond it is
// affected, which keeps clustered lighting cheap). In daylight (EV100 ~15) only very strong
// lights show: use automatic exposure, or a darker scene, for lamps to matter.
// Unlike the sun they are ordinary positioned entities: clients receive them by distance.
// Shadows are off by default: a shadow-casting point or area light renders the scene 6 times
// (a spot light once) whenever something in its range changes.
// Where a volume has the Lens Flare effect on, every light shows one, the sun too. `lensFlare` = 0 takes it from a light that
// stands for no lamp; how a light's flare looks is the LensFlare component's.
struct PointLight {
    uint32_t color = 0xFFFFFFFF;  // RGBA8 (sRGB)
    float intensity = 1000000.0f; // lumens
    float range = 10.0f;          // meters
    uint32_t castShadows = 0;
    float shadowStrength = 1.0f;
    uint32_t mode = 0;            // LightMode
    uint64_t cookie = 0;          // AssetId of a texture: a panorama around the light, or an .ies light profile (its lamp hangs along the entity's -Y)
    uint32_t lensFlare = 1;       // 0: never a lens flare (a light without a lamp, that only brightens a place)
    float fogIntensity = 1.0f;    // how strongly volumetric fog shows the light: 0 = not at all
};

struct SpotLight {
    uint32_t color = 0xFFFFFFFF;
    float intensity = 2500000.0f; // lumens (of a point light with the same brightness in the cone)
    float range = 15.0f;
    float innerAngle = 0.35f;     // radians from the axis: full light inside
    float outerAngle = 0.55f;     // radians: no light outside, smooth in between
    uint32_t castShadows = 0;
    float shadowStrength = 1.0f;
    uint32_t mode = 0;            // LightMode
    uint64_t cookie = 0;          // AssetId of a texture: a picture over the cone, or an .ies light profile around the forward axis
    uint32_t lensFlare = 1;       // 0: never a lens flare
    float fogIntensity = 1.0f;    // how strongly volumetric fog shows the light: 0 = not at all
};

enum class AreaShape : uint32_t { Rectangle = 0, Disc = 1 };

// Light from a surface (windows, screens, panels): softer highlights than a point light.
struct AreaLight {
    uint32_t color = 0xFFFFFFFF;
    float intensity = 300000.0f;  // lumens
    float range = 15.0f;
    float width = 2.0f;           // meters (disc: diameter)
    float height = 1.0f;
    uint32_t shape = 0;           // AreaShape
    uint32_t twoSided = 0;        // 1: lights both sides
    uint32_t castShadows = 0;     // shadows from the light's center (like a point light)
    float shadowStrength = 1.0f;
    uint32_t mode = 0;            // LightMode
    uint32_t lensFlare = 1;       // 0: never a lens flare
    float fogIntensity = 1.0f;    // how strongly volumetric fog shows the light: 0 = not at all
};

// How a bake of the scene's light treats an entity. Without it: every Static entity with a model is baked with a lightmap,
// everything else is left out. Read by the editor's bake only: never replicated.
enum class LightBakingMode : uint32_t {
    Lightmap = 0,  // its own light is baked into a lightmap; it shadows others and bounces light onto them
    Probes = 1,    // it shadows and bounces in the bake, but takes its light from light probes (small or finely shaped things)
    Excluded = 2,  // the bake does not see it
};
struct LightBaking {
    uint32_t mode = 0;         // LightBakingMode
    float resolution = 1.0f;   // times the lightmap texels per meter of the bake's settings (2: twice as fine each way)
};

// What a bake does with an entity (lightBakingOf).
struct LightBakingRole {
    bool contributes = false;  // it shadows and bounces light in the bake
    bool lightmap = false;     // and has a lightmap of its own ...
    float resolution = 1.0f;   // ... this much finer than the bake's settings say
};
// isStatic: the entity has the Static marker (what moves is never baked); settings: its LightBaking, or null.
LightBakingRole lightBakingOf(bool isStatic, const LightBaking* settings);

// Light coming from everywhere (sky / horizon / ground gradient), the "Ambient" of shaders.
// A sky with "Ambient From Sky" (Volume > Visual Environment) replaces it.
struct AmbientLight {
    uint32_t skyColor = 0xFFB99678;      // RGBA8 (sRGB)
    uint32_t equatorColor = 0xFF736E69;
    uint32_t groundColor = 0xFF3A4046;
    float intensity = 100000.0f;         // lux reaching an upward surface from a sky of color 1
};

enum class CameraProjection : uint32_t { Perspective = 0, Orthographic = 1 };

// A view of the world: the client draws what its camera entity sees, from the entity's Transform
// (looking along its forward axis, -Z). Cameras are client-side: put them in scenes as ClientOnly
// entities (Entity > Camera does that) or create them from client systems, so every player has
// their own and game code moves it (follow the player, orbit, cutscenes). With several cameras
// the one with the highest priority draws; ties go to the oldest entity. Without any camera the
// client shows "No camera".
//
// Where a camera draws (docs/design/render-targets.md):
// - targetTexture: a render texture (.rendertexture asset). The camera draws into it before the screen, and
//   materials and UI images that use the texture show the picture (mirrors, monitors, minimaps). Such a camera
//   never draws on the screen and is never the active camera. renderInterval says how often it draws: every frame
//   (1), every Nth frame (a security monitor at 10 fps), or only when game code asks (0, with renderRequest: a
//   minimap redrawn when something on it changed); the texture keeps the last picture in between.
// - viewport: the part of the screen (0..1 of its width and height, from the top-left corner). The screen shows
//   the highest-priority camera whose viewport is the whole screen, and over it every camera with a smaller
//   viewport, lower priority first: split screen (two cameras with half the screen each), picture in picture.
// What a camera draws besides the objects, their materials, the lights and the sky (Camera::effects, C#: CameraEffects).
// Leaving something out makes the camera cheaper (mirrors, monitors, minimaps); a set bit never turns on what the game's
// quality level or the map has off.
enum CameraEffectBits : uint32_t {
    kCameraSunShadows = 1u << 0,         // the main light's cascades, and contact shadows
    kCameraLocalShadows = 1u << 1,       // shadows of point, spot and area lights
    kCameraAmbientOcclusion = 1u << 2,   // GTAO
    kCameraGlobalIllumination = 1u << 3, // screen-space global illumination
    kCameraReflections = 1u << 4,        // screen-space reflections
    kCameraVolumetricFog = 1u << 5,      // without: the analytic height fog
    kCameraVolumetricClouds = 1u << 6,   // without: the 2D cloud layer
    kCameraPostProcessing = 1u << 7,     // bloom, color grading, lens effects (exposure and tonemapping always run)
    kCameraDepthOfField = 1u << 8,
    kCameraMotionBlur = 1u << 9,
    kCameraAntiAliasing = 1u << 10,      // the quality level's TAA or MSAA; without: FXAA instead of them
};
// Every bit, also those of effects added later.
inline constexpr uint32_t kCameraEffectsAll = 0xFFFFFFFFu;
// Ready-made levels (C#: CameraEffects.Medium, CameraEffects.Low).
inline constexpr uint32_t kCameraEffectsMedium = kCameraSunShadows | kCameraVolumetricClouds | kCameraPostProcessing;
inline constexpr uint32_t kCameraEffectsLow = 0;

struct Camera {
    uint32_t projection = 0;          // CameraProjection
    float fieldOfView = 60.0f;        // degrees, vertical (perspective)
    float orthographicSize = 5.0f;    // half of the view's height in meters (orthographic)
    float nearClip = 0.1f;            // meters
    float farClip = 2000.0f;
    int32_t priority = 0;             // the highest draws
    uint32_t clearColor = 0xFF241F1C; // background where no sky is drawn, RGBA8 (sRGB)
    uint32_t volumeLayers = 0xFFFFFFFFu;  // which Volume layers affect this camera (bit mask)
    uint32_t volumeTrigger = 0;       // entity whose position picks local volumes (0 = the camera;
                                      // games set the local player so zones follow the character)
    float viewportX = 0.0f;           // where on the screen it draws: 0..1 of the screen from the left ...
    float viewportY = 0.0f;           // ... from the top ...
    float viewportWidth = 1.0f;       // ... and how much of its width ...
    float viewportHeight = 1.0f;      // ... and height (1, 1: the whole screen)
    uint64_t targetTexture = 0;       // AssetId of a .rendertexture it draws into instead of the screen (0: the screen)
    uint32_t renderInterval = 1;      // with a targetTexture: draws every Nth frame (1: every frame; 0: only when asked)
    uint32_t renderRequest = 0;       // with a targetTexture: a change draws it in the next frame (C#: Camera.RequestRender)
    uint32_t effects = kCameraEffectsAll;  // CameraEffectBits: what it draws of what the game's quality level allows
    float renderScale = 1.0f;         // times the quality level's render scale (0.5: half the pixels each way, scaled up)
};

// Whether a camera that draws into a render texture draws this frame (renderInterval, renderRequest): `frame` counts
// the game view's frames, `seenRequest` is the renderRequest of its last picture, `fresh` = it has no picture yet.
// Cameras with the same interval are spread over the frames by their entity id.
bool cameraRenderDue(const Camera& camera, uint32_t entity, uint64_t frame, uint32_t seenRequest, bool fresh);

// The part of the screen a camera draws (its viewport clamped into the screen): x, y, width, height in 0..1.
struct CameraViewport {
    float x = 0.0f, y = 0.0f, width = 1.0f, height = 1.0f;
    bool operator==(const CameraViewport&) const = default;
};
CameraViewport cameraViewport(const Camera& camera);
// True when the camera draws the whole screen (viewport 0, 0, 1, 1 within a tenth of a pixel of 4K).
bool cameraFillsScreen(const Camera& camera);

enum class VolumeShape : uint32_t { Global = 0, Box = 1, Sphere = 2 };

// Post-processing, sky, fog and clouds for a place (or everywhere): the entity's volume profile
// (.volume asset) overrides parameters of effects; cameras blend every volume that reaches them,
// lower priority first. Global volumes apply everywhere; box and sphere volumes inside their
// shape (scaled by the Transform; box rotated with it) and fading out over blendDistance.
// Volumes are usually ClientOnly scene entities (Entity > Volume). A volume that the server owns
// is replicated to every client: change its weight on the server for weather everyone sees.
struct Volume {
    uint32_t shape = 0;               // VolumeShape
    Vec3 size{10.0f, 10.0f, 10.0f};   // Box: full size in meters; Sphere: x = radius
    float blendDistance = 0.0f;       // meters outside the shape over which it fades out
    float weight = 1.0f;              // 0..1
    float priority = 0.0f;            // higher wins (applied later)
    uint64_t profile = 0;             // AssetId of a .volume
    uint32_t layers = 1;              // bit mask matched against Camera::volumeLayers
};

// A box of volumetric fog (shown when the camera's volumes enable Fog > Volumetric): mist in a
// valley, smoke in a room, dust in a sunbeam. The Transform places, rotates and scales it.
struct LocalFogVolume {
    Vec3 size{10.0f, 4.0f, 10.0f};    // meters
    uint32_t albedo = 0xFFFFFFFF;     // RGBA8 (sRGB): color of scattered light
    float meanFreePath = 20.0f;       // meters: smaller = thicker
    float blendDistance = 2.0f;       // meters: soft edges inside the box
    float noiseIntensity = 0.0f;      // 0..1: patchy
    float noiseScale = 4.0f;          // meters
    Vec3 noiseScroll{0.3f, 0.0f, 0.1f};  // m/s
};

/// When a reflection probe takes its picture (ReflectionProbe::mode).
enum class ReflectionProbeMode : uint32_t {
    Baked = 0,     ///< in the editor, into a .reflectionprobe file: costs nothing while the game runs. Without a file: once, when it is first seen
    OnDemand = 1,  ///< in the game when it is first seen, then whenever refreshRequest changes (C#: ReflectionProbe.RequestRefresh) or it moves
    Live = 2,      ///< in the game, again and again
};

/// What shiny surfaces in a box reflect (docs/design/reflection-probes.md): the surroundings of one place in it, stretched to
/// the box so that walls, windows and floors appear where they are. The Transform places, rotates and scales the box; make it
/// the size of the room. Screen-space reflections go first where they find something, the sky fills what the probe saw of it
/// and everything outside of probes. The brightness follows the light of the place a surface is in where that light is known
/// (screen-space GI, light probes, lightmaps).
struct ReflectionProbe {
    Vec3 size{10.0f, 4.0f, 10.0f};     // meters: the box, up to the walls of the room
    Vec3 captureOffset{0, 0, 0};       // meters from the middle of the box (along its axes): where the picture is taken
    float blendDistance = 0.25f;       // meters outside the box over which the probe fades out
    uint32_t boxProjection = 1;        // stretched to the box; 0: as if everything were far away (outdoors)
    float intensity = 1.0f;            // a multiplier
    float brightnessAdaptation = 1.0f; // 0..1: how much its brightness follows the light of the place a surface is in
    int32_t priority = 0;              // where boxes overlap the higher one covers the others; the same: the smaller box
    float drawDistance = 100.0f;       // meters from the camera to the box beyond which it is not shown; 0: always shown
    uint32_t mode = 0;                 // ReflectionProbeMode
    uint32_t refreshRequest = 0;       // a change takes a new picture, in every mode
    uint64_t baked = 0;                // AssetId of the .reflectionprobe file
};

/// A picture thrown onto whatever surfaces are in its box (docs/design/decals.md): dirt, cracks, blood, markings. The
/// Transform places, rotates and scales the box; the picture goes along its forward axis (-Z), its top towards the up axis.
/// The material gives the picture: the maps and values of Standard Lit are read by their names (_BaseMap, _NormalMap,
/// _OrmMap, ...), a graph's own nodes do not run.
struct Decal {
    Vec3 size{1.0f, 1.0f, 0.5f};     // meters: width, height, and how deep the box reaches (half in front, half behind)
    uint32_t color = 0xFFFFFFFF;     // RGBA8 (sRGB), multiplied with the material's color
    float opacity = 1.0f;            // 0..1
    float emission = 1.0f;           // a multiplier of the material's emission; 0: none
    uint32_t affectsColor = 1;       // the surface's color becomes the decal's
    uint32_t affectsNormal = 1;      // the decal's normal map bends the surface's normal
    uint32_t affectsSmoothness = 1;  // smoothness and metallic become the decal's
    float maxAngle = 80.0f;          // degrees between the surface and the picture's plane beyond which nothing is shown (fades before); 180: all
    float depthFade = 0.25f;         // 0..1: the part of the box's depth over which the decal fades out towards both ends
    float drawDistance = 100.0f;     // meters from the camera beyond which it is not shown; 0: always shown
    int32_t priority = 0;            // the higher one covers the others
    uint32_t layers = 0xFFFFFFFF;    // which objects get it (matched against Model::layers)
    uint64_t material = 0;           // AssetId of a .mat / .shadergraph; 0 = none (shown in magenta)
};

/// Next to a light: how the Lens Flare effect of volumes shows it (docs/design/lens-flares.md). Works also where the effect
/// is set to lights with this component only. The light's own `lensFlare` = 0 wins over it.
struct LensFlare {
    float intensity = 1.0f;  // a multiplier; 0: this light shows none (a light that only fills a room)
    float size = 0.1f;       // meters: how big the lamp is. The flare fades while something covers this much of it (directional lights: not used)
    uint64_t look = 0;       // AssetId of a .lensflare; 0: the effect's
};

inline constexpr const char* kModelName = "MultiEngine.Model";
inline constexpr const char* kMaterialValuesName = "MultiEngine.MaterialValues";
inline constexpr const char* kDirectionalLightName = "MultiEngine.DirectionalLight";
inline constexpr const char* kAmbientLightName = "MultiEngine.AmbientLight";
inline constexpr const char* kPointLightName = "MultiEngine.PointLight";
inline constexpr const char* kSpotLightName = "MultiEngine.SpotLight";
inline constexpr const char* kAreaLightName = "MultiEngine.AreaLight";
inline constexpr const char* kLightBakingName = "MultiEngine.LightBaking";
inline constexpr const char* kCameraName = "MultiEngine.Camera";
inline constexpr const char* kVolumeName = "MultiEngine.Volume";
inline constexpr const char* kLocalFogVolumeName = "MultiEngine.LocalFogVolume";
inline constexpr const char* kReflectionProbeName = "MultiEngine.ReflectionProbe";
inline constexpr const char* kDecalName = "MultiEngine.Decal";
inline constexpr const char* kLensFlareName = "MultiEngine.LensFlare";

void registerRenderComponents(ComponentRegistry& registry);

struct Transform;
// How much a volume counts at a world position (0..1, its weight included): 1 inside the shape,
// fading to 0 over blendDistance outside it; global volumes count everywhere.
float volumeWeight(const Volume& volume, const Transform& transform, Vec3 position);

}  // namespace me
