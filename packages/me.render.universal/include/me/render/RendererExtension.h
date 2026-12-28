#pragma once
// Renderer extensions: what other packages draw with the Universal Render Pipeline (terrains:
// me.terrain, water: me.water, visual effects: me.vfx). The renderer knows none of them: a package
// registers an ExtensionType when it is loaded (and removes it when it is unloaded), and every
// SceneRenderer creates one RendererExtension of each type.
//
// Scene geometry (terrains, water): drawn like the scene's own objects, so a view that has some has
// opaque content (the depth prepass, MSAA). Called while prepare() says there is something to draw:
//   collect()          per view, from the world: what to draw (WorldView::collectLighting), kept in
//                      SceneLighting::extensions[id] (the extension's own type)
//   prepare()          per view, early in render(): uploads, culling; true = something to draw
//   record()           after the sky and fog: compute passes of its own (waves)
//   drawPrepass()      inside the camera's depth + normals prepass
//   drawOpaque()       inside the camera's opaque pass
//   drawDisoccluded()  with occlusion culling: what the first of the two draws of the camera's depth left out by mistake
//                      (ExtensionCulling, for extensions that give their parts to it in prepare())
//   drawShadows()      inside each cascade of the main light
//   recordAfterSky()   passes after the opaque objects and the sky (water surfaces)
//   cameraInside()     the camera is inside it (under water): aerial perspective and fog are skipped,
//                      recordCameraInside() draws instead
//
// Effects (particles): simulated on the GPU and drawn over the scene; they are not scene geometry,
// so they turn on neither the prepass nor MSAA. These are called on every extension of the
// renderer, whatever prepare() said, in this order:
//   beginView()                once per view, when the scene's items are sorted and before the frame's
//                              buffers are written: what this view shows, the materials it draws with
//   recordSimulation()         with the frame's first passes: compute that runs before anything is drawn
//   recordViewCompute()        before the depth prepass: compute over this view (lights into clusters, sorting)
//   drawOpaqueEffects()        inside the camera's opaque pass, after the scene and drawOpaque()
//   drawShadowEffects()        inside each cascade of the main light
//   recordBeforeTransparent()  before the transparent pass: copies of the camera's depth and color
//   readTransparent()          what its draws in the transparent pass sample
//   transparentDraws()         its draws in the transparent pass; the renderer orders them with the
//   drawTransparent()          scene's transparent items (queue, then far to near) and calls back
//   lights()                   lights its effects emit, for every lit material ("extension lights": frame set bindings 18, 19)
//   lightmaps()                the textures of baked light every lit material reads (bindings 36, 37)
//   particlePipelineLayout()   the pipeline layout of shaders whose vertices are particles
//   effects()                  the one that plays SceneLighting::effects answers the renderer's effect API
//
// Light found with rays (me.livelight): an extension can take over how the light from the surroundings is found, and the
// renderer keeps the rest (accumulation over frames, filter, materials):
//   tracesLight()              once per view, before the lights are set up: what it does in this view
//   recordTracedLight()        in place of the trace of screen-space GI
//   recordTracedReflections()  after the screen-space reflections: what they did not find
//   recordTracedShadows()      in place of the contact shadows: the main light's shadow of every pixel
// and when something changes: invalidateAsset(), dropTarget().
//
// Extensions use the renderer through its public functions (me/render/SceneRenderer.h and the layers
// under it: meshes and materials by handle, the frame's sets and items); what a pass needs of the
// frame comes in ExtensionFrame, ExtensionDraw and ExtensionShadowDraw.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/RenderComponents.h"
#include "me/rhi/Rhi.h"
#include "me/world/Builtins.h"

namespace me {
class World;
class ClientHost;
class WorldHost;
struct QualityLevel;
}  // namespace me

namespace me::render {

class SceneRenderer;
class PostProcess;
struct SceneView;
struct DrawItem;
struct SceneLighting;
struct RenderStats;
struct EffectStats;
struct ShadowCascade;

// What an extension gets to create its GPU objects.
struct ExtensionInit {
    rhi::Device* device = nullptr;
    PostProcess* post = nullptr;  // shared GPU helpers (shader modules, dummy resources); nullptr in tests without shaders
    rhi::ResourceSetLayout frameSetLayout = {};
    // The other sets every shader of the renderer shares (pipeline layouts of an extension's own):
    rhi::ResourceSetLayout textureSetLayout = {};  // set 1: a material's textures (MaterialSystem::materialTextureSet)
    rhi::ResourceSetLayout inputSetLayout = {};    // set 2: pass inputs (SceneRenderer::allocateInputSet)
    rhi::ResourceSetLayout textureTableLayout = {};  // the textures of all materials (MaterialSystem::textureTable), if there is a table
    std::string shaderDirectory;                   // the renderer's compiled shaders ("<name>.<entry>" + rhi::shaderFileSuffix)
    size_t bufferAlignment = 256;                  // of uniform / storage buffer offsets on this device
    uint32_t lightClusters = 0;                    // clusters of the light grid (frame set binding 3; ExtensionLights::bins)
};

/// Occlusion culling of what an extension draws with its own shaders (docs/design/gpu-driven.md, section 5): the patches of
/// a terrain. A part is an instance of a draw, with its bounds. The GPU leaves out the parts hidden behind what the camera
/// drew, exactly like the scene's objects, and the extension draws the rest with draw() in place of its own drawIndexed.
class ExtensionCulling {
public:
    /// One instanced draw: the parts [first, first + count).
    struct Batch {
        uint32_t first = 0, count = 0;
        uint32_t indexCount = 0, firstIndex = 0;
        int32_t vertexOffset = 0;
    };
    struct Part {
        Vec3 boundsMin, boundsMax;  // render space; everything its vertices can reach
        uint32_t batch = 0;
    };
    static constexpr uint32_t kNone = UINT32_MAX;
    virtual ~ExtensionCulling() = default;
    /// In prepare(): the parts in the camera's frustum and their instance data (`stride` bytes each, a multiple of 16).
    /// Returns what draw() wants, or kNone: no occlusion culling in this view, the extension draws them itself.
    virtual uint32_t add(std::span<const Batch> batches, std::span<const Part> parts, const void* instances, uint32_t stride) = 0;
    /// In drawPrepass(), drawOpaque() and drawDisoccluded(): a batch without its hidden parts. Binds the instances to vertex
    /// buffer 1; pipeline, sets, vertices and indices are the extension's.
    virtual void draw(rhi::CommandList& cmd, uint32_t added, uint32_t batch, bool disoccluded = false) const = 0;
};

// One view of render().
struct ExtensionFrame {
    RenderGraph* graph = nullptr;  // (beginView: not begun yet, no passes there)
    uint32_t frameIndex = 0;
    uint32_t target = 0;         // the render target drawn into (SceneRenderer::target): what is kept per target
    const SceneView* view = nullptr;
    const void* data = nullptr;  // what collect() stored for this extension (nullptr: nothing)
    Vec3 origin;                 // render space = world space - origin (positions in `data` are world space)
    Vec3 camera;                 // render space
    Mat4 viewProj;               // without jitter, reversed depth: Frustum::fromViewProj(viewProj, true)
    float lodScale = 1.0f;       // view resolution / field of view (1080 lines at 60 degrees = 1)
    uint32_t width = 0, height = 0;
    double time = 0.0;           // SceneView::time
    float farPlane = 1000.0f;
    const QualityLevel* quality = nullptr;
    bool reflections = false;    // screen-space reflections are on in this view
    bool leaves = false;         // there are materials that light shines through (SurfaceType::Leaves: leaves, curtains)
    bool ambientOcclusion = false;  // GTAO runs and darkens creases, also of light an extension finds (RendererExtension::tracesLight)
    const std::vector<ShadowCascade>* cascades = nullptr;  // main light cascades drawn this frame (or nullptr)
    ExtensionCulling* culling = nullptr;  // prepare(): takes parts for occlusion culling; stays valid for the draws of this view
    // The camera's descriptor set and frame data offset: filled later in render(), read in passes.
    const rhi::ResourceSet* frameSet = nullptr;
    const size_t* frameOffset = nullptr;
    std::function<void(RGBuilder&)> reads;  // declares the shadow maps and the environment a pass samples
};

struct ExtensionDraw {
    rhi::ResourceSet frameSet = {};
    uint32_t frameOffset = 0;
    uint32_t materialOffset = 0;  // the default material's block (set 0 binding of the material)
    RenderStats* stats = nullptr;  // this render()'s counters: an extension adds the draw calls it records
};

/// A draw of an extension inside the transparent pass (RendererExtension::transparentDraws). The renderer
/// orders them with the scene's transparent items: by queue, then far to near.
struct ExtensionTransparentDraw {
    float distance2 = 0.0f;  // squared distance to the camera
    int32_t queue = 0;       // the render queue of its shader (ShaderRenderState::queue)
};

/// "Extension lights": lights an extension computes on the GPU (the particle lights of me.vfx), read by every
/// lit material through the frame set (me_lighting.slang: meExtensionLight*): the lights and, per cluster of
/// the light grid (the clusters of ExtensionFrame), which of them reach it. The extension fills both buffers
/// itself (its own binning kernel); the renderer only binds them in every frame set and tells the shaders the
/// stride (meFrame.extensionLights). `binned` says whether this view's bins are filled.
struct ExtensionLights {
    rhi::Buffer lights = {};  // binding 18: MELight (shaders/lib/me_lighting.slang), 6 float4 each
    rhi::Buffer bins = {};    // binding 19: per cluster a count, then binStride - 1 light indices
    uint32_t binStride = 0;   // uints per cluster (at least 2)
    bool binned = false;      // this view has such lights (FrameData::extensionLights)
};

/// Lightmaps an extension brings (package me.lightmaps): every lit material reads them where an object's SurfaceLight says
/// (SurfaceLightSource::Lightmap). Layers and what a texel holds: shaders/lib/me_baselight.slang.
struct ExtensionLightmaps {
    rhi::TextureView light = {};  // binding 36, a 2D array: irradiance / pi x kLightmapScale (nits)
    rhi::TextureView data = {};   // binding 37, a 2D array: directions with openness, and shadow masks
};
inline constexpr float kLightmapScale = 0.25f;  // (keeps white in ten suns inside a half float)

/// What the renderer's effect API (SceneRenderer::effectStats, effectError, prewarmEffect; the error mesh
/// where a broken effect plays) asks the extension that plays SceneLighting::effects (package me.vfx).
class EffectPlayer {
public:
    virtual ~EffectPlayer() = default;
    virtual bool failed(uint64_t asset) = 0;                  // the effect cannot be loaded or compiled
    virtual std::string error(uint64_t asset) const = 0;      // why ("" if it can be shown)
    virtual bool prewarm(uint64_t asset) = 0;                 // the shader warm-up: loads it (false: it cannot be)
    virtual void stats(EffectStats& out) const = 0;           // what the last render() drew
};

/// What the shader warm-up asks an extension for (SceneRenderer::prewarmEngine, docs/design/pipeline-cache.md):
/// the pipelines it will need with these targets. Called inside an rhi::AsyncPipelines scope, so the
/// extension just calls its own (cached) pipeline getters and they compile on the pipeline threads.
struct ExtensionPrewarm {
    rhi::Format color = rhi::Format::Undefined;   // the camera's color while drawing
    rhi::Format depth = rhi::Format::Undefined;   // the camera's depth
    uint32_t samples = 1;                         // MSAA of the camera targets
    bool prepass = false;                         // the depth + normals prepass is drawn
    rhi::Format shadowFormat = rhi::Format::Undefined;  // Undefined: no shadows
    bool depthClamp = false;                      // shadow casters are clamped to the near plane
    const QualityLevel* quality = nullptr;
};

/// What an extension finds with rays in a view (RendererExtension::tracesLight).
struct ExtensionTracing {
    bool light = false;        // the light from the surroundings (replaces screen-space GI and every bake on opaque surfaces)
    bool reflections = false;
    bool sunShadows = false;   // of opaque surfaces
    bool memory = false;       // the light around the camera (recordTracedMemory): for screen-space GI where the picture has none, and with
                               // `light` for what shines through leaves and curtains
    bool memoryReady = false;  // memory: everything that stands there is known to the rays
    // light: its image has 1 / divisor of the render resolution in each axis; how it is accumulated and filtered
    uint32_t divisor = 2;
    uint32_t filterPasses = 3;
    uint32_t maxHistory = 32;  // frames
    // how far above what a pixel knows a single bright sample may be, times its mean (and twice that, times its noise): the rest is
    // cut off. Lower is calmer, but light that few samples find is missing
    float brightSample = 4.0f;
    float intensity = 1.0f;    // multiplies the light from the surroundings
    // light: how small the things are that it knows about: meters, and meters per meter of view depth (the larger one counts;
    // 0: as small as its pixels). Ambient occlusion beside it reaches this far and no farther, so that nothing darkens twice
    float detail = 0.0f, detailByDepth = 0.0f;
    float minSmoothness = 0.5f;  // reflections: of the surfaces that show them (faded in over 0.15)
    bool any() const { return light || reflections || sunShadows || memory; }
};

/// The view's images for passes that trace rays from its pixels. All at render resolution.
struct ExtensionTraceInputs {
    const ExtensionFrame* frame = nullptr;
    RGTexture depthPyramid;   // linear view depth (65000: nothing there), mips
    RGTexture normals;        // world space, 0..1; alpha 0: none known
    RGTexture motion;         // uv units, this frame - last
    RGTexture colorHistory;   // last frame's opaque picture, pre-exposed, its view depth in alpha; none after a cut
    uint32_t colorHistoryMips = 1;
    float historyExposure = 0.0f;  // this frame's pre-exposure over the history's (0: no history)
    float preExposure = 1.0f;
    Mat4 invProj;             // of the (jittered) projection the depth was drawn with
    bool cut = false;         // nothing of the frames before belongs to this view
};

/// What moves with the camera in it or beside it, a car or a train: the light inside belongs to it, not to the places in the world it
/// comes through.
struct ExtensionHome {
    uint32_t id = 0;       // never the same for two; 0: there is none
    float toHome[3][4]{};  // render space -> its own space (rows, m)
    Vec3 low, high;        // what is in it, in its space
    float share = 0.0f;    // 0..1: how much its probes count (less when the camera is about to be too far away)
};

struct ExtensionShadowDraw {
    rhi::CommandList* cmd = nullptr;
    rhi::ResourceSet casterSet = {};
    uint32_t frameOffset = 0, materialOffset = 0;
    int cascade = 0;
    rhi::Format depthFormat = rhi::Format::Undefined;
    bool depthClamp = false;
    RenderStats* stats = nullptr;  // this render()'s counters (shadowDrawCalls)
};

class RendererExtension {
public:
    virtual ~RendererExtension() = default;
    virtual bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) = 0;
    virtual void shutdown() = 0;

    virtual bool prepare(const ExtensionFrame& /*frame*/) { return false; }
    virtual bool record(const ExtensionFrame& /*frame*/) { return true; }
    virtual void drawPrepass(RGContext& /*c*/, const ExtensionDraw& /*d*/) {}
    virtual void drawOpaque(RGContext& /*c*/, const ExtensionDraw& /*d*/) {}
    /// The parts ExtensionCulling found visible after all, drawn right after the test: into the prepass or the opaque pass.
    virtual void drawDisoccluded(RGContext& /*c*/, const ExtensionDraw& /*d*/, bool /*prepass*/) {}
    virtual void drawShadows(const ExtensionShadowDraw& /*d*/) {}
    virtual void recordAfterSky(RenderGraph& /*graph*/, RGTexture /*color*/, RGTexture /*depth*/) {}
    virtual bool cameraInside() const { return false; }
    virtual void recordCameraInside(RenderGraph& /*graph*/, RGTexture /*color*/, RGTexture /*depth*/) {}
    virtual void invalidateTexture(uint64_t /*asset*/) {}  // a texture changed (0: all of them)
    virtual void addStats(RenderStats& /*stats*/) const {}
    /// The shader warm-up: ask for every pipeline this extension draws with (see ExtensionPrewarm).
    /// An extension without it still works; its pipelines are then made by the warm-up render or,
    /// failing that, during gameplay (the coverage test reports them).
    virtual void prewarm(const ExtensionPrewarm& /*p*/) {}

    // ---- effects (see the top of this file): called on every extension, whatever prepare() said
    virtual void beginView(const ExtensionFrame& /*frame*/) {}
    virtual void recordSimulation(const ExtensionFrame& /*frame*/) {}
    virtual void recordViewCompute(const ExtensionFrame& /*frame*/) {}
    virtual void drawOpaqueEffects(RGContext& /*c*/, const ExtensionDraw& /*d*/) {}
    virtual void drawShadowEffects(const ExtensionShadowDraw& /*d*/) {}
    /// color / depth: the camera's targets, invalid while nothing was drawn into them.
    virtual void recordBeforeTransparent(const ExtensionFrame& /*frame*/, RGTexture /*color*/, RGTexture /*depth*/) {}
    virtual void readTransparent(RGBuilder& /*b*/) {}
    /// Appends this view's draws; drawTransparent() gets the index of one among those it appended.
    virtual void transparentDraws(std::vector<ExtensionTransparentDraw>& /*out*/) const {}
    virtual void drawTransparent(RGContext& /*c*/, const ExtensionDraw& /*d*/, uint32_t /*index*/) {}
    virtual bool lights(ExtensionLights& /*out*/) const { return false; }  // true: it has such lights (the first one wins)
    virtual bool lightmaps(ExtensionLightmaps& /*out*/) const { return false; }  // true: it has them (the first one wins)
    virtual rhi::PipelineLayout particlePipelineLayout() const { return {}; }
    /// Light found with rays (see the top of this file). The first extension that says it does anything does it all.
    virtual ExtensionTracing tracesLight(const ExtensionFrame& /*frame*/) { return {}; }
    /// lightA, lightB (RGBA16F, at the resolution of `divisor`; a texel stands for the first pixel of its block): what
    /// ssgi.slang's csSsgiTrace writes. False: nothing recorded, the screen is asked instead.
    virtual bool recordTracedLight(const ExtensionTraceInputs& /*in*/, RGTexture /*lightA*/, RGTexture /*lightB*/) { return false; }
    /// probes: the probes of screen-space GI's memory of light (shaders/lib/me_lightmemory.slang; placed by MEFrame::lightMemory);
    /// distances: how far they see (the same file; both invalid: not wanted yet, only the scene
    /// is made ready); all: every probe has its turn in this frame, not a part of them. False: nothing recorded, the probes keep what they have.
    virtual bool recordTracedMemory(const ExtensionTraceInputs& /*in*/, RGTexture /*probes*/, RGTexture /*distances*/, bool /*all*/) { return false; }
    /// screen: this frame's screen-space reflections (may be none); out: the same with colors where rays were needed
    /// (rgb pre-exposed, w = -confidence).
    virtual bool recordTracedReflections(const ExtensionTraceInputs& /*in*/, RGTexture /*screen*/, RGTexture /*out*/) { return false; }
    /// out (RGBA8, render resolution): r = 1 lit, 0 in shadow.
    virtual bool recordTracedShadows(const ExtensionTraceInputs& /*in*/, RGTexture /*out*/) { return false; }
    virtual void invalidateAsset(uint64_t /*asset*/) {}  // an asset changed on disk (0: all of them)
    virtual void dropTarget(uint32_t /*target*/) {}      // a render target is gone: what was kept for it
    virtual EffectPlayer* effects() { return nullptr; }
    /// Before recordTracedMemory: what the camera rides in, which gets probes of its own. was: last frame's id for this view, kept while
    /// it can be.
    virtual ExtensionHome tracedHome(const ExtensionTraceInputs& /*in*/, uint32_t /*was*/) { return {}; }
};

/// A camera of this frame, for what an extension adds to the scene's objects near it (ExtensionType::items).
struct ItemView {
    Vec3 position;          // world space
    float farPlane = 1000.0f;
    float lodScale = 1.0f;  // how large things look: 1 = 60 degrees of view, more = zoomed in
};

/// A model an extension draws that is no entity (ExtensionType::solids).
struct ExtensionSolid {
    Model model;
    Transform pose;
};

struct ExtensionType {
    std::string id;  // the package: "me.terrain"
    int order = 0;   // lower runs first (prepare, draws)
    std::function<std::unique_ptr<RendererExtension>()> create;  // nullptr: data only (collect / services)
    // Fills `out` (the extension's own data, created on first use) from the world for one view.
    // `client`: the client world's host (interpolated transforms, the server's clock: me/runtime/WorldHost.h)
    // or nullptr. An extension needs nothing of the network to place what it draws.
    std::function<void(const World& world, const WorldHost* client, SceneLighting& lighting, std::shared_ptr<void>& out)> collect;
    // The nearest solid surface the type draws along a ray (unit direction), within maxDistance: what it draws is no
    // Model, and it hides what is behind it from the pointer of in-game screens (package me.ui). nullptr: nothing solid.
    std::function<bool(const World& world, Vec3 origin, Vec3 direction, float maxDistance, float& distance)> raycast;
    // Appends the models it draws through `items` that may be in the way from one point to another: they hide in-game
    // screens from the pointer as an entity's Model does (their triangles are tested by the caller). nullptr: none.
    std::function<void(const World& world, SceneRenderer& renderer, Vec3 from, Vec3 to, std::vector<ExtensionSolid>& out)> solids;
    // Appends objects that are no entities (trees of me.vegetation) to those a frame draws, once for all of its cameras:
    // they get everything an entity's model has (levels of detail, culling on the GPU, shadows, batching). Positions are
    // world space. Keep the order the same from frame to frame.
    std::function<void(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& out)> items;
    // Gives objects their own light (DrawItem::light where nothing has given one yet, waitsForBake) once per frame, when every
    // item is collected, in the order of the types: what is exact for a surface (lightmaps) before what is near it.
    std::function<void(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& items)> light;
    // Functions of the package the renderer calls (a type the two agree on).
    std::shared_ptr<const void> services;
    /// The lowest renderer tier it runs on (docs/design/rhi.md): Compat (every device) or Full
    /// (skipped on a Compat device, which says so). Declared by every type.
    rhi::Tier tier = rhi::Tier::Compat;
};

class RendererExtensionRegistry {
public:
    static RendererExtensionRegistry& instance();
    void add(ExtensionType type);  // replaces a type with the same id
    void remove(std::string_view id);
    const ExtensionType* find(std::string_view id) const;
    const std::vector<ExtensionType>& types() const { return types_; }  // by order, then id
    // Changes whenever the registry does (renderers then recreate their extensions).
    uint64_t version() const { return version_; }

    // The services of a type (nullptr when the package is not loaded).
    template <class T>
    const T* services(std::string_view id) const {
        const ExtensionType* t = find(id);
        return t && t->services ? static_cast<const T*>(t->services.get()) : nullptr;
    }

private:
    std::vector<ExtensionType> types_;
    uint64_t version_ = 1;
};

}  // namespace me::render
