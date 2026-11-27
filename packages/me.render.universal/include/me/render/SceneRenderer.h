#pragma once
// Draws a world into an offscreen color+depth target (the editor shows it as a texture; the
// game client presents it).
//
// Input is a flat list of DrawItems (mesh + material + per-instance data) extracted from a World
// each frame. Opaque items are grouped by material and mesh and drawn with one instanced draw
// call per group; transparent items are drawn afterwards, back to front. Meshes, materials,
// compiled shaders and textures are loaded on first use through loader callbacks (the editor
// and the game read the files imported into Library/Imported).
//
// Shading: every material is a compiled shader (a shader graph, or the built-in default) plus a
// block of property values and up to 16 textures. All shaders share the same bindings:
//   set 0, binding 0  frame data: camera matrices, time, screen, sun, ambient, cluster grid,
//                     shadow cascades (dynamic offset: the camera, or a shadow view)
//   set 0, binding 1  the material's property block (dynamic offset into a per-frame buffer)
//   set 0, binding 2  lights (point / spot / area / extra directional), storage buffer
//   set 0, binding 3  clusters: first index + count into binding 4, storage buffer
//   set 0, binding 4  light indices, storage buffer
//   set 0, binding 5  shadow views of local lights (atlas tiles), storage buffer
//   set 0, binding 6  main light shadow cascades (depth texture array)
//   set 0, binding 7  local light shadow atlas (depth texture)
//   set 0, binding 8  comparison sampler (hardware PCF), binding 9: point sampler (PCSS search)
//   set 0, binding 10-17  sky, fog, clouds, screen-space effects (me_lighting.slang, me_fog.slang)
//   set 0, binding 18/19  particle lights of visual effects and their cluster bins (src/Vfx.h)
//   set 1, binding N  the material's texture in slot N (combined image sampler)
//   vertex inputs     mesh vertex (position, normal, color, uv) + SceneInstance per instance +
//                     the bind pose (binding 2: position, normal; the same buffer as binding 0
//                     for static meshes, the stored vertices for skinned ones)
// The shader side of this contract is packages/me.render.universal/shaders/lib/me_core.slang,
// me_lighting.slang and me_shadows.slang.
//
// Shadows (setShadowSettings, Project Settings > Rendering): before the camera pass every frame
// renders the shadow maps planned by ShadowPlanner (src/Shadows.h): cascades of the main light
// into a texture array, point / spot / area lights into one atlas (cached while nothing in a
// light's range changes). The shadow pass uses each material's own vertex shader (so vertex
// animation casts the right shadow) with a depth-only pipeline; alpha-clipped materials add their
// "psShadow" fragment entry. Renderers that never get shadow settings (thumbnails, previews)
// have no shadows.
//
// Render path (how lights reach pixels) is chosen with setRenderPath(); today there is one:
// clustered forward (ClusteredForward.h) - the view frustum is split into a 3D grid of clusters,
// every frame each light is assigned to the clusters its range touches, and a pixel only loops
// over the lights of its own cluster. Other paths (plain forward, deferred) would plug in here.
//
// Skinned meshes (.mesh files with skin weights): a DrawItem that carries a bone palette (from
// me::skinPoseSource(), package me.animation) is deformed once per frame by a compute pass
// ("Skinning", before everything else) into a per-frame vertex buffer; every later pass draws that
// buffer like a static mesh, so shader graphs see the posed vertices in object space and the
// shadow passes need nothing special. Without a palette the mesh is drawn as stored (bind pose).
//
// Visual effects (package me.vfx, SceneLighting::effects): GPU particles simulated once per
// frame and drawn per view, see src/Vfx.h for where their passes go. Their outputs are shaders
// like materials (vertexSource ParticleQuad / ParticleMesh) drawn with the effects' pipeline
// layout: sets 0-2 as above, set 3 = the particle buffers, 128 bytes of push constants.
//
// render() may be called several times per frame (e.g. scene + thumbnails): per-frame data is
// appended to a ring buffer and every call gets its own descriptor set.
//
// HDR: the scene is drawn into a half-float camera color, linear and pre-exposed (every light is
// multiplied by the exposure the frame is expected to have, see PostProcess.h), then
// post-processing (exposure, bloom, color grading + tonemapping, lens effects; SceneView::
// environment) writes the camera's output, which is RGBA8 holding sRGB-encoded values. Light
// units are physical: SceneLighting / SceneLight below.
//
// Every render() builds a render graph (me/render/RenderGraph.h): shadows, opaque, grid and
// transparent are passes in it, and renderer features (RendererFeature.h, Project Settings >
// Rendering > Renderer Features) add theirs at injection points. Passes that draw with this
// renderer's materials use pipelineLayout() and its descriptor sets:
//   set 2, binding 0  Blit Source (full-screen passes: what they read, sampler linear clamp)
//   set 2, binding 1  Scene Depth (the camera depth, sampler point clamp)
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
#include "me/rendering/VfxEffect.h"
#include "me/render/RenderGraph.h"
#include "me/render/RendererExtension.h"
#include "me/render/RendererFeature.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
class AssetDatabase;
}

namespace me::render {

struct SceneInstance {
    float position[3];
    float yaw;
    float scale[3];
    float pitch;
    float color[4];  // tint (sRGB), multiplied with vertex colors
    float roll;
    float highlight;  // 0..1, selection glow
    float pad[2];
};
static_assert(sizeof(SceneInstance) == 64);

using MeshHandle = uint32_t;      // 0 = built-in cube
using MaterialHandle = uint32_t;  // 0 = the default lit material (vertex colors x tint)
using ShaderHandle = uint32_t;    // 0 = the default shader
using TextureHandle = uint32_t;   // 0..3 = built-in white, black, gray, flat normal

struct DrawItem {
    MeshHandle mesh = 0;
    MaterialHandle material = 0;
    SceneInstance instance{};
    bool castShadows = true;  // drawn into shadow maps (opaque materials only)
    uint32_t layers = 1;      // rendering layers (Model::layers): renderer features filter by them
    // Skinned meshes: this frame's bone palette (boneCount x 12 floats, rows of 3x4 matrices; must
    // stay valid until render() returns) and the posed mesh's bounds in model space. Null: the mesh
    // is drawn as stored. Ignored when the mesh is not skinned or has another bone count.
    const float* bones = nullptr;
    uint32_t boneCount = 0;
    Vec3 boundsMin, boundsMax;
    // Part of the mesh to draw (SubMesh): indexCount 0 = every index.
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    // The entity it comes from (0 = none): its last frame's transform gives motion vectors
    // (temporal anti-aliasing, motion blur). Items without one are treated as static.
    uint32_t entity = 0;
};

// What the last render() did. Always collected (cheap); used by the profiler, the F3 overlay and
// the performance statistics.
struct RenderStats {
    uint32_t drawCalls = 0;
    uint32_t instances = 0;
    uint64_t triangles = 0;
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
    // terrains (package me.terrain): patches the camera drew (also counted in drawCalls / triangles)
    uint32_t terrains = 0;
    uint32_t terrainPatches = 0;
};

enum class LightType : uint8_t { Point, Spot, Rect, Disc, Directional };

// A light other than the main directional light (linear color). intensity: lumens for point,
// spot and area lights, lux for extra directional lights.
struct SceneLight {
    uint64_t id = 0;                     // stable across frames (the entity), for shadow caching
    LightType type = LightType::Point;
    Vec3 position;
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
};

// Sun + ambient light (linear colors). Filled from the world's DirectionalLight / AmbientLight
// components by collectLighting() (WorldView.h); these defaults are used when a scene has none.
// Intensities in lux (the ambient: reaching an upward surface from a sky of color 1).
// A LocalFogVolume (box) in the world (volumetric fog only).
struct SceneFogVolume {
    Vec3 position;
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
// (collectLighting() fills them; src/Vfx.h simulates and draws them).
struct SceneEffect {
    uint64_t id = 0;          // stable while it plays: vfx::entityEffectId(), or the one-shot's id
    uint64_t asset = 0;       // the .vfx
    Vec3 position;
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

struct SceneLighting {
    Vec3 sunDirection = normalize(Vec3{0.4f, 1.0f, 0.3f});  // towards the light
    float sunColor[3] = {1.0f, 0.888f, 0.784f};
    float sunIntensity = 100000.0f;
    bool sunCastShadows = true;
    float sunShadowStrength = 1.0f;
    float ambientSky[3] = {0.188f, 0.305f, 0.485f};
    float ambientEquator[3] = {0.141f, 0.156f, 0.171f};
    float ambientGround[3] = {0.061f, 0.051f, 0.042f};
    float ambientIntensity = 100000.0f;
    std::vector<SceneLight> lights;  // point / spot / area lights + every directional light after the first
    std::vector<SceneFogVolume> fogVolumes;  // LocalFogVolume components
    std::vector<SceneEffect> effects;        // VisualEffect components and one-shots (package me.vfx)
    // What renderer extensions collected (me/render/RendererExtension.h), by extension id: each its
    // own type, in world space (terrains: me.terrain, water surfaces: me.water).
    std::map<std::string, std::shared_ptr<void>> extensions;
};

struct SceneView {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();  // Vulkan clip space (perspective() in Math.h)
    Vec3 cameraPosition;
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

class ClusteredLights;
class ShadowPlanner;
class PostProcess;
class Sky;
class Fog;
class Clouds;
class TerrainRenderer;
class ScreenEffects;
class ScreenSpaceGI;
class Vfx;

class SceneRenderer {
public:
    SceneRenderer();
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    static constexpr rhi::Format kColorFormat = rhi::Format::RGBA8Unorm;     // the output (sRGB-encoded values)
    static constexpr rhi::Format kHdrFormat = rhi::Format::RGBA16Float;  // the camera color while drawing (linear)
    static constexpr rhi::Format kDepthFormat = rhi::Format::D32Float;

    // Loads mesh data for an asset id (e.g. from Library/Imported/<id>.mesh). Return false if missing.
    using MeshLoader = std::function<bool(uint64_t assetId, MeshData& out)>;

    // maxMaterials: how many materials can exist at once (previews need only a few).
    bool init(rhi::Device& context, const std::string& shaderDirectory, std::string* error, uint32_t maxMaterials = 4096);
    void shutdown();
    void setMeshLoader(MeshLoader loader) { loader_ = std::move(loader); }
    void setAssetLoader(AssetLoader loader) { assetLoader_ = std::move(loader); }
    rhi::Device& device() { return *ctx_; }
    rhi::Device* devicePtr() const { return ctx_; }  // null before init()
    // Meshes and textures read on a worker thread instead of inside the frame (the editor turns it
    // on; the loaders must then be safe to call from that thread). Until a mesh is there, meshFor()
    // returns kMeshLoading and items with it are not drawn (the scene appears object by object
    // instead of a frame stalling); a texture that is not there yet shows its property's default.
    // What the worker read reaches the GPU in render(), a few milliseconds per frame. Off (the
    // default): everything loads on first use, inside the frame.
    void setAsyncLoading(bool on);
    // How many meshes and textures are on their way (0: everything asked for is there).
    size_t loadingAssets() const;
    static constexpr MeshHandle kMeshLoading = 0xFFFFFFFEu;
    // meshFor(0): a Model without a mesh. Items with it are not drawn.
    static constexpr MeshHandle kMeshNone = 0xFFFFFFFDu;
    // What a Model shows when its mesh could not be loaded (a cube drawn with the error material) and the error
    // material itself (error.slang: a magenta checker, unlit): what materialFor() gives for 0 and for broken assets.
    bool isErrorMesh(MeshHandle mesh) const { return mesh == errorMesh_; }
    MaterialHandle errorMaterial() const { return errorMaterial_; }
    // Why a mesh is the error mesh ("" when it is not; "no mesh" for 0).
    std::string meshError(uint64_t assetId) const;

    // How lights are applied (Project Settings > Rendering). Only clustered forward exists today.
    void setRenderPath(RenderPath path) { renderPath_ = path; }
    RenderPath renderPath() const { return renderPath_; }
    // At most this many lights per view (the nearest win); directional lights count too.
    void setMaxLights(uint32_t count) { maxLights_ = count; }
    // Shadows (Project Settings > Rendering > Shadows). Cheap to call every frame: shadow maps
    // are only recreated when a size or the precision changes. Until called: no shadows.
    // On the Compat tier the expensive parts are limited (tierLimits).
    void setShadowSettings(const ShadowSettings& settings);
    const ShadowSettings& shadowSettings() const { return shadowSettings_; }
    // What the GPU may spend (Project Settings > Rendering > Quality): post-processing, AA,
    // volumetrics. Cheap to call every frame. On the Compat tier limited by tierLimits.
    void setQuality(const QualityLevel& quality);
    const QualityLevel& quality() const { return quality_; }
    /// What the Compat tier renders of a quality level and of the shadow settings (docs/design/rhi.md):
    /// clouds at most low (1), volumetric fog on 16-pixel tiles with at most 32 slices, no ambient
    /// occlusion (GTAO) and no screen-space reflections, water at most low (1), at most 2 shadow
    /// cascades. The Full tier renders them as set.
    static QualityLevel tierLimits(const QualityLevel& quality, rhi::Tier tier);
    static ShadowSettings tierLimits(const ShadowSettings& shadows, rhi::Tier tier);
    // The pre-exposure of the last render() (lights were multiplied by it).
    float lastPreExposure() const { return preExposure_; }

    // GPU mesh for an asset (loaded on first use; built-in meshes are made on the fly; kMeshNone for 0; the error
    // mesh when the file is missing or broken; kMeshLoading while it is read in the background, see setAsyncLoading()).
    MeshHandle meshFor(uint64_t assetId);
    // A mesh that is not an asset (previews). Stays until shutdown.
    MeshHandle addMesh(const MeshData& mesh);
    // Drop a cached mesh (after re-import) so the next meshFor() loads it again.
    void invalidateMesh(uint64_t assetId);
    void invalidateAllMeshes();
    // Local-space bounds of a mesh (for picking / framing).
    void meshBounds(MeshHandle mesh, Vec3& min, Vec3& max) const;
    // The parts of a mesh with their own materials (empty: one part, the default material).
    const std::vector<SubMesh>& submeshes(MeshHandle mesh) const;

    // Material of a .mat / .shadergraph asset (loaded on first use). BuiltinMaterial::DefaultLit is the default
    // material (0); 0 and a missing or broken asset give the error material: never a silent default, and a broken
    // material never stops the scene from drawing.
    MaterialHandle materialFor(uint64_t assetId);
    // Something changed on disk (re-import, edited material): drops what was loaded from this
    // asset (mesh, texture, shader, material) and every material that may depend on it.
    void invalidateAsset(uint64_t assetId);
    void invalidateAllAssets();
    // A texture asset as loaded for drawing ({} if missing), e.g. for UI previews.
    rhi::TextureView textureView(uint64_t assetId, uint32_t* width = nullptr, uint32_t* height = nullptr);
    // Why the last attempt to load this material failed ("" if it did not; "no material" for 0).
    std::string materialError(uint64_t assetId) const;

    // Materials that are not assets (shader graph / material previews). `shader` is created
    // from a CompiledShader that has not been written to disk; values as in a .mat file.
    ShaderHandle createShader(const CompiledShader& shader, std::string* error = nullptr);
    void destroyShader(ShaderHandle shader);
    MaterialHandle createMaterial(ShaderHandle shader, const MaterialFile& values);
    void updateMaterial(MaterialHandle material, const MaterialFile& values);  // textures by asset id
    void destroyMaterial(MaterialHandle material);
    // A material of one's own with the shader and values of a .mat / .shadergraph asset (0 if the
    // asset cannot be loaded), and changing one property of it (colors as written in .mat files).
    MaterialHandle createMaterialFrom(uint64_t assetId);
    void setMaterialValue(MaterialHandle material, const std::string& reference, std::array<float, 4> value);

    // Render targets: the color + depth images render() draws into. Every renderer has target 0;
    // more of them (the editor's Game view next to its Scene view, later cameras that draw into
    // textures) share the renderer's meshes, materials and textures. ensureTarget(), render(),
    // colorView(), width(), ... act on the current target (setTarget()).
    using TargetHandle = uint32_t;
    TargetHandle createTarget();
    void destroyTarget(TargetHandle target);  // not 0; the images go once the GPU is done with them
    void setTarget(TargetHandle target);      // an unknown handle selects target 0
    /// Names the next render() calls in debugging tools (Frame Debugger tree, the profiler's GPU
    /// track): "Scene view", "Game view", "Thumbnails". Kept until changed.
    void setLabel(std::string_view label) { graph_.setLabel(label); }
    TargetHandle target() const { return current_; }

    // (Re)creates the current target if the size changed. Returns true when it was recreated — the
    // previous image view stays valid until the GPU is done with it (deferred destruction).
    bool ensureTarget(uint32_t width, uint32_t height);

    // Records drawing into `cmd`. Afterwards the color image is in SHADER_READ_ONLY_OPTIMAL. Positions
    // are world positions; the GPU gets them relative to a render origin near the camera (see SceneView::renderOrigin).
    void render(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items);

    // Renderer features (Project Settings > Rendering > Renderer Features). Cheap to call every
    // frame: features are recreated only when the list (or a registered type) changes.
    void setFeatures(const std::vector<RendererFeatureEntry>& entries);
    // Problems of the last setFeatures() (unknown types, ...), for the editor.
    const std::vector<std::string>& featureErrors() const { return featureErrors_; }

    // The render graph of the last render(): its passes, their GPU time, culling (Frame Debugger).
    const RenderGraph& graph() const { return graph_; }

    // ---- for renderer features and other code that records into this renderer's passes
    rhi::PipelineLayout pipelineLayout() const { return layout_; }
    // Makes sure a material's property block is uploaded this frame (materials drawn by a feature
    // that no object uses). Call while the graph is being built (RendererFeature::record).
    void useMaterial(MaterialHandle material);
    // A built-in full-screen effect as a material (FullScreenPass "effect"), and its shader (for
    // materials of one's own with other values).
    MaterialHandle builtinEffect(BuiltinEffect effect) const;
    ShaderHandle builtinEffectShader(BuiltinEffect effect) const { return builtinShaders_[static_cast<size_t>(effect)]; }
    bool isFullScreen(MaterialHandle material) const;   // a Full Screen shader (renderer features only)
    bool isTransparent(MaterialHandle material) const;  // blends with what is behind it
    // Pipeline of a material for the given targets (cached). For full-screen materials `depth` is
    // ignored. depthTest / depthWrite / cull: -1 = the material's. samples: of the targets (MSAA).
    rhi::Pipeline pipelineFor(MaterialHandle material, rhi::Format color, rhi::Format depth, int depthTest = -1, int depthWrite = -1, int cull = -1,
                           uint32_t samples = 1);
    // Records the draws of DrawRenderers / a full-screen material into the current raster pass
    // (inside RGExecute of a pass declared like RenderContext does it).
    void recordDrawRenderers(RGContext& ctx, const DrawRenderersSettings& settings);
    void recordFullScreen(RGContext& ctx, MaterialHandle material, RGTexture source, RGTexture depth);

    /// Debug views of the shadows (the editor's Scene view): the cascade of each pixel, the shadow texels on
    /// the surfaces, what was redrawn this frame, the contact shadow mask. None (default): no pass, no cost.
    enum class ShadowDebugView : uint8_t {
        None, Cascades, TexelDensity, Updates, ContactShadows,
        SsgiLight, SsgiAccumulated, SsgiRaw, SsgiVisibility, SsgiHistory  // screen-space GI (docs/design/ssgi.md §5.4)
    };
    void setShadowDebugView(ShadowDebugView view) { shadowDebug_ = view; }
    ShadowDebugView shadowDebugView() const { return shadowDebug_; }
    /// Tests and benchmarks: alpha-clipped shaders in the depth prepass even without screen-space GI (which turns
    /// them on by itself; docs/design/ssgi.md §2.2).
    void setPrepassAlphaClip(bool on) { prepassAlphaClipForced_ = on; }

    // ---- shader warm-up (docs/design/pipeline-cache.md): pipelines made before they are needed.
    // Every prewarm* call returns at once; the pipelines compile on the pipeline threads
    // (rhi::Device::pendingPipelines()). A frame that needs one earlier waits for it at submit.
    /// The engine's pipelines for the current quality level, shadow settings and MSAA: sky, fog,
    /// clouds, post-processing, screen effects, GI, extensions (terrain, water), renderer features
    /// (RendererFeature::prewarm).
    void prewarmEngine();
    /// A material or shader graph asset: the pipelines that draw it with the current settings (main,
    /// MSAA variant, prepass, shadow casters). False when it cannot be loaded.
    bool prewarmMaterial(uint64_t assetId);
    /// A visual effect asset: its kernels and the shaders of its outputs. False when it cannot be loaded.
    bool prewarmEffect(uint64_t assetId);
    /// Every material loaded so far, again (after the settings changed: new MSAA, shadows, effects).
    void prewarmLoadedMaterials();
    /// What in the current settings decides which pipelines exist (MSAA, shadows, prepass effects,
    /// quality): when it changes, the warm-up runs again for the new variants.
    uint64_t pipelineSettingsHash() const;

    /// A pipeline of a shader asset in a form that survives restarts (ProjectSettings/PipelineKeys.txt):
    /// what the warm-up replays for variants that cannot be known from the settings alone.
    struct PipelineRecipe {
        enum class Kind : uint8_t { Main, Variant, Prepass, Shadow };
        uint64_t shader = 0;  ///< the shader graph asset
        Kind kind = Kind::Main;
        rhi::Format color = rhi::Format::Undefined, depth = rhi::Format::Undefined;
        int depthTest = -1, depthWrite = -1, cull = -1;
        uint32_t samples = 1;
        bool operator==(const PipelineRecipe&) const = default;
    };
    /// One line: "<shader id> main|variant|prepass|shadow <color> <depth> <depthTest> <depthWrite> <cull> <samples>".
    static std::string recipeText(const PipelineRecipe& recipe);
    static bool parseRecipe(std::string_view line, PipelineRecipe& out);
    /// Makes the pipeline of a recipe (false: the shader is gone or cannot be loaded; skipped quietly).
    bool prewarmRecipe(const PipelineRecipe& recipe);
    /// Called with the recipe of every material pipeline made while the device is in
    /// rhi::PipelinePhase::Gameplay (the editor's Play mode records them for the warm-up).
    void setRecipeRecorder(std::function<void(const PipelineRecipe&)> recorder) { recipeRecorder_ = std::move(recorder); }

    /// What happens when a material's pipeline is missing during gameplay (the project's default;
    /// materials can override it, .mat "missingPipeline"). Visual effects always skip until ready.
    void setMissingPipelinePolicy(MissingPipelinePolicy policy) { missingPolicy_ = policy; }
    MissingPipelinePolicy missingPipelinePolicy() const { return missingPolicy_; }

    const RenderStats& stats() const { return stats_; }
    /// Puts the last frame into the performance statistics (me/core/Performance.h): draw calls,
    /// triangles, render passes, the GPU time of every execution of the graph, shadows, the graph's
    /// barriers and transient textures. The game client calls it after each frame (one view); the
    /// editor for the view the player looks at.
    void reportPerformance() const;
    // Visual effects (package me.vfx): what the last render() drew, why an effect cannot be shown.
    struct EffectStats {
        uint32_t effects = 0, systems = 0, particles = 0, lights = 0;
        uint32_t parked = 0, reused = 0;  // instances kept for reuse / reused (one-shots without allocations)
        float budgetScale = 1.0f;         // < 1: over the particle budget, far effects spawn this share
    };
    EffectStats effectStats() const;
    std::string effectError(uint64_t assetId) const;

    rhi::TextureView colorView() const { return targets_[current_].color.view; }
    rhi::TextureView depthView() const { return targets_[current_].depth.view; }
    rhi::Texture colorImage() const { return targets_[current_].color.image; }  // e.g. to copy it (SHADER_READ_ONLY after render())
    uint32_t width() const { return targets_[current_].width; }
    uint32_t height() const { return targets_[current_].height; }

private:
    struct AsyncLoads;  // SceneRenderer.cpp
    std::unique_ptr<AsyncLoads> async_;
    struct ManagedLoads;  // meshes and textures the AssetManager is reading (AssetLoader::project)
    std::unique_ptr<ManagedLoads> managedLoads_;
    ManagedLoads& managedLoads();
    bool managedAssets() const;
    std::vector<DrawItem> drawable_;  // render(): the items without kMeshLoading / kMeshNone
    MeshHandle errorMesh_ = 0;
    ShaderHandle errorShader_ = 0;
    MaterialHandle errorMaterial_ = 0;
    std::unordered_map<uint64_t, std::string> meshErrors_;
    MeshHandle meshFailed(uint64_t assetId);  // remembers why, warns once, gives the error mesh
    Mat4 frameViewProj_;              // this render()'s view-projection as the meshes use it (TAA jitter)
    void applyAsyncLoads();           // main thread: what the worker finished, within a time budget
    TextureHandle storeTexture(const TextureData& data, uint64_t assetId);  // upload into a free slot
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        size_t capacity = 0;  // bytes
    };
    struct GpuMesh {
        Buffer vertices;
        Buffer indices;
        uint32_t indexCount = 0;
        uint32_t vertexCount = 0;
        uint64_t asset = 0;
        Vec3 boundsMin, boundsMax;
        std::vector<SubMesh> submeshes;
        // skinned meshes
        Buffer skin;                                // SkinVertex per vertex
        uint32_t boneCount = 0;
        rhi::ResourceSet skinSet = {};   // the skinning pass's set 1: vertices + skin
    };
    struct GpuTexture {
        Image image;
        uint32_t width = 1, height = 1;
        uint64_t asset = 0;
    };
    // A pipeline of a shader for other targets / states than the scene's (renderer features).
    struct PipelineVariant {
        rhi::Format color = rhi::Format::Undefined;
        rhi::Format depth = rhi::Format::Undefined;
        int depthTest = -1, depthWrite = -1, cull = -1;
        uint32_t samples = 1;
        rhi::Pipeline pipeline = {};
        bool failed = false;
    };
    struct GpuShader {
        std::shared_ptr<const CompiledShader> meta;
        rhi::Pipeline pipeline = {};
        std::vector<PipelineVariant> variants;
        const char* vsEntry = "vsMain";
        const char* psEntry = "psMain";
        rhi::Pipeline shadowPipeline = {};  // depth-only, created on first use
        rhi::Format shadowFormat = rhi::Format::Undefined; // the depth format it was made for
        bool shadowFailed = false;
        rhi::Pipeline prepassPipeline[4] = {};  // depth + normals prepass (1, 2, 4, 8 samples), created on first use
        bool prepassFailed[4] = {};
        uint64_t asset = 0;  // 0: built-in or transient
        bool alive = false;
    };
    struct GpuMaterial {
        ShaderHandle shader = 0;
        uint8_t missingPipeline = 0;      // MaterialFile::missingPipeline (0: the renderer's policy)
        MaterialFile values;
        std::vector<uint8_t> block;       // property values (texel sizes filled in)
        rhi::ResourceSet textures = {};
        uint64_t asset = 0;               // 0: default or transient
        bool alive = false;
        bool dirty = true;                // descriptor set / block to (re)build
    };
    // Per frame in flight: everything the frame's render() calls upload (frame data, material
    // blocks, lights, clusters, instances), and the pools their descriptor sets come from.
    struct FrameRing {
        Buffer buffer;
        size_t used = 0;
        uint64_t frame = UINT64_MAX;  // rhi::Device::frameNumber() of the data in it
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;              // pools[pool] is the one being allocated from
        std::vector<rhi::ResourceSetPool> inputPools;  // pass input sets (set 2)
        size_t inputPool = 0;
        Buffer skinned;                            // GPU skinning output (device local)
        size_t skinnedUsed = 0;
        std::vector<rhi::ResourceSetPool> skinPools;   // the skinning pass's set 0
        size_t skinPool = 0;
        bool timed = false;           // GPU timestamps taken by this frame's first render()
    };
    // Shadow map textures (one set per renderer; the passes of a frame run in order on one queue).
    struct ShadowMaps {
        Image cascades;                         // texture array, one layer per cascade
        std::vector<rhi::TextureView> cascadeLayers; // a 2D view of each layer (render targets)
        uint32_t cascadeCount = 0, cascadeResolution = 0;
        Image atlas;
        uint32_t atlasSize = 0;
        rhi::Format format = rhi::Format::Undefined;
        Image dummyArray, dummy;                // 1x1, depth 1: bound when there are no shadows
    };
    // One shadow view drawn this frame: its frame data and its casters (in shadowCasters_).
    struct ShadowDraw {
        size_t frameOffset = 0;   // dynamic offset of its FrameData
        uint32_t first = 0, count = 0;
        uint32_t x = 0, y = 0, size = 0;  // viewport (atlas tile, or the whole cascade)
        int layer = -1;           // cascade layer, -1 = atlas
        uint32_t view = 0;        // atlas: index into the planner's views
    };

    // Pipeline creation: what the pipeline draws into and how.
    struct PipelineDesc {
        rhi::ShaderModule vs = {}, ps = {};
        const char* vsEntry = "vsMain";
        const char* psEntry = "psMain";
        bool meshes = true;                       // mesh + instance vertex input (false: SV_VertexID only)
        ShaderRenderState state;
        rhi::Format color = kHdrFormat;              // UNDEFINED: no color target
        rhi::Format depth = kDepthFormat;            // UNDEFINED: no depth target
        bool shadow = false;                      // shadow caster: depth clamp, LESS_OR_EQUAL, writes depth
        int depthTest = -1, depthWrite = -1, cull = -1;  // overrides of state
        uint32_t samples = 1;                     // MSAA sample count of the targets
        uint8_t vertexSource = 0;                 // ShaderVertexSource: particles use the effects' pipeline layout
        bool writeColor = true;                   // false: the color target is kept (a depth-only fragment stage)
        std::string name;                         // debugging tools
        uint64_t asset = 0;                       // the shader asset it comes from
        rhi::PipelineMode mode = rhi::PipelineMode::Default;  // Background: compiled on the pipeline threads
    };
    // The frame being built by render() (what features and passes need from it).
    struct FrameBuild {
        const SceneView* view = nullptr;
        uint32_t frameIndex = 0;
        RGTexture color, depth;        // current camera targets
        RGTexture output;              // the imported color target (where the frame must end up)
        RGTexture motion;              // motion vectors (temporal anti-aliasing), invalid without
        uint32_t renderWidth = 0, renderHeight = 0;  // of color and depth until post-processing
        bool colorStarted = false, depthStarted = false;
        RGTexture cascades, atlas;     // shadow maps (invalid when none)
        rhi::ResourceSet frameSet = {};
        rhi::ResourceSet casterSet = {};
        size_t frameOffset = 0;
        uint64_t casterInstanceOffset = 0;
        rhi::Buffer ringBuffer = {};
        uint64_t instanceOffset = 0;
        size_t opaqueCount = 0;
        bool shadowMapsBound = false;
        std::vector<MaterialHandle> used;  // materials whose blocks are uploaded this frame
        rhi::ResourceSet skinFrameSet = {};  // palettes + output
        rhi::Buffer skinnedBuffer = {};
    };
    // One skinned item of this render(): its palette rows in the frame ring, its output vertices.
    struct SkinJob {
        uint32_t item = 0;        // index into sorted_
        MeshHandle mesh = 0;
        uint32_t paletteRow = 0;  // float4 rows from the start of this frame's palettes
        uint32_t outByte = 0;     // into FrameRing::skinned
    };
    static constexpr uint32_t kNotSkinned = UINT32_MAX;
    // DrawRenderers variants the features declared (FeaturePrewarm::drawRenderers without an override
    // material): every material of the queue gets them when it is warmed up.
    struct FeatureVariant {
        RenderQueue queue = RenderQueue::Opaque;
        rhi::Format color = rhi::Format::Undefined, depth = rhi::Format::Undefined;
        int depthTest = -1, depthWrite = -1, cull = -1;
        bool operator==(const FeatureVariant&) const = default;
    };
    std::vector<FeatureVariant> featureVariants_;
    void prewarmFeatures();
    void prewarmFeatureVariant(ShaderHandle shader, const FeatureVariant& v);
    friend class FeaturePrewarm;
    struct ActiveFeature {
        RendererFeatureEntry entry;
        std::unique_ptr<RendererFeature> feature;
        InjectionPoint point = InjectionPoint::AfterOpaque;
        bool created = false;
        bool failed = false;
    };
    friend class RenderContext;
    friend class Vfx;
    friend class TerrainRenderer;

    rhi::Pipeline createPipeline(const PipelineDesc& desc);
    void runFeatures(InjectionPoint point);
    void destroyFeatures();
    rhi::ResourceSet allocateInputSet(uint32_t frameIndex);
    void drawRange(RGContext& c, size_t begin, size_t end, bool transparentPass);
    void drawPrepass(RGContext& c, size_t begin, size_t end);
    // Two sorted items that one instanced draw can cover (same mesh part and material, not skinned).
    bool sameDraw(size_t a, size_t b) const;
    // GPU skinning: plans this render()'s jobs, records the compute pass, binds a draw's vertices.
    void planSkinning(uint32_t frameIndex);
    void recordSkinning(rhi::CommandList& cmd);
    bool skinnedItem(size_t item) const { return item < skinnedOffset_.size() && skinnedOffset_[item] != kNotSkinned; }
    void bindMeshVertices(rhi::CommandList& cmd, size_t item, const GpuMesh& mesh) const;
    bool createSkinning(const std::string& shaderDirectory);
    void drawGrid(RGContext& c);
    // Renderer extensions (RendererExtension.h): created from the registry (again when it changes),
    // and drawn inside the camera's opaque / prepass passes.
    void syncExtensions();
    void shutdownExtensions();
    ExtensionDraw extensionDraw() const;
    void drawExtensionsOpaque(RGContext& c);
    void drawExtensionsPrepass(RGContext& c);
    // Motion vectors of the items that moved since the last frame (over the camera's motion).
    void drawObjectMotion(RGContext& c);
    bool createMotionPipeline(const std::string& shaderDirectory);
    rhi::Pipeline motionPipeline_ = {};
    std::vector<uint32_t> movingItems_;   // indices into sorted_
    uint64_t prevInstanceOffset_ = 0; // their last transforms in the frame ring (one per moving item)
    bool createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, rhi::Aspect aspect, uint32_t width, uint32_t height,
                     uint32_t mips = 1, uint32_t layers = 1, bool arrayView = false);
    void destroyImageLater(Image& image);
    void destroyBufferLater(Buffer& buffer);
    bool createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible);
    MeshHandle upload(const MeshData& mesh);
    // shadowFormat != UNDEFINED: a depth-only shadow caster pipeline (ps may be null).
    static constexpr ShaderHandle kNoShader = UINT32_MAX;
    // handle: the shader the pipeline is for (its entry point names), kNoShader = vsMain / psMain
    rhi::Pipeline createShaderPipeline(const CompiledShader& shader, std::string* error, ShaderHandle handle = kNoShader, uint64_t asset = 0,
                                       bool background = false);
    rhi::Pipeline shadowPipelineFor(ShaderHandle shader, bool background = false);
    rhi::Pipeline prepassPipelineFor(ShaderHandle shader, uint32_t samples = 1, bool background = false);
    // The warm-up of one shader: MSAA variant, prepass, shadow casters for the current settings.
    void prewarmShader(ShaderHandle shader);
    // pipelineFor() of a shader (variants)
    rhi::Pipeline variantFor(ShaderHandle shader, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples,
                             bool background = false);
    // Material pipelines: skipped while compiling (MissingPipelinePolicy::SkipUntilReady)?
    bool skipsMissing(MaterialHandle material) const {
        const uint8_t m = materials_[material].missingPipeline;
        return m == 2 || (m == 0 && missingPolicy_ == MissingPipelinePolicy::SkipUntilReady);
    }
    // A material pipeline is about to be made during gameplay: compiled in the background (skip policy)?
    bool backgroundFor(MaterialHandle material) const;
    void recordRecipe(const GpuShader& shader, PipelineRecipe::Kind kind, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull,
                      uint32_t samples);
    std::function<void(const PipelineRecipe&)> recipeRecorder_;
    MissingPipelinePolicy missingPolicy_ = MissingPipelinePolicy::Wait;
    bool prepassAlphaClip_ = false;  // this frame's prepass also draws alpha-clipped shaders (screen-space GI)
    bool prepassAlphaClipForced_ = false;
    // MSAA samples this frame may use (the quality level clamped to what the device supports), 1 = off.
    uint32_t msaaSamples() const;
    void destroyShadowPipelines();
    bool ensureShadowMaps();  // false: no shadows this frame
    void destroyShadowMaps();
    // cut: the picture jumps (no fitted depth range, every cascade drawn)
    void planShadows(const SceneView& view, size_t opaqueCount, bool cut);
    Vec3 shadowSun_;  // the sun direction the shadows use (ShadowSettings::sunDirectionStep)
    void recordShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, rhi::Buffer buffer, uint64_t instanceOffset);
    void beginRingFrame(uint32_t frameIndex);
    uint8_t* reserve(uint32_t frameIndex, size_t bytes, size_t& offset);  // nullptr when out of memory
    rhi::ResourceSet allocateFrameSet(uint32_t frameIndex);
    TextureHandle textureFor(uint64_t assetId);
    TextureHandle uploadTexture(const TextureData& data, uint64_t asset);
    void destroyTexture(GpuTexture& texture);
    ShaderHandle shaderFor(uint64_t assetId, std::string* error, bool background = false);
    MaterialHandle allocMaterial();
    void prepareMaterial(GpuMaterial& material);
    rhi::Sampler samplerFor(SamplerFilter filter, SamplerWrap wrap) const;
    void dropAssetMaterials();
    void freeSetLater(rhi::ResourceSet set);

    rhi::Device* ctx_ = nullptr;
    MeshLoader loader_;
    AssetLoader assetLoader_;
    rhi::PipelineLayout layout_ = {};
    rhi::ResourceSetLayout frameSetLayout_ = {};
    rhi::ResourceSetLayout textureSetLayout_ = {};
    rhi::ResourceSetLayout inputSetLayout_ = {};  // set 2: pass inputs
    rhi::ResourceSetPool descriptorPool_ = {};
    std::shared_ptr<rhi::ResourceSetPool> poolRef_;  // shared with deferred frees
    rhi::Sampler samplers_[3][3] = {};  // [filter][wrap]
    rhi::Pipeline gridPipeline_ = {};
    std::vector<uint32_t> defaultVS_, defaultPS_;  // SPIR-V of the default shader
    struct Target {
        Image color;
        Image depth;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depthWidth = 0, depthHeight = 0;  // the render resolution (render scale)
        bool used = false;
        // temporal: last frame of this target
        Mat4 prevViewProj = Mat4::identity();  // without jitter
        Vec3 prevCamera;
        float prevTime = 0.0f;                 // SceneView::time of the last frame
        bool hasPrev = false;
        uint32_t frame = 0;                    // jitter sequence
        AntiAliasing prevAA = AntiAliasing::None;
        std::unordered_map<uint64_t, SceneInstance> prevInstances;  // (entity, mesh part) -> transform
        Vec3 origin;  // the render origin of the last frame (camera-relative rendering)
    };
    // The render origin moves in steps of this size (m) on the XZ plane (see render()).
    static constexpr float kRenderOriginStep = 1000.0f;
    std::vector<DrawItem> rebased_;  // this frame's items in render space
    void renderView(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items);
    std::vector<Target> targets_ = std::vector<Target>(1, Target{.used = true});
    TargetHandle current_ = 0;
    FrameRing rings_[rhi::Device::kFramesInFlight];
    size_t alignment_ = 256;  // uniform / storage buffer offsets
    RenderPath renderPath_ = RenderPath::ClusteredForward;
    uint32_t maxLights_ = 4096;
    std::unique_ptr<ClusteredLights> clusters_;
    std::vector<SceneLight> scaledLights_;  // this frame's lights in shader units (pre-exposed)
    // no temporal AA until told (thumbnails and previews render single frames)
    QualityLevel quality_ = [] {
        QualityLevel q;
        q.antiAliasing = AntiAliasing::None;
        return q;
    }();
    float preExposure_ = 1.0f;
    std::unique_ptr<PostProcess> post_;
    std::unique_ptr<Sky> sky_;
    std::unique_ptr<Fog> fog_;
    std::unique_ptr<Clouds> clouds_;
    // Frame captures: who the next draw belongs to (entities of sorted_[items[first..last)], or of
    // sorted_[first..last) when items is null), its mesh and material assets.
    void tagDraw(rhi::CommandList& cmd, MeshHandle mesh, MaterialHandle material, size_t first, size_t last, const uint32_t* items = nullptr);
    std::vector<uint32_t> tagEntities_;  // scratch (only filled while capturing)
    struct ExtensionSlot {
        std::string id;
        std::unique_ptr<RendererExtension> extension;
        bool active = false;  // draws something in the current render()
    };
    std::vector<ExtensionSlot> extensions_;
    uint64_t extensionsVersion_ = 0;
    std::unique_ptr<ScreenEffects> effects_;
    std::unique_ptr<ScreenSpaceGI> ssgi_;  // src/ScreenSpaceGI.h (off unless a map turns it on)
    std::unique_ptr<Vfx> vfx_;
    std::vector<uint32_t> prepassSpirv_;  // prepass.psPrepass: the normals of the depth prepass
    rhi::Sampler skySampler_ = {};  // linear, clamped, mipmapped (frame set binding 13)
    // shadows
    ShadowSettings shadowSettings_;
    bool shadowsConfigured_ = false;  // setShadowSettings() was called
    std::unique_ptr<ShadowPlanner> shadowPlanner_;
    ShadowMaps shadowMaps_;
    rhi::Sampler shadowCompareSampler_ = {};
    rhi::Sampler shadowPointSampler_ = {};
    bool shadowLinearFilter_ = true;   // D32 supports linear comparison filtering
    bool depthClamp_ = false;
    uint32_t msaaSupported_ = 1;  // sample counts (bit n: 2^n samples) of color + depth targets, sampled
    std::vector<uint32_t> shadowCasters_;        // indices into sorted_, per shadow draw
    std::vector<uint32_t> localCasters_;         // scratch: casters of every local view before caching
    std::vector<ShadowDraw> shadowDraws_;
    std::vector<float> casterRadius_;            // per sorted_ item: bounding sphere (radius < 0 = not a caster)
    std::vector<uint8_t> casterCascades_;  // per caster: the cascades drawn this frame that it is in (bit per cascade)
    std::vector<Vec3> casterCenter_;
    std::vector<uint8_t> casterMoving_;          // scratch: per sorted_ item, 1 = its transform changed this frame
    std::vector<GpuMesh> meshes_;                        // index = MeshHandle (0 = cube)
    std::unordered_map<uint64_t, MeshHandle> byAsset_;   // asset id -> handle (0 when missing)
    std::vector<GpuTexture> textures_;                   // index = TextureHandle (0..3 built-in)
    std::unordered_map<uint64_t, TextureHandle> texturesByAsset_;
    std::vector<GpuShader> shaders_;                     // index = ShaderHandle (0 = default)
    std::unordered_map<uint64_t, ShaderHandle> shadersByAsset_;
    std::vector<GpuMaterial> materials_;                 // index = MaterialHandle (0 = default)
    std::unordered_map<uint64_t, MaterialHandle> materialsByAsset_;
    std::unordered_map<uint64_t, std::string> materialErrors_;
    std::vector<DrawItem> sorted_;
    // GPU skinning
    rhi::ResourceSetLayout skinFrameLayout_ = {};  // set 0: palettes, output
    rhi::ResourceSetLayout skinMeshLayout_ = {};   // set 1: a mesh's vertices + skin
    rhi::PipelineLayout skinLayout_ = {};
    rhi::Pipeline skinPipeline_ = {};                // null: skinning unavailable (bind poses)
    rhi::ResourceSetPool skinMeshPool_ = {};
    std::shared_ptr<rhi::ResourceSetPool> skinPoolRef_;
    std::vector<SkinJob> skinJobs_;
    std::vector<uint32_t> skinnedOffset_;  // per sorted_ item: byte offset of its skinned vertices, or kNotSkinned
    size_t skinPaletteBytes_ = 0;
    std::vector<size_t> materialOffsets_;                // per material: offset of its block this frame
    RenderStats stats_;
    // render graph and renderer features
    RenderGraph graph_;
    FrameBuild build_;
    std::vector<RendererFeatureEntry> featureEntries_;
    std::vector<ActiveFeature> features_;
    uint64_t featureRegistryVersion_ = 0;
    std::vector<std::string> featureErrors_;
    ShaderHandle builtinShaders_[5] = {};
    MaterialHandle builtinMaterials_[5] = {};
    ShadowDebugView shadowDebug_ = ShadowDebugView::None;
    MaterialHandle shadowDebugMaterial_ = 0;  // shadowdebug.slang (0: unavailable)
    std::array<float, 4> shadowDebugValues_[2] = {};  // what its block holds now (mode, cascades drawn)
    // GPU timing: three timestamps per frame in flight (start, shadows done, end)
    rhi::QueryPool timestamps_ = {};
    bool timestampsWritten_[rhi::Device::kFramesInFlight] = {};
    float timestampPeriodNs_ = 0.0f;
};

}  // namespace me::render
