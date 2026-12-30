#pragma once
// Project Settings > Rendering (ProjectSettings/Rendering.json).
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace me {
struct EnvironmentSettings;

// How the renderer lights the scene.
//   ClusteredForward  every material lights itself while it is drawn (the built-in path of me.render.universal)
//   Deferred          lit opaque materials write a G-buffer and one full-screen pass lights it with the same
//                     light clusters and shadow maps (package me.render.deferred, docs/design/deferred-rendering.md);
//                     everything else stays forward. Without the package the renderer falls back to clustered forward.
enum class RenderPath : uint8_t { ClusteredForward, Deferred };

/// Whether a part of the frame runs on the GPU (compute shaders, indirect draws) or the CPU
/// (docs/design/gpu-culling.md). Auto: the GPU when the scene is big enough for it to pay off and the
/// device can; Off: always the CPU; On: the GPU whenever the device can. Saved as "auto" / "off" / "on".
enum class GpuWork : uint8_t { Auto, Off, On };
const char* gpuWorkName(GpuWork mode);
bool gpuWorkFromName(std::string_view name, GpuWork& out);

/// The graphics API a game client tries first (docs/design/rhi.md §7): Auto = Vulkan, then WebGPU
/// (package me.graphics.webgpu) when Vulkan cannot run. Saved as "auto" / "vulkan" / "webgpu".
enum class GraphicsApi : uint8_t { Auto, Vulkan, WebGPU };
const char* graphicsApiName(GraphicsApi api);
bool graphicsApiFromName(std::string_view name, GraphicsApi& out);

// How shadow maps are filtered. Every mode samples depth maps with a comparison sampler, so the
// shadow pass stays depth-only (moment-based filters like VSM/EVSM would be a new value here).
//   HardwarePCF  the GPU compares and bilinearly filters 2x2 texels per tap; pcfKernel taps
//                widen it (1 tap, or 3x3 / 5x5 / 7x7 texels with 4 / 9 / 16 taps)
//   PCSS         percentage-closer soft shadows for the main light: sharp at contact, softer
//                farther from the caster (blocker search + variable PCF). Local lights use PCF.
enum class ShadowFilter : uint8_t { HardwarePCF, PCSS };
enum class ShadowPrecision : uint8_t { Depth16, Depth32 };

/// How often the main light's cascades are redrawn (docs/design/shadows-gi.md §3.2).
///   EveryFrame  every cascade every frame
///   Staggered   the nearest cascade every frame, the farther ones in turn, at most one of them per
///               frame (4 cascades: each farther one every 3 frames). A cascade drawn earlier keeps
///               the matrix it was drawn with, so the picture stays consistent while the camera and
///               the sun move; the frame time stays even (no frame draws them all).
enum class CascadeUpdate : uint8_t { EveryFrame, Staggered };

/// Contact shadows: a short ray marched through the camera's depth buffer towards the sun, for the
/// small, sharp shadows the cascades are too coarse for (where an object touches the ground, folds of
/// a character). Needs the depth prepass (turned on with them). How many steps: QualityLevel.
struct ContactShadowSettings {
    bool enabled = false;
    float length = 0.4f;     ///< m: how far the ray goes towards the sun
    float thickness = 0.15f; ///< m: how thick objects in the depth buffer are assumed to be (thin leaves cast no long false shadows)
    float distance = 30.0f;  ///< m from the camera: no contact shadows beyond (fading over the last 20%)
};

struct ShadowSettings {
    bool enabled = true;
    ShadowFilter filter = ShadowFilter::HardwarePCF;
    uint32_t pcfKernel = 3;              // 1, 3, 5 or 7 texels
    ShadowPrecision precision = ShadowPrecision::Depth32;
    // main light (the first DirectionalLight): cascaded shadow maps, one texture array layer each
    uint32_t cascadeCount = 4;           // 1..4
    uint32_t cascadeResolution = 2048;   // texels per side of one cascade
    float distance = 150.0f;             // m from the camera; no sun shadows beyond
    float cascadeSplit = 0.75f;          // 0 = even splits, 1 = logarithmic (more detail near the camera)
    float fadeRange = 0.1f;              // fraction of `distance` over which shadows fade out
    float depthBias = 1.0f;              // casters pushed away from the light, in shadow-map texels
    float normalBias = 1.5f;             // receivers moved along their normal, in shadow-map texels
    float sunAngle = 2.0f;               // PCSS: apparent size of the sun in degrees (softness; the real sun ~0.5)
    /// Cascades cover only the depth range the camera really sees (measured on the GPU, read back a
    /// couple of frames later): sharper shadows indoors, in forests and streets, the same outdoors.
    bool fitToDepth = true;
    CascadeUpdate cascadeUpdate = CascadeUpdate::Staggered;  // with fitToDepth: sharper and cheaper (shadows-gi-benchmark.md)
    /// Degrees: the sun direction the shadows use follows the real sun in steps of this angle (0: every
    /// frame). Between steps shadow edges stand still under a slowly turning sun; at a step all of
    /// them move at once. Lighting always uses the real direction.
    float sunDirectionStep = 0.0f;
    ContactShadowSettings contact;
    // point / spot / area lights: one atlas (spot = 1 tile, point and area = 6 tiles, a cube)
    uint32_t atlasSize = 4096;           // texels per side
    uint32_t maxLocalShadows = 16;       // shadow-casting local lights per view (the most visible win)
    bool cacheLocalShadows = true;       // re-render a light's tiles only when something in its range changed

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// One entry of Project Settings > Rendering > Renderer Features: extra passes a render pipeline
// runs at an injection point (me.render.universal: RendererFeature.h). Types come from packages
// (C++) and from game code (C#, classes deriving from MultiEngine.Rendering.RendererFeature).
struct RendererFeatureEntry {
    std::string type;          // "FullScreenPass", "RenderObjects", "MyGame.Outline", ...
    std::string name;          // shown in the list (several entries may share a type)
    bool enabled = true;
    std::string injection;     // injection point ("beforeOpaque", "afterTransparent", ...); "" = the type's default
    nlohmann::json settings = nlohmann::json::object();  // the type's own fields

    bool operator==(const RendererFeatureEntry&) const = default;
};

// How the image is smoothed. TAA (temporal) also feeds volumetric fog, clouds and upscaling;
// SMAA and FXAA are post-processing only (no history, no ghosting, a bit more aliasing).
// MSAA (2x / 4x / 8x) rasterizes the opaque objects with several samples per pixel: sharp, stable
// geometry edges without history (the forward renderer's natural fit); shader aliasing and the
// edges of alpha-clipped or transparent surfaces stay as they are.
enum class AntiAliasing : uint8_t { None, FXAA, SMAA, TAA, MSAA2, MSAA4, MSAA8 };

// Samples per pixel of an MSAA mode, 1 for the others.
constexpr uint32_t msaaSamples(AntiAliasing aa) {
    return aa == AntiAliasing::MSAA2 ? 2u : aa == AntiAliasing::MSAA4 ? 4u : aa == AntiAliasing::MSAA8 ? 8u : 1u;
}

/// How much smaller than the screen an upscaler's picture is drawn (QualityLevel::upscaleQuality).
enum class UpscaleQuality : uint8_t {
    NativeAA,          ///< full size: the upscaler only smooths edges (DLAA, FSR Native AA, XeSS AA)
    Quality,           ///< 1 / 1.5 of the width and height
    Balanced,          ///< 1 / 1.7
    Performance,       ///< 1 / 2
    UltraPerformance,  ///< 1 / 3
    Custom,            ///< QualityLevel::renderScale
};
const char* upscaleQualityName(UpscaleQuality quality);  // "native", "quality", ...
/// The render scale of a quality; `custom` for UpscaleQuality::Custom.
float upscaleRenderScale(UpscaleQuality quality, float custom);

inline constexpr uint32_t kSurfaceCacheLevels = 5;  ///< QualityLevel::surfaceCacheQuality: very low .. very high (0: off)

// What the GPU may spend: one entry of Project Settings > Rendering > Quality. Games offer them
// as graphics options (C#: GraphicsSettings.QualityLevel). How things look (exposure, bloom strength,
// fog density, ...) is the volumes' job (Volume components, .volume profiles), not this.
struct QualityLevel {
    std::string name = "High";
    bool postProcessing = true;          // bloom, color grading, lens effects (exposure + tonemapping always run)
    bool highQualityBloom = true;        // 13-tap filtered chain from half resolution (else quarter, 4 taps)
    uint32_t lutSize = 32;               // color grading LUT: 16, 32 or 64 per side
    AntiAliasing antiAliasing = AntiAliasing::TAA;
    float renderScale = 1.0f;            // 0.5..1: rendered smaller and upscaled by TAA (else bilinear)
    float taaSharpness = 0.5f;           // 0..1
    /// An upscaler of a package (docs/design/upscaling.md) in place of the anti-aliasing: "" none, "auto" the best one
    /// for the player's graphics card, "dlss", "fsr", "xess". Where it cannot run another one does, else TAA upscales.
    std::string upscaler;
    UpscaleQuality upscaleQuality = UpscaleQuality::Quality;  ///< in place of renderScale, with an upscaler
    float upscaleSharpness = 0.0f;       // 0..1, for upscalers that can sharpen (FSR)
    /// Frame generation: new frames between two drawn ones (0 off, 1 = twice the frame rate, ...; at most what the card can).
    uint32_t generatedFrames = 0;
    std::string frameGenerator = "auto";  ///< "auto" (the upscaler's own when there is one), "dlss", "fsr", "xess"
    bool volumetricFog = true;           // Fog > Volumetric (else the analytic height fog only)
    uint32_t fogTileSize = 8;            // pixels per froxel column (8 or 16)
    uint32_t fogSlices = 64;             // depth slices of the froxel grid (32..128)
    uint32_t cloudsQuality = 2;          // 0 = the 2D layer only, 1 low .. 3 high (ray-march steps, resolution)
    uint32_t waterQuality = 2;           // 0 low .. 3 high (FFT size, cascades, tessellation)
    bool ambientOcclusion = true;        // GTAO (when a volume turns it on)
    bool screenSpaceReflections = true;
    /// Screen-space reflections (docs/design/reflections.md, section 8): 1 low (a quarter of the resolution in each axis), 2 medium (half of it, half
    /// the steps of a ray), 3 high (half the resolution), 4 ultra (the full resolution). 0: off.
    uint32_t ssrQuality = 3;
    bool depthOfField = true;
    bool motionBlur = true;
    uint32_t skyUpdateFrames = 4;        // the sky's ambient / reflections are refreshed over this many frames
    /// Contact shadows (when ShadowSettings::contact is on): ray-march steps, 0 = off on this level.
    uint32_t contactShadowSteps = 12;
    /// Screen-space global illumination (when the map turns it on): 0 off (GTAO and the sky's ambient light),
    /// 1 low, 2 medium (more samples and filtering), 3 high (two directions per pixel), all at a quarter of the resolution in
    /// each axis; 4 ultra (as high at half the resolution: finer detail for about three times the time).
    uint32_t ssgiQuality = 3;
    /// Live light from ray tracing (when the map turns it on and the graphics card can: docs/design/live-light.md): 0 off,
    /// 1 low (a ray per pixel of a quarter resolution), 2 medium (half resolution), 3 high (four rays where the last picture
    /// did not show the surface yet).
    uint32_t liveLightQuality = 2;
    /// The surface cache (when the map turns it on: docs/design/surface-cache-gi.md): 0 off, 1 very low (pixels look the light up at an eighth of the
    /// resolution, new light takes two frames), 2 low (an eighth), 3 medium (a quarter; patches of about 48 pixels of a 1080p picture with 8 rays
    /// each, like the two before), 4 high (32 pixels, 12 rays), 5 very high (16 pixels, 24 rays, half the resolution).
    /// In JSON "surfaceCacheLevel"; "surfaceCacheQuality" of 0.10 and older counted 1..4 from what is medium now.
    uint32_t surfaceCacheQuality = 3;
    // Numbers of the surface cache in place of its quality's, 0 = the quality's:
    uint32_t surfaceCachePatchPixels = 0;     ///< how many pixels of a 1080p picture a patch covers along a side: larger ones are fewer and softer
    uint32_t surfaceCacheRays = 0;            ///< of a patch and frame: fewer settle more slowly
    uint32_t surfaceCacheFrameRays = 0;       ///< of all patches together in a frame, at most: what asks for more waits its turn
    uint32_t surfaceCacheFrames = 0;          ///< over how many frames new light is worked out, 1 or 2: half of the work a frame, and it follows half as fast
    uint32_t surfaceCacheResolution = 0;      ///< pixels look the light up at 1 / so much of the resolution: 1, 2, 4 or 8
    /// The way this level lights maps that have global illumination (GlobalIllumination; 0: the map's own choice).
    uint32_t giMethod = 0;
    // live light and the surface cache:
    uint32_t liveLightPlaces = 1u << 18;      ///< places in the world whose light is kept (a power of two; 52 bytes each, 212 with the surface cache)
    uint32_t liveLightUpdates = 16u << 10;    ///< how many of them get new light in a frame
    uint32_t liveLightCharacters = 32;        ///< the nearest moving characters and soft bodies rays see in their pose
    uint32_t liveLightGroupTriangles = 500'000;  ///< still objects share a ray tracing structure up to so many triangles (0: each has its own)
    /// Reflection probes (docs/design/reflection-probes.md): pixels along a side of their cubes (a power of two, 16 or more;
    /// 128 is about 1 MB of video memory per probe). 0: no reflection probes on this level.
    uint32_t reflectionProbeResolution = 128;
    /// How many sides of their cubes are drawn per frame while probes are captured in the game (Live, On Demand, not baked);
    /// a cube has six. 0: only baked probes are shown.
    uint32_t reflectionProbeFaces = 1;
    /// Glass (docs/design/material-types.md): how many times a view's picture is copied for it. Each copy lets one more glass
    /// object show the transparent things behind it (other glass, water, particles), nearest objects first. 1: glass shows only
    /// what is behind the farthest one. 0: no copies, glass shows the sky and reflection probes instead of the scene.
    uint32_t refractionLayers = 2;
    /// Relief from height maps (the Shader Graph node Parallax Occlusion Mapping, docs/design/parallax-relief.md): how many steps the view
    /// takes through it at most. More: finer at flat angles. 0: none, those surfaces are flat.
    uint32_t reliefSteps = 32;
    /// Their silhouettes: the outline on curved surfaces and at cut edges, in the picture and in shadows. Off: the mesh's own outline, and the
    /// surfaces cost less (their depth is known before they are shaded, and shadow maps need no shader of theirs).
    bool reliefSilhouettes = true;
    bool reliefShadows = true;  ///< the shadow of the main light that a relief throws on itself
    /// Decals (docs/design/decals.md): the most drawn at once in a view, the nearest ones first. 0: no decals on this level.
    uint32_t maxDecals = 512;
    /// Pixels along a side of the maps decals are drawn with (a power of two; 512 is 1.4 MB of video memory per map, a
    /// material has one to three). Larger pictures are shrunk to it. The patterns of lights (cookies) have this size too.
    uint32_t decalResolution = 512;
    /// Simplified copies of models (docs/design/mesh-lod.md): a model is drawn with the simplest copy whose error is
    /// smaller than this many pixels. 0: always the full model.
    float lodPixelError = 1.0f;
    /// Texture streaming (docs/design/texture-streaming.md): MB of textures on the graphics card. When the picture needs more,
    /// all of them are a little less sharp, what is out of view first. 0: no limit but the graphics card's.
    uint32_t textureMemoryMB = 2048;
    // visual effects (package me.vfx)
    float vfxSpawnScale = 1.0f;          // 0.1..1: particles spawned (fewer on weaker machines)
    float vfxDistanceScale = 1.0f;       // multiplies effects' LOD Distance (how far they spawn fully)
    uint32_t vfxMaxLights = 4096;           // most particle lights a frame (Output Particle Light)
    uint32_t vfxParticleBudget = 2u << 20;  // living particles before far effects spawn fewer (0: no limit)

    void read(const nlohmann::json& j);
    void limit();  ///< brings every value into what the renderer can take (read() does it)
    nlohmann::json write() const;
};

/// What happens when a pipeline (a compiled shader for some targets and state) is needed during
/// gameplay and has not been made yet (docs/design/pipeline-cache.md). Project default, C#
/// Graphics.MissingPipelinePolicy, per material (.mat "missingPipeline").
enum class MissingPipelinePolicy : uint8_t {
    Wait,            ///< compile it now: correct picture, the frame may stutter
    SkipUntilReady,  ///< compile it in the background; what uses it is not drawn until it is ready
};

/// Project Settings > Rendering > Shader Warmup: when the game makes its pipelines ahead of time.
struct ShaderWarmupSettings {
    /// A "preparing shaders" screen at start when the pipeline cache is empty or invalid (new GPU,
    /// new driver, new game version): the engine's pipelines, the recorded keys, Always Warm.
    bool firstLaunch = true;
    /// Under the loading screen of every map: its materials, effects and one warm-up frame.
    bool onMapLoad = true;
    /// After start, in the background (the game runs meanwhile).
    bool background = false;
    MissingPipelinePolicy missingPipeline = MissingPipelinePolicy::Wait;
    /// The editor's Play mode records the material pipelines made during gameplay into
    /// ProjectSettings/PipelineKeys.txt; game builds warm them up (Content/PipelineKeys.txt).
    bool recordKeys = true;
    /// Shaders, materials and effects outside maps (UI, script-only), or folders of them
    /// ("Assets/UI"): warmed up at first launch.
    std::vector<std::string> alwaysWarm;
    uint32_t threads = 0;          ///< threads compiling pipelines (0 = automatic)
    uint32_t cacheLimitMB = 256;   ///< the pipeline cache file's size limit
    /// The engine's own "Preparing shaders" screen (progress bar); off: the game draws its own (C# ShaderWarmup).
    bool builtInScreen = true;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};
const char* missingPipelinePolicyName(MissingPipelinePolicy policy);  // "wait", "skip"

struct RenderingSettings {
    static constexpr const char* kSection = "Rendering";
    RenderPath renderPath = RenderPath::ClusteredForward;
    uint32_t maxLights = 4096;           // point / spot / area lights drawn per frame (nearest first)
    // Lights -> clusters on the GPU (compute; Auto: from 128 lights in view) or the CPU.
    GpuWork lightAssignment = GpuWork::Auto;
    // Culling of the camera, the shadow cascades and the local lights' shadows on the GPU, drawn with (multi-)draw indirect
    // (Auto: from 256 opaque objects).
    GpuWork gpuCulling = GpuWork::Auto;
    // Objects hidden behind others are not drawn (needs culling on the GPU; the picture is the same).
    // Auto: from 1024 opaque objects or 1 million triangles; On: whenever the GPU culls.
    GpuWork occlusionCulling = GpuWork::Auto;
    // The depth of the opaque objects first, then only what one sees is lit (the picture is the same). Effects that read
    // the depth, such as ambient occlusion, need it anyway. Auto: with alpha-clipped materials or from 4 lamps.
    GpuWork depthPrepass = GpuWork::Auto;
    // Static meshes share vertex and index buffers, so that one multi-draw covers different meshes of a material:
    // how big such a buffer gets (MB, vertices and indices each) before another one is added. A mesh that is bigger
    // gets one of its size. 0: every mesh has buffers of its own.
    uint32_t meshArenaMB = 128;
    // MB of meshes on the GPU: beyond it, those not used for some seconds are dropped, the ones not used for the longest
    // time first, and loaded again when something shows them. Meshes in use are never dropped. 0: no limit.
    uint32_t meshMemoryMB = 512;
    // Texture streaming: the sharp levels of textures are loaded only for what is near or large on the screen, within
    // QualityLevel::textureMemoryMB. Off: every texture that is shown is loaded whole and stays.
    bool textureStreaming = true;
    // MB of sharper levels copied to the graphics card in a frame at most. Higher: sharp sooner, frames take longer meanwhile.
    uint32_t textureUploadMB = 8;
    // Decals placed by code (C# Decals.Place: bullet holes, blood, footprints) that stay in a world: a new one beyond it
    // makes the oldest fade out. 0: no limit. Decal components are not counted.
    uint32_t maxPlacedDecals = 1024;
    // Materials of one shader graph are drawn together, each object with its own material's values and (where the device
    // has texture tables: Vulkan) textures. Off: a draw per material (the picture is the same).
    bool materialBatching = true;
    ShadowSettings shadows;
    std::vector<RendererFeatureEntry> features;  // in the order they run at the same injection point
    // Applied under every Volume (the default volume): a .volume asset, 0 = built-in defaults.
    uint64_t defaultVolumeProfile = 0;
    std::vector<QualityLevel> qualityLevels;  // Low, Medium, High, Ultra unless the project changed them
    uint32_t defaultQuality = 2;         // index into qualityLevels: the editor and a game's first start
    // Game clients (not the editor): the API tried first (a player's choice, C# GraphicsSettings.SetApi,
    // and --rhi come before it) and whether the Full tier may be used (off: Compat on every device, to
    // test how the game looks there).
    GraphicsApi graphicsApi = GraphicsApi::Auto;
    bool fullTier = true;
    ShaderWarmupSettings shaderWarmup;

    RenderingSettings() : qualityLevels(defaultQualityLevels()) {}
    static std::vector<QualityLevel> defaultQualityLevels();  // Low, Medium, High, Ultra
    const QualityLevel& quality(uint32_t index) const;      // clamped (a level always exists)

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// The quality level a game runs with (C#: GraphicsSettings.QualityLevel; starts at defaultQuality).
// -1 = not chosen yet (defaultQuality).
int activeQualityLevel();
void setActiveQualityLevel(int index);

/// The player's changes to the project's shadow settings (C#: GraphicsSettings.ContactShadows, ...),
/// applied by whoever renders the game's view every frame. -1 = the project's value.
struct ShadowOverrides {
    int contactShadows = -1;   ///< 0 / 1
    int cascadeUpdate = -1;    ///< CascadeUpdate
    int fitToDepth = -1;       ///< 0 / 1
    float sunDirectionStep = -1.0f;
    int ssgiQuality = -1;      ///< screen-space GI: 0 off, 1..4 low..ultra (C#: GraphicsSettings.ScreenSpaceGI)
    int ssrQuality = -1;       ///< screen-space reflections: 0 off, 1..4 low..ultra (C#: GraphicsSettings.ScreenSpaceReflections)
    int liveLightQuality = -1; ///< live light from ray tracing: 0 off, 1..3 low..high (C#: GraphicsSettings.LiveLight)
    int surfaceCacheQuality = -1; ///< the surface cache: 0 off, 1..5 very low..very high (C#: GraphicsSettings.SurfaceCache)
    int giMethod = -1;         ///< GlobalIllumination, 0: the map's (C#: GraphicsSettings.GlobalIllumination)
    int antiAliasing = -1;     ///< AntiAliasing (C#: GraphicsSettings.AntiAliasing)
    int renderPath = -1;       ///< RenderPath (C#: GraphicsSettings.RenderPath)
    int ambientOcclusion = -1; ///< 0 / 1 (C#: GraphicsSettings.AmbientOcclusion)
    int depthOfField = -1;     ///< 0 / 1 (C#: GraphicsSettings.DepthOfField)
    int motionBlur = -1;       ///< 0 / 1 (C#: GraphicsSettings.MotionBlur)
    int reliefSteps = -1;      ///< as in QualityLevel (C#: GraphicsSettings.ReliefSteps)
    int reliefSilhouettes = -1;  ///< 0 / 1 (C#: GraphicsSettings.ReliefSilhouettes)
    int reliefShadows = -1;    ///< 0 / 1 (C#: GraphicsSettings.ReliefShadows)
    int surfaceCachePatchPixels = -1, surfaceCacheRays = -1, surfaceCacheFrameRays = -1, surfaceCacheResolution = -1, surfaceCacheFrames = -1;  ///< as in QualityLevel
};
ShadowOverrides& shadowOverrides();

/// Which ways of finding the light from the surroundings a view may use, after the map (its effects, GlobalIlluminationSettings)
/// and the quality level with the player's choice. The first one the graphics card can do runs: rayTraced, surfaceCache,
/// screenSpace; none: the bake, light probes and the sky.
struct GlobalIlluminationChoice {
    bool rayTraced = false, surfaceCache = false, screenSpace = false;
};
GlobalIlluminationChoice globalIlluminationOf(const EnvironmentSettings& environment, const QualityLevel& quality);

/// The player's changes to the quality level's upscaling and frame generation (C#: GraphicsSettings.Upscaler, ...).
struct UpscalingOverrides {
    std::optional<std::string> upscaler;  ///< "" = none
    int quality = -1;                     ///< UpscaleQuality
    float sharpness = -1.0f;
    int generatedFrames = -1;
    std::optional<std::string> frameGenerator;
};
UpscalingOverrides& upscalingOverrides();

/// What upscaling this process can do and does (C#: GraphicsSettings.Upscalers, a settings menu). Set by whoever draws
/// the game's view.
struct UpscalingInfo {
    struct Entry {
        std::string id, name;
        bool available = false;
        std::string reason;      ///< why not, in words for the player
        uint32_t maxFrames = 0;  ///< frame generators: the most frames between two drawn ones
        bool operator==(const Entry&) const = default;
    };
    std::vector<Entry> upscalers, frameGenerators;
    std::string upscaler;          ///< in use now ("" none)
    std::string frameGenerator;    ///< in use now ("" none)
    uint32_t generatedFrames = 0;  ///< per drawn frame, now
};
void setUpscalingInfo(UpscalingInfo info);
const UpscalingInfo& upscalingInfo();
/// Why the generated frames that are asked for are not shown, in words for the player ("" they are, or none are asked for).
void setFrameGenerationProblem(std::string problem);
const std::string& frameGenerationProblem();

/// A quality level with everything the player changed in it: ShadowOverrides, UpscalingOverrides, the texture memory and
/// the single values of QualityOptions.h.
QualityLevel withQualityOverrides(const QualityLevel& level);
/// The project's render path, or the one the player chose.
RenderPath withRenderPathOverride(RenderPath project);
/// Which render paths the renderer can draw with (bit 1 << RenderPath): their packages are loaded and the device can do them.
/// Said by whoever renders the game; 0 where nothing is drawn (a dedicated server).
void setRenderPathsAvailable(uint32_t paths);
uint32_t renderPathsAvailable();
/// The project's shadow settings with the player's overrides applied.
ShadowSettings withShadowOverrides(const ShadowSettings& project);

// What the last frame of the game's view cost (C#: GraphicsSettings.LastFrame, a debug overlay). Set by
// whoever renders it (the game client, the editor's Game view). gpuMs < 0: not measured.
struct FrameStats {
    float gpuMs = -1.0f;
    uint32_t drawCalls = 0;
    uint64_t triangles = 0;
};
void setLastFrameStats(const FrameStats& stats);
const FrameStats& lastFrameStats();

/// The graphics device this process draws with (C#: Graphics.Backend, Graphics.Tier, ...). Set by
/// me.graphics when it has created the device; a process without one (the dedicated server) keeps
/// the defaults (no backend).
struct GraphicsInfo {
    enum class Backend : uint8_t { None, Vulkan, WebGPU };
    enum class Tier : uint8_t { Full, Compat };
    Backend backend = Backend::None;
    Tier tier = Tier::Full;
    std::string tierReason;  ///< why this tier ("Compat requested (--tier=compat)", what the device lacks, ...)
    std::string backendReason;  ///< why this API and adapter (what was tried before it, what was asked for)
    bool rayTracing = false;  ///< it has ray tracing units and everything live light needs
    bool surfaceCache = false;  ///< it has everything the surface cache needs (also without ray tracing units)
    bool webgpuAvailable = false;  ///< the WebGPU backend (package me.graphics.webgpu) is in this build
    std::string adapter;     ///< the graphics card
    std::string api;         ///< e.g. "Vulkan 1.3.0"
};
void setGraphicsInfo(const GraphicsInfo& info);
const GraphicsInfo& graphicsInfo();

/// The shader warm-up and pipeline statistics as C# sees them (MultiEngine.ShaderWarmup,
/// Graphics.PipelineStats; docs/design/pipeline-cache.md). Field for field in C# (ShaderWarmup.cs).
struct ShaderWarmupStatus {
    int32_t running = 0;          ///< a warm-up is in progress
    float progress = 1.0f;        ///< 0..1 of the queued warm-ups
    int32_t firstLaunch = 0;      ///< the pipeline cache was empty or invalid at start
    uint32_t pending = 0;         ///< pipelines compiling now
    uint64_t created = 0;         ///< pipelines made since start
    uint64_t duringGameplay = 0;  ///< of them on the frame's thread while the game was played (stutters)
    uint64_t cacheHits = 0, cacheMisses = 0;
    uint32_t createdLastFrame = 0;
    float createdLastFrameMs = 0;
    uint64_t cacheBytes = 0;      ///< size of the pipeline cache on disk
};
/// What renders this process (the game client, the editor) fills in; a process without a renderer
/// (the dedicated server) has none and the C# API does nothing.
struct ShaderWarmupBridge {
    void (*status)(ShaderWarmupStatus* out) = nullptr;
    /// scope: 1 engine, 2 map (`map` = its name; "" the current one), 4 recorded keys, 8 Always Warm, 16 loaded materials.
    uint64_t (*begin)(uint32_t scope, const char* map) = nullptr;
    float (*progress)(uint64_t id) = nullptr;  ///< 1 when done
    void (*cancel)(uint64_t id) = nullptr;
    int32_t (*prewarm)(uint64_t asset) = nullptr;  ///< a material, shader graph or visual effect; 1 = queued
    void (*clearCache)() = nullptr;
    void (*setPolicy)(int32_t policy) = nullptr;   ///< MissingPipelinePolicy
    int32_t (*policy)() = nullptr;
};
void setShaderWarmupBridge(const ShaderWarmupBridge* bridge);  ///< null: none (the bridge must outlive its use)
const ShaderWarmupBridge* shaderWarmupBridge();

/// The player's display settings (C#: DisplaySettings): stored in the client's prefs.json under these keys and
/// read by the game client at start, before the window opens (like "graphics.api"). Missing keys: Project
/// Settings > Player (window size, Fullscreen = borderless, V-Sync, frame rate limit).
inline constexpr const char* kDisplayModePrefsKey = "display.windowMode";    ///< "windowed", "borderless", "fullscreen"
inline constexpr const char* kDisplayResolutionPrefsKey = "display.resolution";  ///< "1920x1080" (pixels)
inline constexpr const char* kDisplayVsyncPrefsKey = "display.vsync";          ///< true / false
inline constexpr const char* kDisplayFrameRateLimitPrefsKey = "display.frameRateLimit";  ///< frames per second, 0 = no limit
inline constexpr const char* kDisplayHdrPrefsKey = "display.hdr";                        ///< true / false
inline constexpr const char* kDisplayHdrPaperWhitePrefsKey = "display.hdrPaperWhite";  ///< nits, 0 = follow the display
inline constexpr const char* kDisplayHdrPeakPrefsKey = "display.hdrPeak";              ///< nits, 0 = follow the display
inline constexpr const char* kDisplayHdrUiPrefsKey = "display.hdrUi";                  ///< nits, 0 = as paper white
struct DisplayPrefs {
    int32_t mode = -1;    ///< 0 windowed, 1 borderless, 2 fullscreen; -1 not set
    int32_t width = 0;    ///< 0 not set
    int32_t height = 0;
    int32_t vsync = -1;   ///< 0 / 1; -1 not set
    int32_t frameRateLimit = -1;  ///< 0 = no limit; -1 not set
    int32_t hdr = -1;     ///< 0 / 1; -1 not set
    float hdrPaperWhite = -1.0f, hdrPeak = -1.0f, hdrUi = -1.0f;  ///< nits, 0 = follow the display; -1 not set
};
/// Reads the display keys of a prefs.json object; wrong values count as not set. True when any key was set.
bool readDisplayPrefs(const nlohmann::json& prefs, DisplayPrefs& out);
/// "1920x1080" (also "1920 x 1080"): false when it is not a size of 320x200 .. 16384x16384.
bool parseResolution(std::string_view text, int32_t& width, int32_t& height);

/// What the C# DisplaySettings changes: the game client's window (it registers this bridge; the editor and the
/// dedicated server do not, so there the C# API only stores the choice). Calls come from game code on the main
/// thread; a change may take effect at the start of the next frame.
/// HDR output (C#: DisplaySettings.Hdr). Brightness in nits.
struct HdrStatus {
    int32_t available = 0;  ///< display, driver and graphics API have HDR
    int32_t active = 0;     ///< the frames are HDR now
    float paperWhite = 0, peak = 0, ui = 0;    ///< what the picture is drawn for
    float displayWhite = 0, displayPeak = 0;  ///< what the system says about the display (0: unknown)
};
struct HdrChoice {
    int32_t enabled = 0;
    float paperWhite = 0, peak = 0, ui = 0;  ///< 0 = follow the display (ui: as paper white)
};
struct DisplayBridge {
    /// out4: window mode (0..2), width, height (pixels), vsync (0 / 1).
    void (*state)(int32_t* out4) = nullptr;
    /// Up to `max` resolutions of the window's display as (width, height, refresh rate in mHz) triples, largest
    /// first; returns how many there are.
    int32_t (*resolutions)(int32_t* out, int32_t max) = nullptr;
    /// 1 = accepted (applied before the next frame).
    int32_t (*apply)(int32_t mode, int32_t width, int32_t height, int32_t vsync) = nullptr;
    /// Why HDR is not available, empty when it is.
    void (*hdrStatus)(HdrStatus& out, std::string& reason) = nullptr;
    /// What was asked for last, and asking for something else (before the next frame).
    void (*hdrChoice)(HdrChoice& out) = nullptr;
    void (*setHdr)(const HdrChoice& choice) = nullptr;
    /// The test picture for the peak brightness, in parts of the window (width 0: none).
    void (*hdrPattern)(float x, float y, float width, float height) = nullptr;
};
void setDisplayBridge(const DisplayBridge* bridge);  ///< null: none (the bridge must outlive its use)
const DisplayBridge* displayBridge();

/// The most frames per second this process draws, 0 = no limit (C#: DisplaySettings.FrameRateLimit). Set at start by the
/// game client, and by the editor for its play mode (Project Settings > Player, the player's prefs); game code changes
/// it any time, on any thread. Their main loops read it before every frame (me/core/FrameLimiter.h).
void setFrameRateLimit(int32_t fps);  ///< below 0: no limit
int32_t frameRateLimit();

/// Emitted into the game world when a warm-up has finished (C#: ShaderWarmupCompleted).
struct ShaderWarmupCompleted {
    uint32_t pipelines = 0;   ///< made while it ran
    float seconds = 0;
    uint32_t firstLaunch = 0; ///< it was the first-launch warm-up
    uint32_t cancelled = 0;
};
inline constexpr const char* kShaderWarmupCompletedName = "MultiEngine.ShaderWarmupCompleted";
class World;
int32_t registerShaderWarmupEvent(World& world);  ///< the event type's id in that world

const char* renderPathName(RenderPath path);        // "clusteredForward" / "deferred" (as saved)
bool renderPathFromName(std::string_view name, RenderPath& out);  // false: unknown (the caller keeps its default)
const char* shadowFilterName(ShadowFilter filter);  // "hardwarePCF" / "pcss" (as saved)
const char* cascadeUpdateName(CascadeUpdate update);  // "everyFrame" / "staggered" (as saved)

}  // namespace me
