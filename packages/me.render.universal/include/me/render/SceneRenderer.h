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
//   set 0, binding 18/19  lights of renderer extensions (particle lights) and their cluster bins (ExtensionLights)
//   set 1, binding N  the material's texture in slot N (combined image sampler)
//   set 0, binding 29 the cubes of the reflection probes (their records are in binding 2, found through the clusters)
//   set 0, binding 25 the values of all materials, then of entities with their own (SceneInstance::pad[0] points into them)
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
// Render path (how lights reach pixels) is chosen with setRenderPath(). The renderer's own is
// clustered forward (ClusteredForward.h) - the view frustum is split into a 3D grid of clusters,
// every frame each light is assigned to the clusters its range touches, and a pixel only loops
// over the lights of its own cluster. Other paths come from packages as lighting paths
// (LightingPath.h; Deferred: package me.render.deferred): they take over the lit opaque materials
// and read the same clusters and shadow maps; everything else stays clustered forward.
//
// Skinned meshes (.mesh files with skin weights): a DrawItem that carries a bone palette (from
// me::skinPoseSource(), package me.animation) is deformed once per frame by a compute pass
// ("Skinning", before everything else) into a per-frame vertex buffer; every later pass draws that
// buffer like a static mesh, so shader graphs see the posed vertices in object space and the
// shadow passes need nothing special. The blend shapes of a mesh that are not 0 this frame (DrawItem::shapes) are worked out
// by the same pass, before the bones or without any (docs/design/blend-shapes.md). Without a palette the mesh is drawn as stored (bind pose).
// Meshes deformed on the CPU (DrawItem::vertices: cloth) are copied into the same buffer by the pass
// before it ("Deformed Meshes") and are from then on what skinned ones are: "posed" below means both.
//
// Visual effects (package me.vfx, SceneLighting::effects): GPU particles simulated once per
// frame and drawn per view by the package's renderer extension (RendererExtension.h says where an
// extension's passes go; packages/me.vfx/render/Vfx.h what they do). Their outputs are shaders
// like materials (vertexSource ParticleQuad / ParticleMesh) drawn with the extension's pipeline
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
//   set 3, binding 0  the textures of all materials (MaterialSystem::textureTable(); only where the device has tables)
#include "me/render/Hdr.h"
#include "me/render/LightingPath.h"
#include "me/render/RendererExtension.h"
#include "me/render/VisibilitySystem.h"
#include "me/render/SceneTypes.h"
#include "me/render/UiTexture.h"

namespace me::render {

class ClusteredLights;
class ShadowPlanner;
class PostProcess;
class Sky;
class Fog;
class Clouds;
class ReflectionProbes;
class ProbeLights;
class Decals;
struct GpuLight;
class TerrainRenderer;
class ScreenEffects;
class LensLight;
struct Frustum;
class ScreenSpaceGI;
class UiTexturePass;

// The class is built in layers, each a class of its own that sees the ones below it:
//   GpuResources (GpuResources.h)      the device's objects: buffers, images, meshes, textures, their loading
//   PipelineCache (PipelineCache.h)    shaders and the pipelines made of them (main, variants, prepass, shadow)
//   MaterialSystem (MaterialSystem.h)  materials: a shader, property values, textures
//   VisibilitySystem (VisibilitySystem.h)  what a frame draws where: its sorted items, the casters of every shadow view
//   SceneRenderer                      the frame: targets, shadow maps, passes, features, extensions
// Their public functions are this class's (the public API did not change with the split); friends of the renderer
// (its passes, the packages' renderer extensions) see the layers' protected members through it.
class SceneRenderer : public VisibilitySystem {
public:
    SceneRenderer();
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    // maxMaterials: how many materials can exist at once (previews need only a few).
    bool init(rhi::Device& context, const std::string& shaderDirectory, std::string* error, uint32_t maxMaterials = 4096);
    void shutdown();
    // What a Model shows when its mesh could not be loaded (a cube drawn with the error material) and the error
    // material itself (error.slang: a magenta checker, unlit): what materialFor() gives for 0 and for broken assets.

    // How lights are applied (Project Settings > Rendering). Paths other than clustered forward need a package
    // that registers them (LightingPath.h); without it the renderer stays clustered forward.
    void setRenderPath(RenderPath path) { renderPath_ = path; }
    RenderPath renderPath() const { return renderPath_; }
    /// The path that lights the scene now: renderPath(), or ClusteredForward when no lighting path implements it here.
    RenderPath activeRenderPath() const { return lightingPath_ ? renderPath_ : RenderPath::ClusteredForward; }
    /// Opaque items the lighting path drew in the last render() (0: every item was lit forward).
    size_t lightingPathItems() const { return lightingPathItems_; }
    // At most this many lights per view (the nearest win); directional lights count too.
    void setMaxLights(uint32_t count) { maxLights_ = count; }
    /// Lights -> clusters on the GPU (a compute pass) or the CPU (Project Settings > Rendering;
    /// docs/design/gpu-culling.md). Auto: the GPU from kGpuLightsFrom lights in the view.
    void setLightAssignment(GpuWork mode) { lightAssignment_ = mode; }
    /// Culling of the camera and the shadow cascades on the GPU, drawn with (multi-)draw indirect (Project
    /// Settings > Rendering). Auto: from kGpuCullingFrom opaque items, or kGpuCullingFromSkinned animated ones. Without
    /// rhi::Caps::multiDrawIndirect (WebGPU) every batch that may show is a call of its own.
    void setGpuCulling(GpuWork mode) { gpuCulling_ = mode; }
    /// Objects hidden behind others are not drawn (Project Settings > Rendering): needs culling on the GPU. The picture
    /// is the same. Auto: from kOcclusionFrom opaque items or
    /// kOcclusionFromTriangles triangles of them, or from kOcclusionFromParts terrain patches in the camera's view; On: whenever the GPU culls. Then casters hidden behind others,
    /// seen from the sun, are left out of its shadow maps too (on devices without multi-draw only with On: every batch would
    /// be two calls per cascade).
    void setOcclusionCulling(GpuWork mode) { occlusionCulling_ = mode; }
    /// The depth of the opaque objects first, so that only the surfaces one sees are lit (docs/design/depth-prepass.md; Project
    /// Settings > Rendering). Ambient occlusion and the other effects that read the depth need it anyway: this is about views
    /// without them. Auto: with alpha-clipped materials or from kDepthPrepassFromLights lamps in the scene.
    void setDepthPrepass(GpuWork mode) { depthPrepass_ = mode; }
    bool lastDepthPrepass() const { return lastDepthPrepass_; }  // of the last view: drawn without effects asking for it
    static constexpr uint32_t kDepthPrepassFromLights = 4;
    /// Materials of one shader graph share draws (docs/design/draw-call-batching.md; Project Settings > Rendering): on by
    /// default. Off: every material is drawn by itself (the picture is the same).
    void setMaterialBatching(bool on) { batchMaterials_ = on; }
    static constexpr uint32_t kGpuLightsFrom = 128;
    static constexpr uint32_t kGpuCullingFrom = 256;
    static constexpr uint32_t kGpuCullingFromSkinned = 64;
    static constexpr uint32_t kOcclusionFrom = 1024;
    static constexpr uint32_t kOcclusionFromTriangles = 1'000'000;
    static constexpr uint32_t kOcclusionFromParts = 64;
    /// Occlusion culling of shadow casters by itself (tests, measurements).
    void setCasterOcclusionCulling(bool on) { casterOcclusion_ = tileOcclusion_ = on; }
    void setTileOcclusionCulling(bool on) { tileOcclusion_ = on; }  // of local lights' tiles alone
    bool lastCastersOcclusionCulled() const { return lastCasterOcclusion_; }
    bool lastTilesOcclusionCulled() const { return lastTileOcclusion_; }  // (of local lights' tiles that were drawn)
    /// What the last render() ran on the GPU (tests, statistics).
    bool lastLightsOnGpu() const { return lastLightsOnGpu_; }
    bool lastCulledOnGpu() const { return lastCulledOnGpu_; }
    bool lastOcclusionCulled() const { return lastOcclusion_; }
    // Shadows (Project Settings > Rendering > Shadows). Cheap to call every frame: shadow maps
    // are only recreated when a size or the precision changes. Until called: no shadows.
    // On the Compat tier the expensive parts are limited (tierLimits).
    void setShadowSettings(const ShadowSettings& settings);
    const ShadowSettings& shadowSettings() const { return shadowSettings_; }
    // What the GPU may spend (Project Settings > Rendering > Quality): post-processing, AA,
    // volumetrics. Cheap to call every frame. On the Compat tier limited by tierLimits.
    void setQuality(const QualityLevel& quality);
    const QualityLevel& quality() const { return quality_; }
    /// Added to the mip level of every material texture: a picture drawn smaller and scaled up keeps its textures sharp
    /// (Upscaler::mipBias). A change makes the materials' texture sets again; meant for the game's quality, not per view.
    void setTextureMipBias(float bias);
    float textureMipBias() const { return mipBias_; }
    /// The views rendered while this is on are the ones frame generation makes frames for (FrameGeneration.h): the one
    /// that fills the game's window.
    void setGenerateFrames(bool on) { generateFrames_ = on; }
    /// The upscaler that drew the last view (its id), empty: none.
    const std::string& lastUpscaler() const { return lastUpscaler_; }
    /// What the Compat tier renders of a quality level and of the shadow settings (docs/design/rhi.md):
    /// clouds at most low (1), volumetric fog on 16-pixel tiles with at most 32 slices, no ambient
    /// occlusion (GTAO) and no screen-space reflections, water at most low (1), at most 2 shadow
    /// cascades. The Full tier renders them as set.
    static QualityLevel tierLimits(const QualityLevel& quality, rhi::Tier tier);
    static ShadowSettings tierLimits(const ShadowSettings& shadows, rhi::Tier tier);
    // The pre-exposure of the last render() (lights were multiplied by it).
    float lastPreExposure() const { return preExposure_; }
    // How far away the automatic focus of the depth of field is in the current target, m.
    float focusDistance() const;

    // Something changed on disk (re-import, edited material): drops what was loaded from this
    // asset (mesh, texture, shader, material) and every material that may depend on it.
    void invalidateAsset(uint64_t assetId);
    void invalidateAllAssets();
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
    // previous image view stays valid until the GPU is done with it (deferred destruction). Cheap when the size
    // is the same; may be called while a frame is recorded (a new image is made ready with Device::immediate).
    bool ensureTarget(uint32_t width, uint32_t height);
    /// The current target's picture is shown on an HDR display (AppWindow::hdr(), me/render/Hdr.h): half floats with values
    /// above 1, tonemapped to the display's peak. Before ensureTarget(), which makes the picture in the other format when
    /// this turns on or off. A state that is not active: an ordinary picture, as every target starts.
    void setHdr(const HdrState& state);
    const HdrState& hdr() const { return targets_[current_].hdr; }

    // Records drawing into `cmd`. Afterwards the color image is in SHADER_READ_ONLY_OPTIMAL. Positions
    // are world positions; the GPU gets them relative to a render origin near the camera (see SceneView::renderOrigin).
    void render(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items);

    // ---- pictures of several cameras (render::ClientFrame puts a game's cameras together with these)
    // Each records into `cmd` after render() and leaves the images in SHADER_READ_ONLY_OPTIMAL, like render().
    /// The current target's picture into a render texture (GpuResources::renderTextureSize, Camera::targetTexture),
    /// from its top-left corner (the target has the texture's size). A texture whose size changed is made again
    /// here (the materials that show it pick up the new image). False: no render texture.
    bool copyToRenderTexture(rhi::CommandList& cmd, uint64_t assetId);
    /// The current target's picture into `target`'s at pixel (x, y), cut at its edges: a camera's part of the screen.
    void copyToTarget(rhi::CommandList& cmd, TargetHandle target, uint32_t x, uint32_t y);
    /// Fills the current target's picture with a color (sRGB-encoded, 0..1): the screen where no camera draws.
    void clearPicture(rhi::CommandList& cmd, const float color[4]);

    // ---- UI drawn into render textures (me/render/UiTexture.h; package me.ui: UiDocument::targetTexture)
    /// Queues this frame's picture of a UI for its render texture (a later one for the same texture replaces it).
    void queueUiTexture(UiTextureDraw draw);
    /// Queues a masked part of a UI (soft edges, image masks) and says where its picture will be: draw that in its place.
    /// `uiFrame`: the caller's UI frame (ImGui::GetFrameCount()); a new one drops what the last one queued. False: it cannot
    /// be drawn (nothing in it, no shader).
    bool queueUiLayer(UiLayerDraw draw, uint64_t uiFrame, UiLayer& out);
    /// The view behind UiLayer::texture ({}: not a layer's), for a UI that shows a layer inside a render texture.
    rhi::TextureView uiLayerView(uint64_t texture) const;
    /// How many times drawUiTextures() drew the queue: a UI that is not queued every frame sees here whether its last
    /// picture was drawn (a frame can be dropped while the window changes).
    uint64_t uiTexturesDrawn() const { return uiTexturesDrawn_; }
    /// Draws the layers and what was queued this frame into the render textures and empties the queue; the textures are readable
    /// afterwards (SHADER_READ_ONLY). render::ClientFrame::renderGameView calls it before every camera, so a camera that
    /// sees an in-game screen shows this frame's UI on it. Leaves the current target as it was.
    void drawUiTextures(rhi::CommandList& cmd, uint32_t frameIndex);

    // Renderer features (Project Settings > Rendering > Renderer Features). Cheap to call every
    // frame: features are recreated only when the list (or a registered type) changes.
    void setFeatures(const std::vector<RendererFeatureEntry>& entries);
    // Problems of the last setFeatures() (unknown types, ...), for the editor.
    const std::vector<std::string>& featureErrors() const { return featureErrors_; }

    // The render graph of the last render(): its passes, their GPU time, culling (Frame Debugger).
    const RenderGraph& graph() const { return graph_; }

    // ---- for renderer features and other code that records into this renderer's passes
    // Makes sure a material's property block is uploaded this frame (materials drawn by a feature
    // that no object uses). Call while the graph is being built (RendererFeature::record).
    void useMaterial(MaterialHandle material);
    /// With texture streaming: the material's textures are there with a side of at least `side` texels. Ask in every frame until
    /// they are (they are loaded meanwhile), and as long as they are needed.
    bool materialTexturesAtLeast(MaterialHandle material, uint32_t side);
    /// Cheap to call every frame; switching it on or off loads the textures again.
    void setTextureStreaming(const TextureStreaming& settings);
    /// Every view was looked at from where its camera is now, and no texture gets sharper any more (TextureStreamingInfo::sharp).
    bool texturesSharp() const;
    // Records the draws of DrawRenderers / a full-screen material into the current raster pass
    // (inside RGExecute of a pass declared like RenderContext does it).
    void recordDrawRenderers(RGContext& ctx, const DrawRenderersSettings& settings);
    void recordFullScreen(RGContext& ctx, MaterialHandle material, RGTexture source, RGTexture depth);

    /// Debug views of the shadows (the editor's Scene view): the cascade of each pixel, the shadow texels on
    /// the surfaces, what was redrawn this frame, the contact shadow mask. None (default): no pass, no cost.
    enum class ShadowDebugView : uint8_t {
        None, Cascades, TexelDensity, Updates, ContactShadows,
        SsgiLight, SsgiAccumulated, SsgiRaw, SsgiVisibility, SsgiHistory,  // screen-space GI (docs/design/ssgi.md §5.4)
        LightSources  // where every surface takes its base light from (docs/design/base-light.md)
    };
    void setShadowDebugView(ShadowDebugView view) { shadowDebug_ = view; }
    ShadowDebugView shadowDebugView() const { return shadowDebug_; }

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

    /// Makes the pipeline of a recipe (false: the shader is gone or cannot be loaded; skipped quietly).
    bool prewarmRecipe(const PipelineRecipe& recipe);
    /// Takes a picture of a reflection probe now, for its .reflectionprobe file (the editor's Bake): what the renderer draws of
    /// `items` (world positions) around it with `view`'s lights and surroundings, prefiltered, `resolution` pixels along a side
    /// of the cube. Waits for the GPU; not while a frame is recorded. Nothing changes in the scene's own probes.
    bool bakeReflectionProbe(const SceneView& view, std::span<const DrawItem> items, const SceneReflectionProbe& probe, uint32_t resolution,
                             ReflectionProbeAsset& out);
    /// New pictures of every reflection probe that has no file (the editor: the scene around them changed). The old ones are
    /// shown until then.
    void refreshReflectionProbes();
    /// The probes of the last render(): shown, waiting for a picture, places in memory; pictures taken since the start.
    struct ReflectionProbeStats {
        uint32_t shown = 0, waiting = 0, slots = 0;
        uint64_t captures = 0;
    };
    ReflectionProbeStats reflectionProbeStats() const;
    /// The decals of the last render(): shown, maps in memory and how many fit; maps made since the start.
    struct DecalStats {
        uint32_t shown = 0, maps = 0, capacity = 0;
        uint64_t made = 0;
    };
    DecalStats decalStats() const;
    const RenderStats& stats() const { return stats_; }
    /// Puts the last frame into the performance statistics (me/core/Performance.h): draw calls,
    /// triangles, render passes, the GPU time of every execution of the graph, shadows, the graph's
    /// barriers and transient textures. The game client calls it after each frame (one view); the
    /// editor for the view the player looks at.
    void reportPerformance() const;
    // Visual effects (package me.vfx): what the last render() drew, why an effect cannot be shown.
    using EffectStats = ::me::render::EffectStats;
    EffectStats effectStats() const;
    std::string effectError(uint64_t assetId) const;

    // ---- for renderer extensions (RendererExtension.h): the frame a render() is building and running
    /// A set 2 (pass inputs: Blit Source, Scene Depth) from this frame's pools, for the caller to write.
    rhi::ResourceSet allocateInputSet(uint32_t frameIndex);
    /// Where a material's property block is in this frame's buffer: the second dynamic offset of set 0
    /// (0 while the frame is still being built, and for a material this frame does not use: useMaterial).
    size_t materialBlockOffset(MaterialHandle material) const {
        return material < materialOffsets_.size() && materialOffsets_[material] != SIZE_MAX ? materialOffsets_[material] : 0;
    }
    /// Pictures of what models look like, without light: their surface (base color, normal, smoothness, ...) seen by cameras
    /// of their own, as the G-buffer stage of their shaders writes it (shaders/lib/me_gbuffer.slang), e.g. to make an image
    /// that stands for a model far away. For renderer extensions, in prepare().
    struct SurfacePicture {
        struct View {
            Mat4 view, projection;  // (its depth as perspective() / orthographic() make it: 0 near)
            float nearPlane = 0.0f, farPlane = 1.0f;
            uint32_t x = 0, y = 0, width = 0, height = 0;  // its part of the picture
        };
        std::vector<DrawItem> items;  // drawn in every view; not skinned, no wind
        std::vector<View> views;
        uint32_t width = 0, height = 0;
        // out: temporary textures of this render()'s graph
        RGTexture targets[3];         // MEGBufferOutput: kSurfaceFormats; target 2 alpha 0 = nothing there
        RGTexture depth;              // reversed: 0 = nothing there
    };
    static constexpr rhi::Format kSurfaceFormats[3] = {rhi::Format::RGBA8Unorm, rhi::Format::RGBA16Float, rhi::Format::RGBA16Float};
    /// Records the pass that draws them. False: an item cannot be drawn like this (still loading, a transparent or unlit material).
    bool recordSurfaces(SurfacePicture& picture);

    /// Gives an item its blend shapes for this frame: those that are not 0 (BlendShapeWeights::active()), after its mesh, bones
    /// and bounds are set. The renderer keeps the list until the frame is drawn. Null: the mesh has none of them.
    const ActiveBlendShape* setBlendShapes(DrawItem& item, std::span<const ActiveBlendShape> shapes);

    /// This render()'s items in the order they are drawn, in render space.
    std::span<const DrawItem> frameItems() const { return sorted_; }
    /// The vertices of a skinned or deformed item of frameItems() as this frame draws them (false: as stored).
    bool skinnedVertices(size_t item, uint32_t frameIndex, rhi::Buffer& buffer, uint64_t& offset) const;

    rhi::TextureView colorView() const { return targets_[current_].color.view; }
    /// Empty until the first render() into the target after ensureTarget() made its picture again.
    rhi::TextureView depthView() const { return targets_[current_].depth.view; }
    rhi::Texture colorImage() const { return targets_[current_].color.image; }  // e.g. to copy it (SHADER_READ_ONLY after render())

    /// The sky's light as a bake of the scene needs it: nits by direction (up, at the horizon, from below; between them in
    /// proportion to the height), and what the air leaves of the sun. Of the last picture that was lit by a sky; false when
    /// none was. Waits for the GPU: for the editor.
    struct SkyLight {
        Vec3 up, horizon, down;
        Vec3 sun{1, 1, 1};
    };
    bool readSkyLight(SkyLight& out);
    /// The sky and the sun probes that follow the day are lit with, in the world's axes, as of the last frames. False: not known
    /// yet. The first call has it kept from the next frame on. Never waits.
    bool distantLight(DistantLight& out) const;
    /// Of all views: tiles of light probes on the graphics card, and those on their way (being loaded or lit anew).
    struct ProbeTiles {
        uint32_t shown = 0, waiting = 0;
    };
    ProbeTiles probeTiles() const;
    /// Where init() found the compiled shaders.
    const std::string& shaderDirectory() const { return shaderDirectory_; }
    /// The current target's depth as the last render() left it, e.g. to copy it (it can be a transfer source):
    /// D32Float, 0 where nothing was drawn (1 = near), at the render resolution (render scale), in `state`'s layout.
    struct DepthImage {
        rhi::Texture image;
        uint32_t width = 0, height = 0;
        RGTextureState state;
    };
    DepthImage depthImage() const {
        const Target& t = targets_[current_];
        return {t.depth.image, t.depthWidth, t.depthHeight, t.depthState};
    }
    uint32_t width() const { return targets_[current_].width; }
    uint32_t height() const { return targets_[current_].height; }

private:
    std::vector<DrawItem> drawable_;  // render(): the items without kMeshLoading / kMeshNone
    Mat4 frameViewProj_;              // this render()'s view-projection as the meshes use it (TAA jitter)
    void applyAsyncLoads(rhi::CommandList& cmd);  // main thread: what the worker finished, within a time budget
    // ---- texture streaming (TextureWants.cpp)
    struct TextureLook {
        float time = 0.0f;            // s, of the last view
        float screenHeight = 1080.0f;
        uint32_t epoch = 2;           // GpuMaterial::Seen: this one and the one before count
        float epochStart = 0.0f;
        uint32_t generation = 1;      // another number when all views have to look again (a cut, new assets)
        uint32_t planned = 0;         // the generation the textures were planned for
        float plannedAt = 0.0f;
        bool fresh = false;           // a new place, nothing planned for it yet
        uint32_t unknown = 0;         // materials in sight that do not say yet what they do to uvs
        std::vector<MaterialHandle> scaling;
    } textureLook_;
    void lookAtTextures(const SceneView& view, std::span<const DrawItem> items, const Mat4& viewProj, float pixelsPerMeter, bool cut);
    void planTextures();
    void markMaterialUsed(MaterialHandle material);  // useMaterial() of what the items are drawn with: it follows their size
    bool shadowsBlurred_ = false;     // kept shadows of clipped materials were drawn with less sharp textures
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
        Buffer driven;                             // written by the GPU: light clusters, culled instances, indirect draws
        size_t drivenUsed = 0;
        std::vector<rhi::ResourceSetPool> drivenPools;  // the sets of the light and culling passes
        size_t drivenPool = 0;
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
        int eyeView = -1;              // the depth around the camera: its first shadow tile (planShadows; -1: none), where it was taken
        Vec3 eyePosition;
        rhi::ResourceSet frameSet = {};
        rhi::ResourceSet casterSet = {};
        rhi::ResourceSet behindSet = {};  // what glass shows (set 2): the last copy of the scene behind it, one pixel without
        size_t frameOffset = 0;
        uint64_t casterInstanceOffset = 0;
        rhi::Buffer ringBuffer = {};
        uint64_t instanceOffset = 0;
        size_t opaqueCount = 0;
        ExtensionTracing traced;                // light found with rays in this view, by
        RendererExtension* tracer = nullptr;
        bool lightRecords = false;     // an opaque item brings its own light (DrawItem::light)
        bool surfaceLightsDrawn = false;  // the pass Surface Lights of this view
        size_t gbufferCount = 0;       // the first opaque items: drawn by the lighting path (LightingPath.h)
        uint32_t gbufferTypes = 0;     // their material types (LightingPathFrame::surfaceTypes)
        bool shadowMapsBound = false;
        std::vector<MaterialHandle> used;  // materials whose blocks are uploaded this frame
        size_t sharedMaterialOffset = 0;   // the block bound for draws whose instances say which material they have
        rhi::ResourceSet skinFrameSet = {};  // palettes + output
        rhi::Buffer skinnedBuffer = {};
        uint64_t deformOffset = 0;  // this frame's deformed vertices in ringBuffer
        // GPU-driven work of this render() (src/GpuDriven.cpp): lights -> clusters, culling
        bool gpuLights = false, gpuCulling = false;
        rhi::Buffer drivenBuffer = {};       // device local (FrameRing::driven)
        uint64_t clusterOffset = 0, indexOffset = 0;  // the light clusters and their indices in it
        uint32_t lightsPerCluster = 0;       // places a cluster has there
        uint64_t argsOffset = 0, culledOffset = 0;     // indirect draws (view x batch), culled instances (view x item)
        uint64_t lightBoundsOffset = 0;      // in the ring: GpuLightBounds per light
        uint64_t cullInputOffset = 0;        // in the ring: CullItems, CullViews, the indirect draws' initial values
        rhi::ResourceSet lightSet = {}, cullSet = {};
        bool compactDraws = false;           // empty indirect draws are left out (Caps::drawIndirectCount)
        uint64_t compactOffset = 0, countsOffset = 0;  // the draws left (view x batch), how many per bucket (view x batch)
        rhi::ResourceSet compactSet = {};
        // Occlusion culling of the camera: view 0 draws what last frame's depth does not hide, view 1 (the late view) what
        // of the rest shows after all (view 0 has it too from then on)
        bool occlusion = false;
        bool lastPyramid = false;            // an earlier frame's pyramid is there for the first test
        Mat4 occluderViewProj;               // what this frame's depth is drawn with
        uint32_t cameraViews = 1;            // 1, or 2 with the late view
        uint64_t visibleOffset = 0, placesOffset = 0;  // bit fields (shaders/lib/me_cullbits.slang): items (view x item), draws (view x batch)
        uint64_t asideOffset = 0;            // what the first test put aside, per tested view: a count, then a bit per item
        uint32_t asideParts = 0;             // the camera's, then one per cascade
        rhi::ResourceSet cullLateSet = {};
        // Occlusion culling of the cascades' casters, seen from the light: the same two steps, with late views of their own
        bool casterOcclusion = false;
        bool lastShadowPyramid = false;      // some cascade's part of the pyramid was filled before
        uint32_t cascadeViews = 0;           // cascades culled on the GPU: views [cameraViews, + cascadeViews), then their late views
        uint32_t lateCascades() const { return cameraViews + cascadeViews; }  // the first late view
        rhi::ResourceSet cullLateShadowSet = {};
        // Tiles of local lights culled on the GPU: chunks of tilesPerChunk of them share this region, one chunk after another
        uint32_t tiles = 0, tilesPerChunk = 0;
        rhi::Buffer tileBuffer = {};
        uint64_t tileArgsOffset = 0, tileCompactOffset = 0, tileCountsOffset = 0, tileInstancesOffset = 0, tileVisibleOffset = 0, tilePlacesOffset = 0;
        // Occlusion culling of their casters: every tile drawn goes into the pyramid of the atlas, and those it has from before are
        // drawn in two steps, all first draws before the late ones
        bool tileOcclusion = false;
        uint32_t lateTiles = 0;
        uint64_t tileAsideOffset = 0;
        rhi::ResourceSet tileCullSet = {}, tileCompactSet = {};
    };
    // recordSurfaces(): its items follow the shadow casters' in the instance buffer, its views the shadow views' frame data.
    struct SurfaceJob {
        std::vector<DrawItem> items;
        std::vector<SurfacePicture::View> views;
        uint64_t instanceOffset = 0;       // of its first item, in the ring
        std::vector<size_t> frameOffsets;  // per view
    };
    std::vector<SurfaceJob> surfaceJobs_;
    void drawSurfaces(RGContext& c, const SurfaceJob& job);
    // One skinned item of this render(): its palette rows in the frame ring, its output vertices.
    struct SkinJob {
        uint32_t item = 0;        // index into sorted_
        MeshHandle mesh = 0;
        uint32_t paletteRow = 0;  // float4 rows from the start of this frame's palettes
        uint32_t outByte = 0;     // into FrameRing::skinned
        bool bones = false;       // else its blend shapes alone
        uint32_t shapeRow = 0, shapeRows = 0;  // its shapes, among the palettes' rows; as many for all of one dispatch (0: none)
    };
    // One item of this render() whose vertices came with it (DrawItem::vertices).
    struct DeformJob {
        uint32_t item = 0;        // index into sorted_
        uint32_t bytes = 0;
        uint32_t uploadByte = 0;  // from the start of this frame's deformed vertices in the frame ring
        uint32_t outByte = 0;     // into FrameRing::skinned
    };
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
    friend class TerrainRenderer;
    // (PipelineCache asks the frame for these)
    rhi::PipelineLayout particlePipelineLayout() const override;
    rhi::Format shadowMapFormat() const override { return shadowMaps_.format; }
    AntiAliasing antiAliasing() const override { return quality_.antiAliasing; }

    void runFeatures(InjectionPoint point);
    void destroyFeatures();
    // cullView: with GPU culling, the camera's culling view whose draws are used (0, or 1: the late one of occlusion culling).
    void drawRange(RGContext& c, size_t begin, size_t end, bool transparentPass, uint32_t cullView = 0);
    // Lighting paths (LightingPath.h): the one of renderPath_ (created again when it or the registry changes),
    // and the draws of its items with their G-buffer stage (the first build_.gbufferCount opaque items).
    void syncLightingPath();
    void shutdownLightingPath();
    void drawGBuffer(RGContext& c, uint32_t cullView = 0);
    std::unique_ptr<LightingPath> lightingPath_;
    std::unique_ptr<LightingPath> restingPath_;  // the one drawn with before a change to clustered forward: used again after the way back
    RenderPath restingPathFor_ = RenderPath::ClusteredForward;
    uint64_t lightingPathVersion_ = 0;  // of the registry it was made for
    RenderPath lightingPathFor_ = RenderPath::ClusteredForward;
    size_t lightingPathItems_ = 0;
    void drawPrepass(RGContext& c, size_t begin, size_t end, uint32_t cullView = 0, bool normals = true);
    // The pass Surface Lights (shaders/surfacelight.slang): the light records of the opaque items on the screen, for the
    // passes that do not draw them. Only when an item has one (or the Light Sources view is on).
    void drawSurfaceLights(RGContext& c);
    RGTexture recordSurfaceLights(RGTexture depth, uint32_t samples);
    rhi::TextureView noSurfaceLights(uint32_t samples);  // the placeholder: 1 x 1, nothing has a record
    void recordLightSourcesView(uint32_t frameIndex, RGTexture lights);
    void destroySurfaceLights();
    void collectLightRecords(size_t firstRow);  // SceneInstance::light of sorted_, the records into valueData_
    // ---- GPU-driven work (src/GpuDriven.cpp, docs/design/gpu-culling.md)
    // One instanced draw of the opaque items (a run of sameDraw items): one indirect draw per culling view.
    struct CullBatch {
        uint32_t first = 0, count = 0;      // items of sorted_
        uint32_t indexCount = 0, firstIndex = 0;
        uint32_t firstVertex = 0;           // of the mesh in its buffers (firstIndex counts from the buffers' start too)
        MeshHandle mesh = 0;                // what is drawn (the fallback cube for unloaded meshes)
        MaterialHandle material = 0;
        uint64_t buffers = 0;               // buffersOf(): batches with the same ones can share a multi-draw
        bool casters = false;               // has an item that casts shadows
        bool unbounded = false;             // vertex animation: may be anywhere
        Vec3 boundsMin, boundsMax;          // of all its items
    };
    // The batches that one indirect call covers: the same pipeline, material, vertex and index buffers.
    struct CullBucket {
        uint32_t batch = 0;                 // what is bound for all of them
        uint32_t first = 0, records = 0;    // its draws: from the batch `first` on, or its place in the compacted draws
        uint32_t meshes = 1;
        uint32_t instances = 0;             // (submitted)
        uint64_t triangles = 0;
        Vec3 boundsMin{1e30f, 1e30f, 1e30f}, boundsMax{-1e30f, -1e30f, -1e30f};
        bool unbounded = false;             // vertex animation: may be anywhere
    };
    // One culling view as the CPU knows it, to skip buckets it cannot see.
    struct CullViewBounds {
        float planes[6][4] = {};    // Frustum::planes
        Vec3 reachCenter;
        float reachRadius = -1.0f;  // < 0: not a local light
        bool shadow = false;
    };
    // Parts of renderer extensions culled like the items, for the camera's views alone (ExtensionCulling): one per add().
    struct ExtensionCull {
        std::vector<uint8_t> items;      // CullItem per part
        std::vector<uint8_t> instances;
        std::vector<uint32_t> args;      // the draws' initial arguments
        std::vector<uint32_t> firsts;    // per batch: its first part
        uint32_t parts = 0, batches = 0, stride = 0;
        rhi::Buffer buffer = {};         // the results: device memory (FrameRing::driven)
        uint64_t argsOffset = 0, instancesOffset = 0, visibleOffset = 0, asideOffset = 0;
        uint64_t inputArgs = 0;          // in the ring
        rhi::ResourceSet set = {}, lateSet = {};
    };
    std::vector<ExtensionCull> extensionCulls_;
    struct ExtensionCuller final : ExtensionCulling {
        explicit ExtensionCuller(SceneRenderer& r) : renderer(r) {}
        uint32_t add(std::span<const Batch> batches, std::span<const Part> parts, const void* instances, uint32_t stride) override;
        void draw(rhi::CommandList& cmd, uint32_t added, uint32_t batch, bool disoccluded) const override;
        SceneRenderer& renderer;
    } extensionCuller_{*this};
    void recordExtensionCulling(rhi::CommandList& cmd, bool late);
    void drawExtensionsDisoccluded(RGContext& c, bool prepass);
    enum class CulledPass : uint8_t { Camera, GBuffer, Prepass, Depth, SurfaceLights, Shadow };
    bool createGpuDriven(const std::string& shaderDirectory);
    void destroyGpuDriven();
    bool gpuLightsWanted(const SceneView& view) const;
    bool gpuCullingWanted(size_t opaqueCount) const;
    // The batches, bounds and views (camera + the cascades drawn this frame) of this render()'s culling.
    void planCulling(const SceneView& view, const Mat4& viewProj, size_t opaqueCount);
    // This render()'s inputs in the frame ring (at `data`, `base` its offset in the ring buffer) and its device regions.
    size_t gpuDrivenUploadBytes() const;
    bool writeGpuDriven(uint32_t frameIndex, uint8_t* data, size_t base);
    void recordLightClusters(rhi::CommandList& cmd);
    void recordCulling(rhi::CommandList& cmd);
    // After the occlusion pyramid of what the camera drew so far: the late view.
    void recordLateCulling(rhi::CommandList& cmd);
    // After the pyramid of the cascades drawn so far: their late views.
    void recordLateShadowCulling(rhi::CommandList& cmd);
    void recordLateShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, bool cascades, bool tiles);
    // Copies `count` numbers of the culling's results for the statistics, to `slot` of HiddenCount.
    void readBackHidden(rhi::CommandList& cmd, rhi::Buffer from, std::span<const uint64_t> offsets, uint32_t slot);
    // Culls the tiles [first, first + count) of the GPU-culled ones into the shared region (before their draws). late: of those
    // the occlusion test was made for, what it put aside against the pyramid of their first draws.
    void recordTileCulling(rhi::CommandList& cmd, uint32_t first, uint32_t count, bool late = false);
    // Draws atlas tiles in one render pass per chunk of them.
    void recordAtlasTiles(rhi::CommandList& cmd, std::span<const ShadowDraw* const> tiles, bool late, const std::function<void(const ShadowDraw&)>& casters);
    // The region for the culling of `tiles` atlas tiles (false: no memory, they are culled on the CPU).
    bool reserveTileCulling(uint32_t frameIndex, size_t opaqueCount, uint32_t tiles);
    void planBuckets();
    void emitInstances(rhi::CommandList& cmd, rhi::ResourceSet set, uint32_t firstView, uint32_t views, size_t items, uint32_t stride);
    void dropOcclusionTest(size_t begin, size_t end);  // of these views, before the culling's inputs are uploaded
    bool occlusionWanted(size_t opaqueCount) const;
    bool partsOcclusionWanted(uint32_t parts) const;
    bool casterOcclusionWanted(size_t opaqueCount, bool on) const;
    void compactDraws(rhi::CommandList& cmd, rhi::ResourceSet set, uint32_t firstView, uint32_t views, uint32_t cameraViews);
    // The batches as the GPU culled them for one view (0: the camera, 1: its late view with occlusion culling, then the
    // cascades drawn this frame, their late views, then the atlas tiles and theirs).
    // The batches of the opaque items [begin, end) (whole batches: no batch crosses build_.gbufferCount, its items
    // share a material). colorFormats: of the pass's color targets (one, or a lighting path's G-buffer).
    void drawCulled(rhi::CommandList& cmd, uint32_t view, CulledPass pass, size_t begin, size_t end, std::span<const rhi::Format> colorFormats,
                    rhi::Format depthFormat, uint32_t samples, rhi::ResourceSet set0, size_t frameOffset);
    rhi::ResourceSet allocateDrivenSet(uint32_t frameIndex, rhi::ResourceSetLayout layout, uint32_t storageBuffers);
    // `bytes` of this frame slot's device buffer (FrameRing::driven).
    bool reserveDriven(uint32_t frameIndex, size_t bytes, rhi::Buffer& buffer, size_t& start);
    GpuWork lightAssignment_ = GpuWork::Auto;
    GpuWork gpuCulling_ = GpuWork::Auto, occlusionCulling_ = GpuWork::Auto;
    GpuWork depthPrepass_ = GpuWork::Auto;
    bool lastDepthPrepass_ = false;
    bool depthPrepassWanted(const SceneView& view) const;
    bool lastLightsOnGpu_ = false, lastCulledOnGpu_ = false, lastOcclusion_ = false, lastCasterOcclusion_ = false, lastTileOcclusion_ = false;
    bool casterOcclusion_ = true, tileOcclusion_ = true;
    rhi::ResourceSetLayout lightClusterLayout_ = {}, cullLayout_ = {};
    rhi::ResourceSetLayout compactLayout_ = {};
    rhi::PipelineLayout lightClusterPipelineLayout_ = {}, cullPipelineLayout_ = {}, compactPipelineLayout_ = {};
    rhi::Pipeline lightClusterPipeline_ = {}, cullPipeline_ = {}, cullLatePipeline_ = {}, compactPipeline_ = {}, cullEmitPipeline_ = {}, compactMarkPipeline_ = {};
    std::vector<CullBatch> cullBatches_;
    std::vector<uint8_t> cullItems_;   // CullItem per opaque item (shaders/culling.slang)
    std::vector<uint8_t> cullViews_;   // CullView per view, in the order drawCulled() has them
    std::vector<CullViewBounds> cullViewBounds_;
    uint32_t cullViewCount_ = 0;       // without the tiles
    std::vector<CullBucket> cameraBuckets_, shadowBuckets_;
    std::vector<uint32_t> batchBuckets_;  // per batch: camera bucket, its first draw, shadow bucket, its first draw, the batch's own (CompactBatch in cullcompact.slang)
    int cascadeCullView_[8] = {};      // per cascade: its culling view (-1: not drawn / not culled on the GPU)
    uint32_t lightPush_[24] = {};      // the light pass's push constants (LightParams in lightclusters.slang)
    std::vector<float> valueData_;     // this render()'s per-entity material values (MaterialValues), float4s
    bool reserveGpuDriven(uint32_t frameIndex, size_t opaqueCount);  // the device regions of this render()
    void planBatches(size_t opaqueCount);
    // Which materials share draws (docs/design/draw-call-batching.md): of those with one batchKey() the first stands for all.
    void planMaterialBatches(std::span<const MaterialHandle> used);
    static constexpr MaterialHandle kUnplanned = UINT32_MAX;
    std::vector<MaterialHandle> itemMaterials_;  // per item of this render(): its material, or the default for one it cannot use
    std::vector<MaterialHandle> batchMaterial_;  // per material of sorted_: the one that stands for its batch (itself: alone)
    bool batchMaterials_ = true;
    // What the draws of one pass bound last.
    struct BoundMaterial {
        rhi::Pipeline pipeline = {};
        size_t block = SIZE_MAX;
        rhi::ResourceSet textures = {};
        bool table = false;
        bool behind = false;  // set 2: what is behind glass
    };
    // The pipeline and sets of a draw. ownBlock: every instance is drawn with this material's values, whatever it has (an
    // override material); else shaders that can take the values each instance points to.
    void bindMaterial(rhi::CommandList& cmd, rhi::Pipeline pipeline, MaterialHandle material, rhi::ResourceSet frameSet, size_t frameOffset,
                      BoundMaterial& bound, bool ownBlock = false) const;
    // Two sorted items that one instanced draw can cover (same mesh part, materials of one batch, not skinned).
    bool sameDraw(size_t a, size_t b) const;
    // GPU skinning: plans this render()'s jobs, records the compute pass, binds a draw's vertices.
    // (and of deformed meshes, whose vertices come with their items: both are "posed")
    void planPosed(uint32_t frameIndex);
    size_t planSkinning(uint32_t frameIndex, std::vector<std::pair<uint32_t, uint32_t>>& items);
    void planDeformed(std::vector<std::pair<uint32_t, uint32_t>>& items);
    void recordSkinning(rhi::CommandList& cmd);
    // The vertex and index buffers the draws of one pass bound last: meshes that share buffers (the mesh arena) bind them once.
    struct BoundMesh {
        rhi::Buffer drawn = {};
        uint64_t offset = 0;
        rhi::Buffer vertices = {}, indices = {};
        uint64_t storedOffset = 0;  // of `vertices`
    };
    // Binds what an item is drawn from with a material's shader (kNoMaterial: positions only); the draw's first vertex.
    int32_t bindMesh(rhi::CommandList& cmd, size_t item, const GpuMesh& mesh, MaterialHandle material, BoundMesh& bound) const;
    bool readsBindPose(MaterialHandle material) const;  // its shader reads the undeformed vertices (binding 2)
    // Which buffers bindMesh() binds for an item drawn as mesh `drawn`: the same number, the same buffers.
    uint64_t buffersOf(size_t item, MeshHandle drawn, MaterialHandle material) const;
    // The draws of the Object Motion pass: runs of movingItems_ (one item each when posed).
    struct MotionDraw {
        uint32_t first = 0;  // into movingItems_
        MeshHandle mesh = 0;
        uint64_t buffers = 0;
        uint32_t args[5] = {};
        uint32_t run = 1;  // this draw and those after it that one call covers
        int32_t shape = -1;  // into movingShapes_
    };
    void planMotionDraws();
    // Moving items whose vertices were elsewhere in the mesh last frame (blend shapes): both frames' vertices.
    struct MovingShape {
        uint32_t moving = 0;  // into movingItems_
        rhi::Buffer current = {}, previous = {};
        uint64_t currentOffset = 0, previousOffset = 0;
    };
    std::vector<MovingShape> movingShapes_;  // by `moving`
    static uint64_t shapedKey(const DrawItem& item) { return uint64_t{item.entity} << 32 | item.mesh; }
    std::deque<std::pair<uint64_t, std::vector<ActiveBlendShape>>> keptShapes_;  // setBlendShapes(): frame, shapes
    std::vector<MotionDraw> motionDraws_;
    uint64_t motionArgsOffset_ = 0;  // their indirect arguments, then their runs, in the frame ring
    bool createSkinning(const std::string& shaderDirectory);
    void drawGrid(RGContext& c);
    // Renderer extensions (RendererExtension.h): created from the registry (again when it changes),
    // and drawn inside the camera's opaque / prepass passes.
    void syncExtensions();
    void shutdownExtensions();
    ExtensionDraw extensionDraw();
    void drawExtensionsOpaque(RGContext& c);
    void drawExtensionsPrepass(RGContext& c);
    void drawExtensionEffects(RGContext& c);  // after the scene's opaque items and drawExtensionsOpaque
    // This view's transparent draws of the extensions, ordered like the scene's (queue, then far to near).
    struct ExtensionTransparent {
        ExtensionTransparentDraw draw;
        uint32_t slot = 0, index = 0;  // extensions_[slot], its draw
    };
    std::vector<ExtensionTransparent> extensionTransparent_;
    void collectExtensionTransparent();
    // The transparent draws of a view in their order (the farthest first, queues before): scene items and extensions' draws.
    struct TransparentDraw {
        uint32_t index = 0;   // in sorted_, or in extensionTransparent_
        bool effect = false;
    };
    std::vector<TransparentDraw> transparentOrder_;
    void orderTransparent();
    // Before which of them the picture is copied for the glass that follows, at most `layers` times (QualityLevel::refractionLayers).
    std::vector<size_t> glassCopies(uint32_t layers, const Frustum& frustum) const;
    void drawTransparent(RGContext& c, size_t begin, size_t end);
    rhi::ResourceSet behindSet(uint32_t frameIndex, rhi::TextureView view);
    // The extension that plays SceneLighting::effects (nullptr: none, package me.vfx is not loaded).
    EffectPlayer* effectPlayer();
    // Motion vectors of the items that moved since the last frame (over the camera's motion).
    void drawObjectMotion(RGContext& c);
    bool createMotionPipeline(const std::string& shaderDirectory);
    // [1]: with samples per pixel (the depth they were resolved to is that of the nearest sample, not of the pixel's middle)
    rhi::Pipeline motionPipeline_[2] = {}, shapeMotionPipeline_[2] = {};
    uint64_t prevInstanceOffset_ = 0; // their last transforms in the frame ring (one per moving item)
    // The warm-up of one shader: MSAA variant, prepass, shadow casters for the current settings.
    void prewarmShader(ShaderHandle shader);
    bool ensureShadowMaps();  // false: no shadows this frame
    void destroyShadowMaps();
    // cut: the picture jumps (no fitted depth range, every cascade drawn)
    void planShadows(const SceneView& view, size_t opaqueCount, bool cut);
    // The main light casts shadows in this view (a baked one does while light is found with rays).
    bool sunShadowsHere(const SceneLighting& lighting) const { return lighting.sunShadows(build_.traced.light); }
    Vec3 shadowSun_;  // the sun direction the shadows use (ShadowSettings::sunDirectionStep)
    void recordShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, rhi::Buffer buffer, uint64_t instanceOffset);
    void beginRingFrame(uint32_t frameIndex);
    uint8_t* reserve(uint32_t frameIndex, size_t bytes, size_t& offset);  // nullptr when out of memory
    rhi::ResourceSet allocateFrameSet(uint32_t frameIndex);

    rhi::Pipeline gridPipeline_ = {};
    struct LastTransform {
        uint64_t key = 0;  // entity, mesh part
        SceneInstance instance;
    };
    struct Target {
        HdrState hdr;            // the display's when it is active
        bool hdrPicture = false; // `color` is in the HDR format
        Image color;
        Image depth;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depthWidth = 0, depthHeight = 0;  // the render resolution (render scale)
        RGTextureState depthState;                 // the depth's layout after the last render()
        bool used = false;
        // temporal: last frame of this target
        Mat4 prevViewProj = Mat4::identity();  // without jitter
        Vec3 prevCamera;
        float prevTime = 0.0f;                 // SceneView::time of the last frame
        bool hasPrev = false;
        uint32_t frame = 0;                    // jitter sequence
        AntiAliasing prevAA = AntiAliasing::None;
        // motion blur: the cameras of the frames while the shutter was open, oldest first
        struct PastView {
            Mat4 viewProj;
            float age = 0.0f;  // seconds before this frame
        };
        std::vector<PastView> pastViews;
        std::vector<LastTransform> lastTransforms;  // of the items with an entity, in the order render() got them
        // where the items with blend shapes had their vertices in the last frame
        struct LastShaped {
            rhi::Buffer buffer = {};  // FrameRing::skinned of its frame slot
            uint64_t offset = 0;
            uint64_t frame = 0;       // rhi::Device::frameNumber()
            uint64_t weights = 0;     // shapesHash()
        };
        std::unordered_map<uint64_t, LastShaped> lastShaped;  // by shapedKey()
        ItemCache items;
        // how many items the frame that last used a frame slot found hidden, copied for the CPU (statistics):
        // of the camera, then per cascade, of the atlas tiles together, then per ExtensionCull
        struct HiddenCount {
            static constexpr uint32_t kCascades = 1, kTiles = 5, kParts = 6, kSlots = 16;
            rhi::Buffer buffer = {};
            const void* mapped = nullptr;
            uint32_t written = 0;         // a bit per slot
            uint64_t frame = UINT64_MAX;  // rhi::Device::frameNumber() that wrote it
        };
        HiddenCount hidden[rhi::Device::kFramesInFlight];
        uint32_t extensionParts = 0;  // what extensions offered for occlusion culling in the last frame
        Vec3 origin;  // the render origin of the last frame (camera-relative rendering)
        Vec3 eye, eyeOrigin;  // where the depth around the camera was taken (planShadows), and the render origin then
        bool hasEye = false;
        uint32_t view = nextView();   // TemporalFrame::view: a number of its own in the whole process
        std::string upscaler;         // that keeps a history for it (Upscaler::id)
        std::string failedUpscaler;   // that could not draw it (reported once)
        // texture streaming: this view goes through its items a part at a time
        uint32_t lookNext = 0, lookBegan = 0, looked = 0;  // the next item; TextureLook::generation when this round began, and the last whole one
        uint32_t looks = 0, looksAtEpoch = 0;              // whole rounds
        float lookedAt = 0.0f;                             // s
        static uint32_t nextView();
    };
    void dropUpscaler(Target& target);
    bool generateFrames_ = false;
    DisplayPass displayPass_;  // frame generation in HDR: the picture without the UI in the display's encoding
    std::string lastUpscaler_;
    void destroyHiddenCounts(Target& target);
    // Fills sorted_ in drawing order: opaque items, those the lighting path draws first (when `deferred`), then transparent ones.
    struct SortedCounts {
        size_t opaque = 0, gbuffer = 0;
        uint32_t gbufferTypes = 0;  // the material types of those the lighting path draws (LightingPathFrame::surfaceTypes)
    };
    SortedCounts sortItems(std::span<const DrawItem> items, const Vec3& eye, bool deferred);
    std::vector<uint32_t> changedKeys_, mergedOrder_;  // scratch of sortItems
    std::vector<uint8_t> keyChanged_;
    // Fills itemLods_ (DrawItem::lod of every item).
    void chooseLods(std::span<const DrawItem> items, const SceneView& view, float pixelsPerMeter);
    std::vector<uint32_t> itemLods_;
    // How the camera moved while the shutter of the motion blur was open (docs/design/motion-blur.md).
    CameraShutter openShutter(Target& target, const SceneView& view, const Mat4& viewProj, const Mat4& prevViewProj, const Mat4& invViewProj, bool cameraCut);
    void planShapeMotion(Target& target, uint32_t frameIndex, bool temporal);
    // Fills movingItems_, and `previous` with where those were in the target's last frame.
    uint32_t viewFeatures(const SceneView& view) const;  // ShaderFeature: what this view has (after its lights, probes and decals)
    void findMovingItems(Target& target, std::span<const DrawItem> items, bool temporal, bool cameraCut, std::vector<SceneInstance>& previous);
    std::vector<LastTransform> transforms_;  // scratch: the last frame's from where the order changed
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
    struct {
        uint32_t target = 0;
        float scale = 0.0f;  // 0: no sky has lit anything yet
        Vec3 sun{1, 1, 1};
    } litSky_;  // readSkyLight()
    struct SkyCopy {  // of the sky's light, read when its frame is done
        rhi::Buffer buffer;
        bool written = false;
        uint64_t frame = 0;
        float scale = 0.0f;
        Vec3 sun;
    };
    SkyCopy skyCopies_[rhi::Device::kFramesInFlight];
    std::optional<DistantLight> day_;     // of the last frame that asked for it
    mutable bool dayWanted_ = false;      // distantLight() was called
    SkyLight skyNow_;
    bool skyKnown_ = false;
    static void skyColors(const float (&harmonics)[9][4], float scale, SkyLight& out);
    std::optional<DistantLight> lightOfDay(uint32_t frameIndex, const SceneView& view);
    void keepSkyLight(rhi::CommandList& cmd, uint32_t frameIndex);
    std::unique_ptr<Fog> fog_;
    std::unique_ptr<Clouds> clouds_;
    std::unique_ptr<LensLight> lensLight_;  // light shafts, lens flares
    // Reflection probes (src/ReflectionProbes.h): before a view is drawn, the sides of their cubes whose turn it is are, each
    // like a small view of its own into `probeTarget_`.
    std::unique_ptr<ReflectionProbes> reflections_;
    // Decals (src/Decals.h): the ones a view shows, their materials' maps.
    std::unique_ptr<Decals> decals_;
    std::vector<GpuLight> clusterRecords_;  // probes and decals of the view: what the light clusters find besides lights
    void updateDecals(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, const Mat4& viewProj, uint32_t height);
    TargetHandle probeTarget_ = 0;       // (0: not made yet)
    struct ProbeCapture {
        bool active = false;             // renderView() draws a side of a probe
        bool ownSky = false;             // no view has a sky yet to light it with
        TargetHandle view = 0;           // the target whose sky and clouds light it
        bool clouds = false;
        float preExposure = 1.0f;
    };
    ProbeCapture capture_;
    bool cloudsDrawn_ = false;           // by the last view (their shadows on the ground)
    void updateReflectionProbes(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items);
    void drawProbeSides(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items, bool loading);
    // Of `items`, those that a side of a probe can show or whose shadow may fall into it (docs/design/reflection-probes.md).
    // `still`: none that move by themselves. `all`: also those that it cannot show.
    void findSideItems(const SceneView& side, std::span<const DrawItem> items, uint32_t sideSize, bool still, bool all, std::vector<uint32_t>& out);
    struct ProbeSides;                   // what the sides have for themselves (shadow maps, lists), kept by ReflectionProbes
    ProbeSides& probeSides();
    void swapProbeShadows(ProbeSides& own);
    bool beginProbeShadows(uint32_t sideSize);  // until endProbeShadows() shadows are drawn into the sides' maps (false: into the views')
    void endProbeShadows();
    void swapProbeItems();
    void destroyProbeShadows();
    void dropIdleProbeShadows();
    void clearShadowCaches();            // what is kept in shadow maps is drawn again: the views' and the probes'
    std::unique_ptr<ProbeLights> probes_;  // light probes (src/ProbeLights.h)
    // Frame captures: who the next draw belongs to (entities of sorted_[items[first..last)], or of
    // sorted_[first..last) when items is null), its mesh (or how many meshes) and material assets.
    void tagDraw(rhi::CommandList& cmd, MeshHandle mesh, MaterialHandle material, size_t first, size_t last, const uint32_t* items = nullptr,
                 uint32_t meshCount = 1);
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
    std::string shaderDirectory_;          // of init(): extensions load the renderer's kernels from it
    // UI in render textures (drawUiTextures): the pass is made the first time one is drawn
    std::unique_ptr<UiTexturePass> uiPass_;
    bool uiPassFailed_ = false;
    UiTexturePass* uiPass();  // null: it cannot be made (said once)
    uint64_t uiTexturesDrawn_ = 0;
    std::vector<UiTextureDraw> uiQueue_;
    uint64_t uiQueueFrame_ = 0;  // rhi::Device::frameNumber() of the queued draws
    // A picture (TransferSrc, kept so) into a render texture, from its top-left corner; the texture is made again when its
    // asset's size changed. False: no render texture.
    bool copyIntoRenderTexture(rhi::CommandList& cmd, uint64_t assetId, rhi::Texture picture, uint32_t width, uint32_t height);
    rhi::Sampler skySampler_ = {};  // linear, clamped, mipmapped (frame set binding 13)
    rhi::Sampler decalSampler_ = {};  // the same, anisotropic (binding 31)
    // shadows
    ShadowSettings shadowSettings_;
    bool shadowsConfigured_ = false;  // setShadowSettings() was called
    ShadowMaps shadowMaps_;
    rhi::Sampler shadowCompareSampler_ = {};
    rhi::Sampler shadowPointSampler_ = {};
    bool shadowLinearFilter_ = true;   // D32 supports linear comparison filtering
    // GPU skinning
    rhi::ResourceSetLayout skinFrameLayout_ = {};  // set 0: palettes, output
    rhi::PipelineLayout skinLayout_ = {};
    std::vector<SkinJob> skinJobs_;
    rhi::ResourceSet allocateSkinFrameSet(uint32_t frameIndex);
    rhi::ResourceSet skinSet_ = {};  // this render()'s palettes and output vertices
    size_t skinOutOffset_ = 0, skinOutBytes_ = 0;  // where those are in FrameRing::skinned
    size_t skinPaletteBytes_ = 0;
    std::vector<DeformJob> deformJobs_;
    size_t deformBytes_ = 0;    // of all of them
    void recordDeformed(rhi::CommandList& cmd);
    std::vector<size_t> materialOffsets_;                // per material: offset of its block this frame
    RenderStats stats_;
    // render graph and renderer features
    RenderGraph graph_;
    FrameBuild build_;
    std::vector<RendererFeatureEntry> featureEntries_;
    std::vector<ActiveFeature> features_;
    uint64_t featureRegistryVersion_ = 0;
    std::vector<std::string> featureErrors_;
    ShadowDebugView shadowDebug_ = ShadowDebugView::None;
    Image noSurfaceLights_[4];                // per sample count (1, 2, 4, 8), made on first use
    rhi::PipelineLayout lightSourcesLayout_ = {};
    rhi::Pipeline lightSourcesPipeline_ = {};
    std::unordered_map<const SurfaceLight*, uint32_t> lightRecords_;  // this render()'s: their first row + 1
    MaterialHandle shadowDebugMaterial_ = 0;  // shadowdebug.slang (0: unavailable)
    std::array<float, 4> shadowDebugValues_[2] = {};  // what its block holds now (mode, cascades drawn)
    // GPU timing: three timestamps per frame in flight (start, shadows done, end)
    rhi::QueryPool timestamps_ = {};
    bool timestampsWritten_[rhi::Device::kFramesInFlight] = {};
    float timestampPeriodNs_ = 0.0f;
};

}  // namespace me::render
