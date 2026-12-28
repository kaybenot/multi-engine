#pragma once
// What a caller hands the scene renderer and gets back from it: draw items, lights, the view, statistics, the
// loaders of its files. (me/render/SceneRenderer.h says how they are drawn.)
#include <algorithm>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/VfxEffect.h"
#include "me/render/ProbeGrid.h"
#include "me/render/RenderGraph.h"
#include "me/render/RendererExtension.h"
#include "me/render/RendererFeature.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"
#include "me/rendering/Environment.h"
#include "me/rendering/ReflectionProbe.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
class AssetDatabase;
struct MaterialValues;  // me/rendering/RenderComponents.h
}

namespace me::render {

// A tint of SceneInstance: four bytes, red in the lowest (Model::tint has the same layout).
inline uint32_t packTint(float r, float g, float b, float a = 1.0f) {
    auto byte = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return byte(r) | (byte(g) << 8) | (byte(b) << 16) | (byte(a) << 24);
}
inline float tintChannel(uint32_t tint, int channel) { return static_cast<float>((tint >> (channel * 8)) & 255u) / 255.0f; }
inline uint32_t multiplyTints(uint32_t a, uint32_t b) {
    if (a == 0xFFFFFFFFu) return b;
    if (b == 0xFFFFFFFFu) return a;
    return packTint(tintChannel(a, 0) * tintChannel(b, 0), tintChannel(a, 1) * tintChannel(b, 1), tintChannel(a, 2) * tintChannel(b, 2),
                    tintChannel(a, 3) * tintChannel(b, 3));
}

struct SceneInstance {
    float position[3];
    float yaw;
    float scale[3];
    float pitch;
    uint32_t tint = 0xFFFFFFFFu;  // sRGB, multiplied with vertex colors (packTint)
    uint32_t light;   // set by the renderer: where the object's own light is (DrawItem::light; shaders/lib/me_baselight.slang)
    uint32_t layers;  // set by the renderer: DrawItem::layers, for the decals on it (0: it gets none)
    uint32_t spare;
    float roll;
    float highlight;  // 0..1, selection glow
    float pad[1];     // set by the renderer (the item's MaterialValues: first float4 of them + 1)
    float wind;       // how much the wind moves it (0: not at all, 1: like a tree), bent from its position up
};
static_assert(sizeof(SceneInstance) == 64);

using MeshHandle = uint32_t;      // 0 = built-in cube
using MaterialHandle = uint32_t;  // 0 = the default lit material (vertex colors x tint)
using ShaderHandle = uint32_t;    // 0 = the default shader
using TextureHandle = uint32_t;   // 0..3 = built-in white, black, gray, flat normal

// Where an object's own light comes from (ME_BASE_* in shaders/lib/me_baselight.slang).
enum class SurfaceLightSource : uint8_t {
    Harmonics = 1,  // the same light over the whole object, by direction
    Lightmap = 2,   // a place in the lightmaps an extension brings (RendererExtension::lightmaps), read with the mesh's second uv
};

// A layer of the lightmaps an object is on, and its place there: uv = MeshVertex::lightUv x scale + offset.
struct LightmapPlace {
    float scale[2] = {1, 1}, offset[2] = {0, 0};
    int light = -1;      // layer of ExtensionLightmaps::light; -1: no light, only how open the place is (then the sky lights it)
    int direction = -1;  // layer of ExtensionLightmaps::data with the directions and the openness; -1: the same light for every normal
    int mask = -1;       // layer of ExtensionLightmaps::data with the shadow mask (SceneLight::maskChannel); -1: none
    float weight = 1.0f; // the weights of an object's places add up to 1
};

// The light from its surroundings an object brings along, instead of the sky's: what a bake or light probes found for
// it. Every place that asks for the surface's base light then gets this (materials, screen-space GI).
struct SurfaceLight {
    SurfaceLightSource source = SurfaceLightSource::Harmonics;
    // It holds everything that does not move, bounces and the occlusion of near objects included: screen-space GI adds
    // only what other objects change. False: it brings the near surroundings itself, this fills what it cannot see.
    bool complete = false;
    float strength = 1.0f;
    // Harmonics: rgb (linear) of L0 and L1 (y, z, x) of the irradiance / pi in every direction, in nits (what a white surface
    // facing that way shows), with the usual normalization: a light of c from everywhere is L0 = c / 0.282095.
    float harmonics[4][3] = {};
    // Lightmap: up to four places mixed (two sets, each its page and the page's small version while the page comes).
    LightmapPlace maps[4];
    uint32_t mapCount = 0;
};

struct DrawItem {
    MeshHandle mesh = 0;
    MaterialHandle material = 0;
    SceneInstance instance{};
    Vec3 positionRest;        // what rounding instance.position left out (WorldPosition::rest): places it exactly far from the origin
    bool castShadows = true;  // drawn into shadow maps (opaque materials only)
    uint32_t layers = 1;      // rendering layers (Model::layers): renderer features and decals filter by them
    // Skinned meshes: this frame's bone palette (boneCount x 12 floats, rows of 3x4 matrices; must
    // stay valid until render() returns) and the posed mesh's bounds in model space. Null: the mesh
    // is drawn as stored. Ignored when the mesh is not skinned or has another bone count.
    const float* bones = nullptr;
    uint32_t boneCount = 0;
    Vec3 boundsMin, boundsMax;
    // A mesh whose vertices are somewhere else this frame (cloth and other soft bodies: me/rendering/DeformedMesh.h): all of
    // them, as many and in the same order as it is stored with, in model space; must stay valid until render()
    // returns. boundsMin / boundsMax are theirs. Null: as stored. With them `bones` is ignored.
    const MeshVertex* vertices = nullptr;
    uint32_t vertexCount = 0;
    // The blend shapes that are not 0 this frame (docs/design/blend-shapes.md), worked out together with the bones; must stay valid
    // until render() returns. SceneRenderer::setBlendShapes() fills them and widens boundsMin / boundsMax, which are used for items
    // with shapes too. Null: as stored. Ignored when the mesh has none, or with `vertices`.
    const ActiveBlendShape* shapes = nullptr;
    uint32_t shapeCount = 0;
    // Part of the mesh to draw (SubMesh): indexCount 0 = every index.
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    // Which of the mesh's simplified copies is drawn (0: the full mesh). The renderer chooses it for every view.
    uint32_t lod = 0;
    // The entity it comes from (0 = none): its last frame's transform gives motion vectors
    // (temporal anti-aliasing, motion blur). Items without one are treated as static.
    uint32_t entity = 0;
    // The entity's own material values (component MaterialValues; must stay valid until render()
    // returns): drawn with a copy of the material's values with these changed. Null: the material's.
    const MaterialValues* values = nullptr;
    // Its own light (must stay valid until render() returns; items may share one: it is then uploaded once).
    // Null: the light of the place, the sky.
    const SurfaceLight* light = nullptr;
    bool waitsForBake = false;  // marked for baking, but `light` does not come from a bake: shown in the Light Sources view
};

// What the last render() did. Always collected (cheap); used by the profiler, the F3 overlay and
// the performance statistics.
struct RenderStats {
    uint32_t drawCalls = 0;
    uint32_t instances = 0;
    uint64_t triangles = 0;
    uint32_t occluded = 0;       // items hidden behind others and not drawn (occlusion culling), a few frames old
    uint32_t occludedParts = 0;  // the same for parts of renderer extensions: patches of terrains
    uint32_t occludedCasters = 0;  // casters left out of cascades and local lights' tiles: hidden behind others, seen from the light (counted per map)
    float gpuMs = -1.0f;         // GPU time of the scene pass incl. shadows, a few frames old (-1 = unknown)
    // shadow pass
    uint32_t shadowCascades = 0;     // main light cascades rendered this frame
    uint32_t shadowCascadesCached = 0;  // main light cascades kept from earlier frames (CascadeUpdate::Staggered)
    uint32_t shadowViews = 0;        // local light tiles rendered this frame
    uint32_t shadowViewsCached = 0;  // local light tiles kept from earlier frames
    uint32_t shadowLights = 0;       // local lights with shadows
    uint32_t shadowDrawCalls = 0;
    uint64_t shadowTriangles = 0;
    float shadowGpuMs = -1.0f;
    // GPU skinning
    uint32_t skinnedMeshes = 0;
    uint64_t skinnedVertices = 0;
    uint32_t shapedMeshes = 0;     // of skinnedMeshes: with blend shapes (bones or not)
    uint32_t activeShapes = 0;     // shapes worked out for them
    // terrains (package me.terrain): patches the camera drew (also counted in drawCalls / triangles)
    uint32_t terrains = 0;
    uint32_t terrainPatches = 0;
    uint32_t terrainsLoading = 0;  // drawn from a coarser copy than they should be, or not yet at all
    uint64_t terrainBytes = 0;     // of their maps on the GPU
};

// Visual effects (package me.vfx): what the last render() drew (SceneRenderer::effectStats).
struct EffectStats {
    uint32_t effects = 0, systems = 0, particles = 0, lights = 0;
    uint32_t parked = 0, reused = 0;  // instances kept for reuse / reused (one-shots without allocations)
    float budgetScale = 1.0f;         // < 1: over the particle budget, far effects spawn this share
};

enum class LightType : uint8_t { Point, Spot, Rect, Disc, Directional };

// A LensFlare component next to a light (the Lens Flare effect of volumes), or a light that shows none (its lensFlare is 0).
struct LightFlare {
    bool set = false;        // the light has one
    float intensity = 1.0f;
    float size = 0.1f;       // m
    uint64_t look = 0;       // .lensflare; 0: the effect's
};

// A light other than the main directional light (linear color). intensity: lumens for point,
// spot and area lights, lux for extra directional lights.
struct SceneLight {
    uint64_t id = 0;                     // stable across frames (the entity), for shadow caching
    LightType type = LightType::Point;
    WorldPosition position;
    Vec3 direction{0, 0, -1};            // where it points (spot, area, directional)
    Vec3 right{1, 0, 0}, up{0, 1, 0};    // area: the plane's axes
    float color[3] = {1, 1, 1};
    float intensity = 1000000.0f;
    float range = 10.0f;
    float innerAngle = 0.35f;            // spot: half angles (radians)
    float outerAngle = 0.55f;
    float width = 1.0f, height = 1.0f;   // area (disc: width = diameter)
    bool twoSided = false;
    bool castShadows = false;            // point / spot / area (extra directional lights never do)
    float shadowStrength = 1.0f;
    LightMode mode = LightMode::Live;
    bool inBase = false;  // set by the renderer: a loaded bake holds it (drawn anyway: only for opaque surfaces, RendererExtension::tracesLight)
    int maskChannel = -1;                // 0-3: its channel in the shadow masks of the lightmaps (Mixed lights), -1: none
    uint64_t cookie = 0;                 // texture: the pattern it casts (not area lights); right, up: how it is turned
    float cookieSize = 10.0f;            // directional: the pattern repeats every so many meters
    int32_t patternLayer = -1;           // set by the renderer: its layer in the decals' maps, -1: none
    bool patternRound = false;           // around the light (a light profile)
    LightFlare flare;
    float fogIntensity = 1.0f;           // how strongly volumetric fog shows it: 0 = not at all, any number
};

// Sun + ambient light (linear colors). Filled from the world's DirectionalLight / AmbientLight
// components by collectLighting() (WorldView.h); these defaults are used when a scene has none.
// Intensities in lux (the ambient: reaching an upward surface from a sky of color 1).
// A LocalFogVolume (box) in the world (volumetric fog only).
struct SceneFogVolume {
    WorldPosition position;
    Vec3 right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};  // unit axes of the box
    Vec3 size{10, 4, 10};                                 // meters (scale applied)
    float albedo[3] = {1, 1, 1};                          // linear
    float meanFreePath = 20.0f;
    float blendDistance = 2.0f;
    float noiseIntensity = 0.0f;
    float noiseScale = 4.0f;
    Vec3 noiseScroll{0.3f, 0.0f, 0.1f};
};

// A visual effect (package me.vfx) in the world: a VisualEffect component or a one-shot
// (collectLighting() fills them; the package's renderer extension simulates and draws them: me.vfx/render/Vfx.h).
struct SceneEffect {
    uint64_t id = 0;          // stable while it plays: vfx::entityEffectId(), or the one-shot's id
    uint64_t asset = 0;       // the .vfx
    WorldPosition position;
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
    Vec3 scale{1, 1, 1};
    float playRate = 1.0f;
    uint32_t seed = 0;        // 0: random
    uint32_t restart = 0;     // a change starts it again
    bool stopped = false;     // spawning stopped (OnStop)
    bool paused = false;
    vfx::PropertyOverrides overrides;
    std::vector<vfx::EffectEvent> events;  // sent this frame (delivered by the first view)
    uint32_t entity = 0;      // the entity playing it (DrawItem::entity): Position: Mesh samples its model
};

// A ReflectionProbe component in the world (what shiny surfaces in a box reflect).
struct SceneReflectionProbe {
    uint64_t id = 0;                                      // stable across frames, different in every world
    uint32_t entity = 0;
    WorldPosition position;                               // the middle of the box
    Vec3 right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};  // unit axes of the box
    Vec3 size{10, 4, 10};                                 // meters (scale applied)
    Vec3 captureOffset;                                   // meters along the axes (right, up, back) from the middle
    float blendDistance = 0.25f;
    bool boxProjection = true;
    float intensity = 1.0f;
    float brightnessAdaptation = 1.0f;
    int32_t priority = 0;
    float drawDistance = 100.0f;                          // 0: always shown
    ReflectionProbeMode mode = ReflectionProbeMode::Baked;
    uint32_t refreshRequest = 0;                          // a change takes a new picture
    uint64_t baked = 0;                                   // the .reflectionprobe asset
    // Where the picture is taken.
    WorldPosition capturePosition() const { return position + right * captureOffset.x + up * captureOffset.y - forward * captureOffset.z; }
};

// A decal in the world: a Decal component, or one placed by code (PlacedDecals).
struct SceneDecal {
    WorldPosition position;                               // the middle of the box
    Vec3 right{1, 0, 0}, up{0, 1, 0};                     // unit axes of the picture; it is seen from their cross product's side
    Vec3 size{1, 1, 0.5f};                                // meters (scale applied): width, height, depth
    uint64_t material = 0;
    float color[3] = {1, 1, 1};                           // linear
    float opacity = 1.0f, emission = 1.0f;
    bool affectsColor = true, affectsNormal = true, affectsSmoothness = true;
    float maxAngle = 80.0f, depthFade = 0.25f;
    float drawDistance = 100.0f;                          // 0: always shown
    int32_t priority = 0;
    uint32_t layers = 0xFFFFFFFFu;
};

struct SceneLighting {
    Vec3 sunDirection = normalize(Vec3{0.4f, 1.0f, 0.3f});  // towards the light
    float sunColor[3] = {1.0f, 0.888f, 0.784f};
    float sunIntensity = 100000.0f;
    bool sunCastShadows = true;
    float sunShadowStrength = 1.0f;
    LightMode sunMode = LightMode::Live;
    int sunMaskChannel = -1;  // as SceneLight::maskChannel: the shadows beyond the shadow distance come from there
    uint64_t sunCookie = 0;         // texture: a pattern over the sun's light (shadows of leaves, clouds, a window's bars)
    float sunCookieSize = 10.0f;    // m
    WorldPosition sunPosition;      // where the pattern's middle is (nothing else asks where the sun is)
    Vec3 sunRight{1, 0, 0}, sunUp{0, 1, 0};
    LightFlare sunFlare;
    float sunFogIntensity = 1.0f;  // as SceneLight::fogIntensity
    // The world shows baked light: what is in it is not drawn again (lights of LightMode::Baked; the sky keeps its sun).
    // Set by whoever loaded the bake (ExtensionType::collect, after the lights). Without it every light is live.
    bool baked = false;
    bool sunBaked() const { return baked && sunMode == LightMode::Baked; }
    bool sunShadows(bool ofBaked = false) const { return sunCastShadows && sunIntensity > 0.0f && sunShadowStrength > 0.0f && (ofBaked || !sunBaked()); }
    float ambientSky[3] = {0.188f, 0.305f, 0.485f};
    float ambientEquator[3] = {0.141f, 0.156f, 0.171f};
    float ambientGround[3] = {0.061f, 0.051f, 0.042f};
    float ambientIntensity = 100000.0f;
    std::vector<SceneLight> lights;  // point / spot / area lights + every directional light after the first
    std::vector<SceneFogVolume> fogVolumes;  // LocalFogVolume components
    std::vector<SceneReflectionProbe> reflectionProbes;  // ReflectionProbe components
    // Light probes: what surfaces without light of their own, the fog and particles get from their surroundings (me/render/ProbeGrid.h;
    // world space). Packages add theirs in ExtensionType::collect.
    std::vector<ProbeVolume> probes;
    std::vector<SceneDecal> decals;                      // Decal components, then the ones placed by code, the newest last
    std::vector<SceneEffect> effects;        // VisualEffect components and one-shots (package me.vfx)
    // What renderer extensions collected (me/render/RendererExtension.h), by extension id: each its
    // own type, in world space (terrains: me.terrain, water surfaces: me.water).
    std::map<std::string, std::shared_ptr<void>> extensions;
};

// What the camera's depth buffer holds where nothing was drawn (it is reversed: 1 near, 0 far).
inline constexpr float kFarDepth = 0.0f;

// How the camera moved while its shutter was open (motion blur, docs/design/motion-blur.md).
struct CameraShutter {
    Mat4 invViewProj;             // this frame, jittered (what drew the depth)
    Mat4 viewProj, prevViewProj;  // this frame's and last frame's, without jitter
    Mat4 pastViewProj;            // the frame in which it opened, without jitter
    float ofFrame = 0.0f;         // how long it is open, over the time since the last frame
    float ofPast = 0.0f;          // and over the time since pastViewProj
};

struct SceneView {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();  // Vulkan clip space (perspective() in Math.h)
    WorldPosition cameraPosition;
    float fovY = 1.0472f;
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;
    bool orthographic = false;
    float time = 0.0f;       // seconds (shader Time node)
    float deltaTime = 0.0f;
    // The picture jumps (a new map or game, a teleport): no temporal history (TAA, motion), and the
    // automatic exposure takes the new picture's value at once instead of adapting from the old one.
    bool cut = false;
    SceneLighting lighting;
    float gridExtent = 400.0f;
    bool drawGrid = true;
    float clearColor[4] = {0.11f, 0.12f, 0.14f, 1.0f};  // sRGB, shown as is where nothing is drawn
    // Exposure, post-processing, sky, fog and clouds (blended from the world's volumes by
    // collectEnvironment(), WorldView.h). The default is neutral: a fixed exposure that shows the
    // default sun like the engine's first renderer did, no tonemapping, no effects.
    EnvironmentSettings environment;
    // Set by the renderer, not by callers: render() takes everything in world space and gives its
    // parts (and the shaders: meFrame.origin) render space = world - renderOrigin (camera-relative).
    Vec3 renderOrigin;

    Mat4 viewProj() const { return projection * view; }
    // The same for points counted from the camera (point - cameraPosition): exact however far from the origin it is.
    Mat4 viewProjFromCamera() const {
        Mat4 turn = view;
        turn.m[3][0] = turn.m[3][1] = turn.m[3][2] = 0.0f;
        return projection * turn;
    }
    // What the camera's depth buffer is drawn with: the projection with its depth reversed (1 near, 0 far).
    Mat4 depthProjection() const { return reversedDepth(projection, nearPlane, farPlane); }
};

// Where materials, shaders and textures come from (by asset id). The editor and the game set
// this up with defaultAssetLoader(); previews create materials directly instead.
struct AssetLoader {
    // A .mat file, or a .shadergraph (out.shader = the id itself, no overrides).
    std::function<bool(uint64_t assetId, MaterialFile& out)> material;
    std::function<bool(uint64_t shaderAsset, CompiledShader& out)> shader;
    std::function<bool(uint64_t textureAsset, TextureData& out)> texture;
    std::function<bool(uint64_t effectAsset, vfx::CompiledEffect& out)> effect;  // Library/Imported/<id>.vfxc
    // The project the functions read from, when they are defaultAssetLoader()'s. While it is the process's
    // active asset database, its meshes and textures come from the AssetManager (me/assets/AssetManager.h)
    // instead of setMeshLoader() / `texture`: read once for every renderer of the process, in the background
    // when async loading is on, and never copied on their way to the upload.
    const AssetDatabase* project = nullptr;
};
// Reads Assets/*.mat and Library/Imported/<id>.shader / <id>.tex of a project (or game build): through the
// AssetManager while the project is the active asset database, straight from the files otherwise.
AssetLoader defaultAssetLoader(const AssetDatabase& assets);

}  // namespace me::render
