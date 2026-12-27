#pragma once
// What a camera's surroundings look like: exposure, tonemapping, color grading, bloom and the
// other post-processing effects, the sky, fog and clouds. Plain data shared by every process
// (the dedicated server never draws, but it may own Volume entities and change their weight,
// e.g. for weather that every player sees).
//
// Where the values come from: Volume entities (RenderComponents.h). A Volume references a volume
// profile asset (.volume, JSON) that overrides some parameters of some effects; the renderer's
// camera blends every volume that reaches it (global ones everywhere, box / sphere ones inside
// and within their blend distance), by priority, on top of the project's default profile
// (Project Settings > Rendering) and the built-in defaults below. The result is one
// EnvironmentSettings per camera and frame: the render pipeline only ever sees that struct.
//
// The parameter table (environmentParams()) describes every field of EnvironmentSettings: the
// editor draws profiles from it, profiles are saved by its names, C# changes parameters by them
// ("bloom.intensity"), and blending walks it. Adding a parameter = a field + one table entry.
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me {

// ------------------------------------------------------------------------------ the effects
// Colors are linear RGB(A) floats (the editor shows them as sRGB). Light-like quantities use
// physical units: EV100 for exposure, nits (cd/m^2) for sky brightness, meters for distances.

enum class ExposureMode : int32_t { Fixed = 0, Automatic = 1, PhysicalCamera = 2 };
enum class MeteringMode : int32_t { Average = 0, CenterWeighted = 1 };
struct ExposureSettings {
    int32_t mode = 0;               // ExposureMode
    float fixedEV = 14.7f;          // Fixed: EV100 (14.7 ~ a sunny day at the engine's default sun)
    float compensation = 0.0f;      // EV added to every mode (+1 = twice as bright)
    float minEV = -2.0f;            // Automatic: the darkest / brightest scene it adapts to
    float maxEV = 16.0f;
    float speedUp = 3.0f;           // EV per second when it gets darker (the eye opens)
    float speedDown = 1.0f;         // EV per second when it gets brighter
    int32_t metering = 1;           // MeteringMode
    float histogramLow = 40.0f;     // % of the darkest pixels ignored
    float histogramHigh = 90.0f;    // % above which the brightest pixels are ignored
    float aperture = 16.0f;         // PhysicalCamera: f-number
    float shutterSpeed = 0.008f;    // seconds (1/125)
    float iso = 100.0f;
};

enum class TonemapMode : int32_t { None = 0, Neutral = 1, ACES = 2, AgX = 3, Reinhard = 4 };
struct TonemappingSettings {
    int32_t mode = 0;  // TonemapMode. Neutral = Khronos PBR Neutral (keeps hues), AgX = Blender's
    int32_t agxLook = 0;  // AgX: 0 base, 1 punchy
};

struct BloomSettings {
    float intensity = 0.0f;         // 0 = off
    float threshold = 0.9f;         // brightness (after exposure) where bloom starts
    float knee = 0.5f;              // softness of the threshold
    float scatter = 0.7f;           // how wide it spreads
    std::array<float, 4> tint{1, 1, 1, 1};
    float clamp = 65000.0f;         // brightest value that may bloom (fireflies)
    uint64_t dirtTexture = 0;       // lens dirt (a texture asset), lit by the bloom
    float dirtIntensity = 0.0f;
};

struct ColorAdjustmentsSettings {
    float postExposure = 0.0f;      // EV, after auto exposure (does not change what it measures)
    float contrast = 0.0f;          // -100..100
    std::array<float, 4> colorFilter{1, 1, 1, 1};
    float hueShift = 0.0f;          // degrees
    float saturation = 0.0f;        // -100..100
};

struct WhiteBalanceSettings {
    float temperature = 0.0f;       // -100 (cooler) .. 100 (warmer)
    float tint = 0.0f;              // -100 (green) .. 100 (magenta)
};

// Trackballs: rgb = color (neutral 1, 1, 1), w = offset of all three (neutral 0).
struct LiftGammaGainSettings {
    std::array<float, 4> lift{1, 1, 1, 0};
    std::array<float, 4> gamma{1, 1, 1, 0};
    std::array<float, 4> gain{1, 1, 1, 0};
};

struct ShadowsMidtonesHighlightsSettings {
    std::array<float, 4> shadows{1, 1, 1, 0};
    std::array<float, 4> midtones{1, 1, 1, 0};
    std::array<float, 4> highlights{1, 1, 1, 0};
    float shadowsStart = 0.0f, shadowsEnd = 0.3f;
    float highlightsStart = 0.55f, highlightsEnd = 1.0f;
};

struct SplitToningSettings {
    std::array<float, 4> shadows{0.2176376f, 0.2176376f, 0.2176376f, 1};     // middle gray (sRGB 0.5) = neutral
    std::array<float, 4> highlights{0.2176376f, 0.2176376f, 0.2176376f, 1};
    float balance = 0.0f;           // -100..100
};

struct VignetteSettings {
    float intensity = 0.0f;
    std::array<float, 4> color{0, 0, 0, 1};
    std::array<float, 2> center{0.5f, 0.5f};
    float smoothness = 0.2f;
    int32_t rounded = 0;            // 1: a circle whatever the aspect
};

struct ChromaticAberrationSettings {
    float intensity = 0.0f;         // 0..1
};

struct LensDistortionSettings {
    float intensity = 0.0f;         // -1 (pincushion) .. 1 (barrel)
    float scale = 1.0f;
};

struct FilmGrainSettings {
    float intensity = 0.0f;         // 0..1
    float response = 0.8f;          // less grain on bright pixels
    float size = 1.0f;              // grain size in pixels
};

// ---- sky
enum class SkyType : int32_t { None = 0, Gradient = 1, Cubemap = 2, Physical = 3 };
struct SkySettings {
    int32_t type = 0;               // SkyType. None: the camera's background color
    float exposure = 0.0f;          // EV added to the sky's brightness
    int32_t ambientFromSky = 1;     // 1: ambient light (and reflections) come from the sky, not the AmbientLight component
    float ambientIntensity = 1.0f;  // multiplier of the sky's ambient light
    float reflectionIntensity = 1.0f;
};

struct GradientSkySettings {
    std::array<float, 4> top{0.18f, 0.36f, 0.76f, 1};      // linear
    std::array<float, 4> middle{0.62f, 0.72f, 0.86f, 1};
    std::array<float, 4> bottom{0.30f, 0.27f, 0.24f, 1};
    float diffusion = 1.0f;         // sharpness of the horizon (bigger = sharper)
    float intensity = 8000.0f;      // nits (cd/m^2) of a color value of 1
};

struct CubemapSkySettings {
    uint64_t texture = 0;           // a texture asset: an equirectangular panorama (.hdr / .png / .jpg)
    float rotation = 0.0f;          // degrees around the up axis
    float intensity = 8000.0f;      // nits of a texel value of 1
    std::array<float, 4> tint{1, 1, 1, 1};
};

// Earth-like atmosphere (Hillaire 2020, "A Scalable and Production Ready Sky and Atmosphere
// Rendering Technique"). Scattering coefficients per megameter (1/Mm).
struct PhysicalSkySettings {
    float planetRadius = 6360.0f;       // km
    float atmosphereHeight = 100.0f;    // km
    std::array<float, 4> rayleighScattering{5.802f, 13.558f, 33.1f, 1};  // 1/Mm
    float rayleighHeight = 8.0f;        // km: scale height (density falls to 1/e)
    float mieScattering = 3.996f;       // 1/Mm
    float mieAbsorption = 4.4f;         // 1/Mm
    float mieHeight = 1.2f;             // km
    float mieAnisotropy = 0.8f;
    std::array<float, 4> ozoneAbsorption{0.650f, 1.881f, 0.085f, 1};  // 1/Mm
    std::array<float, 4> groundAlbedo{0.3f, 0.3f, 0.3f, 1};
    float sunDiskSize = 0.545f;         // degrees (apparent diameter)
    float sunDiskIntensity = 1.0f;      // multiplier of the visible disk
    float multiScattering = 1.0f;       // 0..1: light scattered more than once (brighter, softer)
    float aerialPerspective = 1.0f;     // how much the air hazes distant objects (0 = off)
    std::array<float, 4> nightSky{0.0004f, 0.0006f, 0.0012f, 1};  // linear, x intensity below
    float nightSkyIntensity = 1.0f;     // nits of the night sky color 1 (stars are a cubemap sky's job)
};

// ---- fog
enum class FogColorMode : int32_t { SkyColor = 0, Constant = 1 };
struct FogSettings {
    int32_t enabled = 0;
    float meanFreePath = 400.0f;    // m: the distance at which fog hides ~63% (at base height)
    float baseHeight = 0.0f;        // m: full density below
    float maxHeight = 50.0f;        // m: above baseHeight the density falls off; at maxHeight it is ~1/e
    float maxDistance = 5000.0f;    // m: no more fog is added beyond
    int32_t colorMode = 0;          // FogColorMode
    std::array<float, 4> color{0.6f, 0.65f, 0.7f, 1};  // Constant (linear)
    float colorIntensity = 3000.0f; // nits of the constant color 1
    std::array<float, 4> tint{1, 1, 1, 1};  // SkyColor: multiplies the sky's color
    // volumetric: lit by the sun (with shadows) and by local lights, in a frustum-aligned grid
    int32_t volumetric = 0;
    std::array<float, 4> albedo{1, 1, 1, 1};
    float anisotropy = 0.2f;        // -1 back .. 1 forward scattering
    float volumetricDistance = 150.0f;  // m covered by the grid (further: analytic fog)
    float sliceDistribution = 0.6f; // 0 linear .. 1 more slices near the camera
    float sunIntensity = 1.0f;      // multiplier of the sun in the fog (god rays)
    float lightsIntensity = 1.0f;   // multiplier of point / spot / area lights in the fog
    float ambientIntensity = 1.0f;
    float temporalBlend = 0.9f;     // 0..0.98: reuse of last frame's fog (smoother, can smear)
    float noiseIntensity = 0.0f;    // 0..1: patchy fog from 3D noise
    float noiseScale = 40.0f;       // m: size of the patches
    std::array<float, 4> wind{1.0f, 0.0f, 0.2f, 0};  // xyz m/s: noise drift
};

// ---- clouds
struct VolumetricCloudsSettings {
    int32_t enabled = 0;
    float coverage = 0.45f;         // 0..1: how much of the sky is covered
    float density = 0.6f;           // 0..1+
    float bottomAltitude = 1000.0f; // m above the planet's surface: where the clouds' flat bases are (fair-weather cumulus ~0.6-2 km)
    float thickness = 1800.0f;      // m from the base to the highest tops (cumulus 1-2 km, towering ones more)
    float shapeScale = 1.0f;        // bigger = smaller clouds
    float erosion = 0.6f;           // 0..1: how much detail noise eats at the edges
    float erosionScale = 1.0f;
    float windSpeed = 30.0f;        // km/h
    float windDirection = 30.0f;    // degrees (0 = +X, 90 = +Z)
    float ambientDimmer = 1.0f;
    float sunDimmer = 1.0f;
    float powderEffect = 0.5f;      // 0..1: darker edges facing the sun
    int32_t shadows = 1;            // clouds darken the ground (cloud shadow map)
    float shadowOpacity = 0.8f;
    uint64_t weatherMap = 0;        // optional texture: r = coverage, g = type (0 stratus .. 1 cumulus)
    float weatherMapSize = 40.0f;   // km covered by the weather map
};

struct CloudLayerSettings {          // a cheap 2D layer (low quality levels, or high cirrus above volumetric clouds)
    int32_t enabled = 0;
    float opacity = 0.6f;
    float altitude = 8000.0f;       // m
    float scale = 1.0f;
    float coverage = 0.5f;
    float windSpeed = 20.0f;        // km/h
    float windDirection = 30.0f;
    std::array<float, 4> tint{1, 1, 1, 1};
    uint64_t texture = 0;           // optional (r = density); procedural when none
};

// ---- depth of field, motion blur, ambient occlusion, reflections (stage "extras")
enum class DepthOfFieldMode : int32_t { Off = 0, Gaussian = 1, Bokeh = 2 };
enum class DepthOfFieldFocus : int32_t { Distance = 0, Middle = 1 };
struct DepthOfFieldSettings {
    int32_t mode = 0;
    int32_t focus = 0;              // DepthOfFieldFocus. Middle: on what is in the middle of the picture, in both modes through a lens
    float focusSpeed = 6.0f;        // Middle: how fast the focus follows (1 / s)
    float focusDistance = 10.0f;    // Distance: m
    float aperture = 5.6f;          // a lens (Bokeh; Gaussian with the focus in the middle): f-number (smaller = more blur)
    float focalLength = 50.0f;      // mm
    float nearStart = 0.0f, nearEnd = 4.0f;    // Gaussian with the focus at a distance: m
    float farStart = 20.0f, farEnd = 60.0f;
    float maxRadius = 8.0f;         // pixels at 1080p
};

struct MotionBlurSettings {
    float intensity = 0.0f;         // 0..1: how much of a frame of `frameRate` the shutter is open (a film camera: 0.5)
    float frameRate = 30.0f;        // so many frames a second the blur is made for, whatever the game's are; 0: the game's own
    float maxVelocity = 64.0f;      // pixels at 1080p
};

struct AmbientOcclusionSettings {
    float intensity = 0.0f;         // 0 = off
    float radius = 1.0f;            // m
    float directLightingStrength = 0.0f;  // 0..1: also darkens direct light
    float thickness = 0.5f;
};

struct ScreenSpaceReflectionsSettings {
    int32_t enabled = 0;
    float intensity = 1.0f;
    float maxDistance = 60.0f;      // m
    float thickness = 0.4f;         // m
    float minSmoothness = 0.2f;     // only surfaces at least this smooth (rougher ones: blurrier reflections)
};

/// Screen-space global illumination (docs/design/ssgi.md): diffuse light bounced off what is on screen,
/// with the sky / AmbientLight in the directions nothing on screen covers. Off unless a map turns it on;
/// quality per quality level (QualityLevel::ssgiQuality). Replaces GTAO while it is on.
struct ScreenSpaceGISettings {
    int32_t enabled = 0;
    float intensity = 1.0f;          ///< multiplies the indirect diffuse light
    float radius = 3.0f;             ///< m: how far a pixel looks for surfaces that light or shade it
    float thickness = 0.5f;          ///< m: how thick surfaces are assumed to be (light passes behind thinner ones)
    float bounce = 1.0f;             ///< 0..1: screen light (and with it every further bounce) multiplier
    float fallbackIntensity = 1.0f;  ///< the sky's / AmbientLight's light in directions nothing on screen covers
};

/// Live light from ray tracing (package me.livelight, docs/design/live-light.md): the light from the surroundings and
/// reflections, also of what is not on screen, found with rays every frame. Off unless a map turns it on; only on graphics
/// cards with ray tracing units and where QualityLevel::liveLightQuality allows it: elsewhere the map's bake, light probes,
/// SSGI and SSR do the same work. While it is on it replaces them on opaque surfaces.
struct LiveLightSettings {
    int32_t enabled = 0;
    float intensity = 1.0f;       ///< multiplies the light from the surroundings
    float range = 100.0f;         ///< m: how far rays reach, and how far around the camera objects are in the scene they see
    float bounce = 1.0f;          ///< 0..1: light surfaces give back (every bounce again)
    float placeSize = 0.25f;      ///< m: how fine the light in the world is kept near the camera
    float settleFrames = 12.0f;   ///< frames the light in the world is averaged over: fewer follow changes faster, more are calmer
    int32_t reflections = 1;      ///< rays where screen-space reflections find nothing
    float minSmoothness = 0.6f;   ///< of the surfaces that get them
    int32_t sunShadows = 0;       ///< the main light's shadows on opaque surfaces: a ray per pixel in place of the shadow maps
};

/// Rays of light around the sun, found in the picture alone (docs/design/lens-flares.md): cheap, for weak graphics cards and
/// scenes without volumetric fog. They show only while the sun is in the picture or near its edge; where the volumetric fog
/// is drawn, its own rays take their place, never both.
struct LightShaftsSettings {
    float intensity = 0.0f;          ///< 0 = off; 1: what haze of this distance scatters
    float tint[4] = {1, 1, 1, 1};    ///< multiplied with the sun's color
    float hazeDistance = 2500.0f;    ///< m: how far one sees in the haze that shows the rays; smaller = stronger
    float range = 300.0f;            ///< m: how much air in front of things counts
    float anisotropy = 0.75f;        ///< 0..1: how much stronger the rays are close to the sun
    float length = 0.8f;             ///< how far a shadow reaches, as a part of the way to the sun
};

/// What a lens makes of bright lights (docs/design/lens-flares.md): ghosts, glow and rays, gone as far as something covers the
/// light. How it looks is an asset (.lensflare, LensFlare.h); how bright it is follows from the light that reaches the camera.
struct LensFlareSettings {
    float intensity = 0.0f;          ///< 0 = off; 1: as the lens would show it
    uint64_t look = 0;               ///< .lensflare asset; 0: the engine's photo lens
    float sun = 1.0f;                ///< multiplies the flares of directional lights
    float lamps = 1.0f;              ///< multiplies those of the other lights
    int32_t lights = 0;              ///< 0: every light, 1: only lights with a LensFlare component
    float scale = 1.0f;              ///< size of everything but the ghosts' places
    int32_t maxLights = 16;          ///< the brightest ones in view
    float reach = 0.25f;             ///< heights of the picture beyond its edge where lights still count
};

/// The surface cache (package me.livelight, docs/design/surface-cache-gi.md): the light from the surroundings kept on patches of
/// the surfaces in view, a few rays per patch and frame. Off unless a map turns it on (or chooses it: GlobalIlluminationSettings).
/// Runs on every graphics card of the Full tier, faster with ray tracing units. Replaces bakes and probes on opaque surfaces.
struct SurfaceCacheSettings {
    int32_t enabled = 0;
    float intensity = 1.0f;       ///< multiplies the light from the surroundings
    float range = 100.0f;         ///< m: how far rays reach, and how far around the camera objects are in the scene they see
    float bounce = 1.0f;          ///< 0..1: light surfaces give back (every bounce again)
    float patchSize = 0.25f;      ///< m: the smallest patches, near the camera (larger ones farther away)
    float settleFrames = 24.0f;   ///< frames a patch's light is averaged over: fewer follow changes faster, more are calmer
    float smallDetail = 1.0f;     ///< 0..1: how much things smaller than a patch shade and color what is next to them (from the screen)
};

/// How a map finds the light from the surroundings: every way has strengths and weaknesses (docs/manual/en/12-shadows-and-gi.md).
enum class GlobalIllumination : int32_t {
    Effects = 0,       ///< what the map's effects turn on: Live Light, else Surface Cache, else Screen Space GI
    Baked = 1,         ///< lightmaps, light probes and the sky alone
    ScreenSpace = 2,   ///< light bounced off what is on screen, over the bake and the sky
    SurfaceCache = 3,  ///< light kept on patches of the surfaces in view
    RayTraced = 4,     ///< rays from the pixels (Live Light)
};
struct GlobalIlluminationSettings {
    int32_t method = 0;  ///< GlobalIllumination
};

/// The wind near the ground: moves grass and trees (package me.vegetation, me_wind.slang). Clouds and water have their own.
struct WindSettings {
    float speed = 12.0f;             ///< km/h, on average
    float direction = 30.0f;         ///< degrees: where it blows to (0 = +X, 90 = +Z)
    float gusts = 0.6f;              ///< 0..1: how much stronger and weaker it gets
    float gustSize = 45.0f;          ///< m
};

struct EnvironmentSettings {
    ExposureSettings exposure;
    TonemappingSettings tonemapping;
    BloomSettings bloom;
    ColorAdjustmentsSettings colorAdjustments;
    WhiteBalanceSettings whiteBalance;
    LiftGammaGainSettings liftGammaGain;
    ShadowsMidtonesHighlightsSettings shadowsMidtonesHighlights;
    SplitToningSettings splitToning;
    VignetteSettings vignette;
    ChromaticAberrationSettings chromaticAberration;
    LensDistortionSettings lensDistortion;
    FilmGrainSettings filmGrain;
    SkySettings sky;
    GradientSkySettings gradientSky;
    CubemapSkySettings cubemapSky;
    PhysicalSkySettings physicalSky;
    FogSettings fog;
    VolumetricCloudsSettings clouds;
    CloudLayerSettings cloudLayer;
    DepthOfFieldSettings depthOfField;
    MotionBlurSettings motionBlur;
    AmbientOcclusionSettings ambientOcclusion;
    ScreenSpaceReflectionsSettings ssr;
    ScreenSpaceGISettings ssgi;
    LiveLightSettings liveLight;
    LightShaftsSettings lightShafts;
    LensFlareSettings lensFlare;
    SurfaceCacheSettings surfaceCache;
    GlobalIlluminationSettings gi;
    WindSettings wind;
};

// The exposure (the factor scene luminance in nits is multiplied by) of an EV100.
inline float exposureFromEV100(float ev100) { return 1.0f / (1.2f * std::exp2(ev100)); }
// EV100 of a physical camera.
float ev100FromCamera(float aperture, float shutterSpeed, float iso);

// ------------------------------------------------------------------------------ the parameter table
enum class EnvParamKind : uint8_t {
    Float,      // float
    Int,        // int32
    Bool,       // int32 0/1
    Enum,       // int32 index into options
    Color,      // float4, linear (alpha unused)
    HdrColor,   // float4, linear, may exceed 1
    Trackball,  // float4: rgb color around 1 + w offset
    Vec2,       // float2
    Vec3,       // float4 (xyz used)
    Texture,    // uint64 asset id (a texture)
    LensFlare,  // uint64 asset id (a .lensflare)
};

struct EnvironmentEffect {
    const char* id;      // "bloom" (saved in profiles)
    const char* label;   // "Bloom" (editor)
    const char* group;   // "Post-processing", "Sky", "Fog", "Clouds", "Lens", ...
    const char* description;
};

struct EnvironmentParam {
    uint16_t effect;     // index into environmentEffects()
    const char* id;      // "intensity" (saved in profiles; C#: "bloom.intensity")
    const char* label;
    EnvParamKind kind;
    uint32_t offset;     // into EnvironmentSettings
    float min, max;      // sliders when max > min
    std::vector<const char*> options;  // Enum
    const char* tooltip;
    bool logarithmic = false;  // slider scale
};

const std::vector<EnvironmentEffect>& environmentEffects();
const std::vector<EnvironmentParam>& environmentParams();
int findEnvironmentEffect(std::string_view id);                  // -1 if unknown
/// An effect id older files may hold that the engine no longer has (read without a warning, not written back).
bool isRetiredEnvironmentEffect(std::string_view id);
int findEnvironmentParam(std::string_view effect, std::string_view param);  // -1 if unknown
int findEnvironmentParam(std::string_view dotted);              // "bloom.intensity"
size_t environmentParamSize(EnvParamKind kind);                 // bytes in EnvironmentSettings

// ------------------------------------------------------------------------------ profiles
// The value of one parameter, whatever its kind (floats in f, ints and bools in i, assets in asset).
struct EnvValue {
    std::array<float, 4> f{0, 0, 0, 0};
    int32_t i = 0;
    uint64_t asset = 0;
};

// A .volume file: which parameters of which effects it overrides, and with what.
//   { "version": 1, "effects": { "bloom": { "intensity": 0.4, "tint": [1, 0.9, 0.8] },
//                                "exposure": { "mode": "Automatic" } } }
// An effect may be switched off without losing its values: "bloom": { "active": false, ... }.
struct VolumeProfile {
    struct Override {
        uint16_t param = 0;  // index into environmentParams()
        EnvValue value;
    };
    std::vector<Override> overrides;     // sorted by param
    std::vector<uint16_t> inactiveEffects;

    bool has(uint16_t param) const;
    const Override* find(uint16_t param) const;
    void set(uint16_t param, const EnvValue& value);  // adds or replaces
    void clear(uint16_t param);
    bool effectActive(uint16_t effect) const;
    void setEffectActive(uint16_t effect, bool active);
    bool hasEffect(uint16_t effect) const;  // any of its parameters is overridden
    void removeEffect(uint16_t effect);

    void read(const nlohmann::json& j, std::vector<std::string>* warnings = nullptr);
    nlohmann::json write() const;
};

bool readVolumeProfile(const std::filesystem::path& path, VolumeProfile& out, std::string* error = nullptr);
bool writeVolumeProfile(const std::filesystem::path& path, const VolumeProfile& profile, std::string* error = nullptr);

// One parameter as stored in EnvironmentSettings, and back.
EnvValue getEnvironmentValue(const EnvironmentSettings& s, const EnvironmentParam& p);
void setEnvironmentValue(EnvironmentSettings& s, const EnvironmentParam& p, const EnvValue& v);
// Profile JSON <-> value.
nlohmann::json environmentValueToJson(const EnvironmentParam& p, const EnvValue& v);
bool environmentValueFromJson(const EnvironmentParam& p, const nlohmann::json& j, EnvValue& out);

// Blends a profile into `s` with weight t (0..1): numbers and colors are interpolated, on/off
// switches, enums and textures take the profile's value as soon as t > 0.
void applyVolumeProfile(EnvironmentSettings& s, const VolumeProfile& profile, float t);

// Profiles of the open project by asset id: the files are assets of the AssetManager (loaded on first
// use, read again when the file changes); this keeps each profile with its runtime overrides on top.
// Runtime overrides (C#: VolumeProfiles.Set) change the loaded copy only (not the file)
// and survive reloads until cleared. Thread-safe enough for one render thread + script calls.
class VolumeProfileCache {
public:
    static VolumeProfileCache& instance();
    // nullptr when the asset is missing or not a profile. The pointer is good until the next get() of the
    // same profile on another thread changes it (one render thread: until the next frame).
    const VolumeProfile* get(uint64_t assetId);
    void invalidate(uint64_t assetId);  // reload on next get()
    // An edited profile, shown before (and while) it is saved (the editor's inspector).
    void put(uint64_t assetId, const VolumeProfile& profile);
    void clear();                       // project closed
    // Runtime changes (C#): a parameter overridden with a value, or the override removed again.
    bool setRuntime(uint64_t assetId, int param, const EnvValue& value);
    void clearRuntime(uint64_t assetId);
    uint64_t version() const { return version_; }  // changes on every reload / runtime change

private:
    struct Entry;
    std::vector<std::unique_ptr<Entry>> entries_;
    uint64_t version_ = 1;
    Entry* entry(uint64_t assetId, bool load);
};

}  // namespace me
