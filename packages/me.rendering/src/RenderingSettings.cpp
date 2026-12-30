#include "me/rendering/RenderingSettings.h"
#include "me/world/World.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <utility>

#include "me/assets/AssetDatabase.h"
#include "me/core/Json.h"
#include "me/rendering/Environment.h"
#include "me/rendering/QualityOptions.h"
#include "me/rendering/TextureStreaming.h"

namespace me {
using nlohmann::json;

const char* gpuWorkName(GpuWork mode) {
    switch (mode) {
        case GpuWork::Off: return "off";
        case GpuWork::On: return "on";
        default: return "auto";
    }
}

bool gpuWorkFromName(std::string_view name, GpuWork& out) {
    if (name == "auto") out = GpuWork::Auto;
    else if (name == "off") out = GpuWork::Off;
    else if (name == "on") out = GpuWork::On;
    else return false;
    return true;
}

const char* renderPathName(RenderPath path) {
    switch (path) {
        case RenderPath::ClusteredForward: return "clusteredForward";
        case RenderPath::Deferred: return "deferred";
    }
    return "clusteredForward";
}

bool renderPathFromName(std::string_view name, RenderPath& out) {
    if (name == "clusteredForward") out = RenderPath::ClusteredForward;
    else if (name == "deferred") out = RenderPath::Deferred;
    else return false;
    return true;
}

const char* graphicsApiName(GraphicsApi api) {
    switch (api) {
        case GraphicsApi::Vulkan: return "vulkan";
        case GraphicsApi::WebGPU: return "webgpu";
        case GraphicsApi::Auto: break;
    }
    return "auto";
}

bool graphicsApiFromName(std::string_view name, GraphicsApi& out) {
    if (name == "auto") out = GraphicsApi::Auto;
    else if (name == "vulkan") out = GraphicsApi::Vulkan;
    else if (name == "webgpu") out = GraphicsApi::WebGPU;
    else return false;
    return true;
}

const char* cascadeUpdateName(CascadeUpdate update) { return update == CascadeUpdate::Staggered ? "staggered" : "everyFrame"; }

const char* shadowFilterName(ShadowFilter filter) {
    switch (filter) {
        case ShadowFilter::HardwarePCF: return "hardwarePCF";
        case ShadowFilter::PCSS: return "pcss";
    }
    return "hardwarePCF";
}

namespace {

uint32_t powerOfTwoIn(uint32_t v, uint32_t lo, uint32_t hi) {
    v = std::clamp(v, lo, hi);
    uint32_t p = lo;
    while (p * 2 <= v) p *= 2;
    return p;
}

}  // namespace

json ShadowSettings::write() const {
    const ShadowSettings& s = *this;
    return {{"enabled", s.enabled},
            {"filter", shadowFilterName(s.filter)},
            {"pcfKernel", s.pcfKernel},
            {"precision", s.precision == ShadowPrecision::Depth16 ? 16 : 32},
            {"cascadeCount", s.cascadeCount},
            {"cascadeResolution", s.cascadeResolution},
            {"distance", s.distance},
            {"cascadeSplit", s.cascadeSplit},
            {"fadeRange", s.fadeRange},
            {"depthBias", s.depthBias},
            {"normalBias", s.normalBias},
            {"sunAngle", s.sunAngle},
            {"atlasSize", s.atlasSize},
            {"maxLocalShadows", s.maxLocalShadows},
            {"cacheLocalShadows", s.cacheLocalShadows},
            {"fitToDepth", s.fitToDepth},
            {"cascadeUpdate", cascadeUpdateName(s.cascadeUpdate)},
            {"sunDirectionStep", s.sunDirectionStep},
            {"contactShadows",
             {{"enabled", s.contact.enabled}, {"length", s.contact.length}, {"thickness", s.contact.thickness}, {"distance", s.contact.distance}}}};
}
void ShadowSettings::read(const json& j) {
    ShadowSettings& s = *this;
    if (!j.is_object()) return;
    jsonRead(j, "enabled", s.enabled);
    std::string filterName = shadowFilterName(s.filter);
    jsonRead(j, "filter", filterName);
    s.filter = filterName == "pcss" ? ShadowFilter::PCSS : ShadowFilter::HardwarePCF;  // unknown names: the default
    jsonRead(j, "pcfKernel", s.pcfKernel);
    int bits = s.precision == ShadowPrecision::Depth16 ? 16 : 32;
    jsonRead(j, "precision", bits);
    s.precision = bits == 16 ? ShadowPrecision::Depth16 : ShadowPrecision::Depth32;
    jsonRead(j, "cascadeCount", s.cascadeCount);
    jsonRead(j, "cascadeResolution", s.cascadeResolution);
    jsonRead(j, "distance", s.distance);
    jsonRead(j, "cascadeSplit", s.cascadeSplit);
    jsonRead(j, "fadeRange", s.fadeRange);
    jsonRead(j, "depthBias", s.depthBias);
    jsonRead(j, "normalBias", s.normalBias);
    jsonRead(j, "sunAngle", s.sunAngle);
    jsonRead(j, "atlasSize", s.atlasSize);
    jsonRead(j, "maxLocalShadows", s.maxLocalShadows);
    jsonRead(j, "cacheLocalShadows", s.cacheLocalShadows);
    jsonRead(j, "fitToDepth", s.fitToDepth);
    std::string update = cascadeUpdateName(s.cascadeUpdate);
    jsonRead(j, "cascadeUpdate", update);
    s.cascadeUpdate = update == "staggered" ? CascadeUpdate::Staggered : CascadeUpdate::EveryFrame;
    jsonRead(j, "sunDirectionStep", s.sunDirectionStep);
    s.sunDirectionStep = std::max(s.sunDirectionStep, 0.0f);
    if (auto c = j.find("contactShadows"); c != j.end() && c->is_object()) {
        jsonRead(*c, "enabled", s.contact.enabled);
        jsonRead(*c, "length", s.contact.length);
        jsonRead(*c, "thickness", s.contact.thickness);
        jsonRead(*c, "distance", s.contact.distance);
    }
    s.contact.length = std::max(s.contact.length, 0.01f);
    s.contact.thickness = std::max(s.contact.thickness, 0.005f);
    s.contact.distance = std::max(s.contact.distance, 1.0f);
    s.pcfKernel = s.pcfKernel <= 1 ? 1 : s.pcfKernel <= 3 ? 3 : s.pcfKernel <= 5 ? 5 : 7;
    s.cascadeCount = std::clamp<uint32_t>(s.cascadeCount, 1, 4);                   // the shaders' layout
    s.cascadeResolution = powerOfTwoIn(s.cascadeResolution, 256, 16384);
    s.distance = std::max(s.distance, 1.0f);
    s.cascadeSplit = std::clamp(s.cascadeSplit, 0.0f, 1.0f);
    s.fadeRange = std::clamp(s.fadeRange, 0.0f, 1.0f);
    s.depthBias = std::max(s.depthBias, 0.0f);
    s.normalBias = std::max(s.normalBias, 0.0f);
    s.sunAngle = std::clamp(s.sunAngle, 0.01f, 20.0f);
    s.atlasSize = powerOfTwoIn(s.atlasSize, 512, 16384);
}

// ============================================================================ quality

namespace {
const char* kAntiAliasingNames[] = {"none", "fxaa", "smaa", "taa", "msaa2", "msaa4", "msaa8"};
const char* kUpscaleQualityNames[] = {"native", "quality", "balanced", "performance", "ultraPerformance", "custom"};
const char* kGiMethodNames[] = {"map", "baked", "screenSpace", "surfaceCache", "rayTraced"};  // GlobalIllumination
constexpr uint32_t kGiMethods = 5;
int g_activeQuality = -1;
}  // namespace

int activeQualityLevel() { return g_activeQuality; }

namespace {
FrameStats g_lastFrame;
}
void setLastFrameStats(const FrameStats& stats) { g_lastFrame = stats; }
const FrameStats& lastFrameStats() { return g_lastFrame; }

namespace {
GraphicsInfo g_graphics;
}
void setGraphicsInfo(const GraphicsInfo& info) { g_graphics = info; }
const GraphicsInfo& graphicsInfo() { return g_graphics; }
void setActiveQualityLevel(int index) { g_activeQuality = index; }

const char* upscaleQualityName(UpscaleQuality quality) {
    const size_t i = static_cast<size_t>(quality);
    return i < std::size(kUpscaleQualityNames) ? kUpscaleQualityNames[i] : kUpscaleQualityNames[1];
}

float upscaleRenderScale(UpscaleQuality quality, float custom) {
    switch (quality) {
        case UpscaleQuality::NativeAA: return 1.0f;
        case UpscaleQuality::Quality: return 1.0f / 1.5f;
        case UpscaleQuality::Balanced: return 1.0f / 1.7f;
        case UpscaleQuality::Performance: return 0.5f;
        case UpscaleQuality::UltraPerformance: return 1.0f / 3.0f;
        case UpscaleQuality::Custom: break;
    }
    return std::clamp(custom, 1.0f / 3.0f, 1.0f);  // what every upscaler takes
}

UpscalingOverrides& upscalingOverrides() {
    static UpscalingOverrides overrides;
    return overrides;
}

namespace {
UpscalingInfo g_upscaling;
}
void setUpscalingInfo(UpscalingInfo info) { g_upscaling = std::move(info); }
const UpscalingInfo& upscalingInfo() { return g_upscaling; }

namespace {
std::string g_frameGenerationProblem;
}
void setFrameGenerationProblem(std::string problem) { g_frameGenerationProblem = std::move(problem); }
const std::string& frameGenerationProblem() { return g_frameGenerationProblem; }

ShadowOverrides& shadowOverrides() {
    static ShadowOverrides overrides;
    return overrides;
}

GlobalIlluminationChoice globalIlluminationOf(const EnvironmentSettings& env, const QualityLevel& q) {
    // what the map asks for: a method, or its effects
    GlobalIlluminationChoice c{env.liveLight.enabled != 0, env.surfaceCache.enabled != 0, env.ssgi.enabled != 0};
    auto method = static_cast<GlobalIllumination>(env.gi.method);
    const bool any = method == GlobalIllumination::Effects ? c.rayTraced || c.surfaceCache || c.screenSpace : method != GlobalIllumination::Baked;
    // the level or the player choose how, not whether: a map without it was made to look right without
    if (any && q.giMethod != 0) method = static_cast<GlobalIllumination>(q.giMethod);
    if (method != GlobalIllumination::Effects) {  // the chosen one, and simpler ones where it cannot run
        c.rayTraced = method == GlobalIllumination::RayTraced;
        c.surfaceCache = c.rayTraced || method == GlobalIllumination::SurfaceCache;
        c.screenSpace = c.surfaceCache || method == GlobalIllumination::ScreenSpace;
    }
    c.rayTraced &= q.liveLightQuality > 0;
    c.surfaceCache &= q.surfaceCacheQuality > 0;
    c.screenSpace &= q.ssgiQuality > 0;
    return c;
}

QualityLevel withQualityOverrides(const QualityLevel& level) {
    QualityLevel q = level;
    if (shadowOverrides().ambientOcclusion >= 0) q.ambientOcclusion = shadowOverrides().ambientOcclusion != 0;
    if (shadowOverrides().depthOfField >= 0) q.depthOfField = shadowOverrides().depthOfField != 0;
    if (shadowOverrides().motionBlur >= 0) q.motionBlur = shadowOverrides().motionBlur != 0;
    if (shadowOverrides().reliefSteps >= 0) q.reliefSteps = static_cast<uint32_t>(shadowOverrides().reliefSteps);
    if (shadowOverrides().reliefSilhouettes >= 0) q.reliefSilhouettes = shadowOverrides().reliefSilhouettes != 0;
    if (shadowOverrides().reliefShadows >= 0) q.reliefShadows = shadowOverrides().reliefShadows != 0;
    if (shadowOverrides().ssgiQuality >= 0) q.ssgiQuality = std::min<uint32_t>(static_cast<uint32_t>(shadowOverrides().ssgiQuality), 4);
    if (shadowOverrides().ssrQuality >= 0) {
        q.screenSpaceReflections = shadowOverrides().ssrQuality > 0;
        if (q.screenSpaceReflections) q.ssrQuality = std::min<uint32_t>(static_cast<uint32_t>(shadowOverrides().ssrQuality), 4);
    }
    if (shadowOverrides().liveLightQuality >= 0) q.liveLightQuality = std::min<uint32_t>(static_cast<uint32_t>(shadowOverrides().liveLightQuality), 3);
    if (shadowOverrides().surfaceCacheQuality >= 0) q.surfaceCacheQuality = std::min<uint32_t>(static_cast<uint32_t>(shadowOverrides().surfaceCacheQuality), kSurfaceCacheLevels);
    if (shadowOverrides().surfaceCachePatchPixels >= 0) q.surfaceCachePatchPixels = static_cast<uint32_t>(shadowOverrides().surfaceCachePatchPixels);
    if (shadowOverrides().surfaceCacheRays >= 0) q.surfaceCacheRays = static_cast<uint32_t>(shadowOverrides().surfaceCacheRays);
    if (shadowOverrides().surfaceCacheFrameRays >= 0) q.surfaceCacheFrameRays = static_cast<uint32_t>(shadowOverrides().surfaceCacheFrameRays);
    if (shadowOverrides().surfaceCacheFrames >= 0) q.surfaceCacheFrames = static_cast<uint32_t>(shadowOverrides().surfaceCacheFrames);
    if (shadowOverrides().surfaceCacheResolution >= 0) q.surfaceCacheResolution = static_cast<uint32_t>(shadowOverrides().surfaceCacheResolution);
    if (shadowOverrides().giMethod >= 0) q.giMethod = std::min<uint32_t>(static_cast<uint32_t>(shadowOverrides().giMethod), kGiMethods - 1);
    if (const int aa = shadowOverrides().antiAliasing; aa >= 0 && aa <= static_cast<int>(AntiAliasing::MSAA8)) q.antiAliasing = static_cast<AntiAliasing>(aa);
    const UpscalingOverrides& u = upscalingOverrides();
    if (u.upscaler) q.upscaler = *u.upscaler;
    if (u.quality >= 0 && u.quality <= static_cast<int>(UpscaleQuality::Custom)) q.upscaleQuality = static_cast<UpscaleQuality>(u.quality);
    if (u.sharpness >= 0.0f) q.upscaleSharpness = std::min(u.sharpness, 1.0f);
    if (u.generatedFrames >= 0) q.generatedFrames = static_cast<uint32_t>(u.generatedFrames);
    if (u.frameGenerator) q.frameGenerator = *u.frameGenerator;
    if (const int32_t memory = textureStreamingOverride().memoryMB; memory >= 0) q.textureMemoryMB = static_cast<uint32_t>(memory);
    applyQualityChoices(q);
    return q;
}

RenderPath withRenderPathOverride(RenderPath project) {
    const int path = shadowOverrides().renderPath;
    return path >= 0 && path <= static_cast<int>(RenderPath::Deferred) ? static_cast<RenderPath>(path) : project;
}

namespace {
std::atomic<uint32_t> g_renderPaths{0};
}
void setRenderPathsAvailable(uint32_t paths) { g_renderPaths.store(paths, std::memory_order_relaxed); }
uint32_t renderPathsAvailable() { return g_renderPaths.load(std::memory_order_relaxed); }

ShadowSettings withShadowOverrides(const ShadowSettings& project) {
    ShadowSettings s = project;
    const ShadowOverrides& o = shadowOverrides();
    if (o.contactShadows >= 0) s.contact.enabled = o.contactShadows != 0;
    if (o.cascadeUpdate >= 0) s.cascadeUpdate = o.cascadeUpdate == 1 ? CascadeUpdate::Staggered : CascadeUpdate::EveryFrame;
    if (o.fitToDepth >= 0) s.fitToDepth = o.fitToDepth != 0;
    if (o.sunDirectionStep >= 0.0f) s.sunDirectionStep = o.sunDirectionStep;
    return s;
}

json QualityLevel::write() const {
    return {{"name", name},
            {"postProcessing", postProcessing},
            {"highQualityBloom", highQualityBloom},
            {"lutSize", lutSize},
            {"antiAliasing", kAntiAliasingNames[static_cast<size_t>(antiAliasing)]},
            {"renderScale", renderScale},
            {"taaSharpness", taaSharpness},
            {"upscaler", upscaler},
            {"upscaleQuality", upscaleQualityName(upscaleQuality)},
            {"upscaleSharpness", upscaleSharpness},
            {"generatedFrames", generatedFrames},
            {"frameGenerator", frameGenerator},
            {"volumetricFog", volumetricFog},
            {"fogTileSize", fogTileSize},
            {"fogSlices", fogSlices},
            {"cloudsQuality", cloudsQuality},
            {"waterQuality", waterQuality},
            {"ambientOcclusion", ambientOcclusion},
            {"screenSpaceReflections", screenSpaceReflections},
            {"ssrQuality", ssrQuality},
            {"depthOfField", depthOfField},
            {"motionBlur", motionBlur},
            {"skyUpdateFrames", skyUpdateFrames},
            {"contactShadowSteps", contactShadowSteps},
            {"ssgiQuality", ssgiQuality},
            {"liveLightQuality", liveLightQuality},
            {"surfaceCacheLevel", surfaceCacheQuality},
            {"surfaceCachePatchPixels", surfaceCachePatchPixels},
            {"surfaceCacheRays", surfaceCacheRays},
            {"surfaceCacheFrameRays", surfaceCacheFrameRays},
            {"surfaceCacheFrames", surfaceCacheFrames},
            {"surfaceCacheResolution", surfaceCacheResolution},
            {"giMethod", kGiMethodNames[std::min(giMethod, kGiMethods - 1)]},
            {"liveLightPlaces", liveLightPlaces},
            {"liveLightUpdates", liveLightUpdates},
            {"liveLightCharacters", liveLightCharacters},
            {"liveLightGroupTriangles", liveLightGroupTriangles},
            {"reflectionProbeResolution", reflectionProbeResolution},
            {"reflectionProbeFaces", reflectionProbeFaces},
            {"refractionLayers", refractionLayers},
            {"reliefSteps", reliefSteps},
            {"reliefSilhouettes", reliefSilhouettes},
            {"reliefShadows", reliefShadows},
            {"maxDecals", maxDecals},
            {"decalResolution", decalResolution},
            {"lodPixelError", lodPixelError},
            {"textureMemoryMB", textureMemoryMB},
            {"vfxSpawnScale", vfxSpawnScale},
            {"vfxDistanceScale", vfxDistanceScale},
            {"vfxParticleBudget", vfxParticleBudget},
            {"vfxMaxLights", vfxMaxLights}};
}

void QualityLevel::read(const json& j) {
    if (!j.is_object()) return;
    jsonRead(j, "name", name);
    jsonRead(j, "postProcessing", postProcessing);
    jsonRead(j, "highQualityBloom", highQualityBloom);
    jsonRead(j, "lutSize", lutSize);
    std::string aa = kAntiAliasingNames[static_cast<size_t>(antiAliasing)];
    jsonRead(j, "antiAliasing", aa);
    for (size_t i = 0; i < std::size(kAntiAliasingNames); ++i)
        if (aa == kAntiAliasingNames[i]) antiAliasing = static_cast<AntiAliasing>(i);
    jsonRead(j, "renderScale", renderScale);
    jsonRead(j, "taaSharpness", taaSharpness);
    jsonRead(j, "upscaler", upscaler);
    std::string upscale = upscaleQualityName(upscaleQuality);
    jsonRead(j, "upscaleQuality", upscale);
    for (size_t i = 0; i < std::size(kUpscaleQualityNames); ++i)
        if (upscale == kUpscaleQualityNames[i]) upscaleQuality = static_cast<UpscaleQuality>(i);
    jsonRead(j, "upscaleSharpness", upscaleSharpness);
    jsonRead(j, "generatedFrames", generatedFrames);
    jsonRead(j, "frameGenerator", frameGenerator);
    jsonRead(j, "volumetricFog", volumetricFog);
    jsonRead(j, "fogTileSize", fogTileSize);
    jsonRead(j, "fogSlices", fogSlices);
    jsonRead(j, "cloudsQuality", cloudsQuality);
    jsonRead(j, "waterQuality", waterQuality);
    jsonRead(j, "ambientOcclusion", ambientOcclusion);
    jsonRead(j, "screenSpaceReflections", screenSpaceReflections);
    jsonRead(j, "ssrQuality", ssrQuality);
    jsonRead(j, "depthOfField", depthOfField);
    jsonRead(j, "motionBlur", motionBlur);
    jsonRead(j, "skyUpdateFrames", skyUpdateFrames);
    jsonRead(j, "contactShadowSteps", contactShadowSteps);
    jsonRead(j, "ssgiQuality", ssgiQuality);
    jsonRead(j, "liveLightQuality", liveLightQuality);
    jsonRead(j, "surfaceCacheLevel", surfaceCacheQuality);
    surfaceCacheQuality = std::min(surfaceCacheQuality, kSurfaceCacheLevels);
    jsonRead(j, "surfaceCachePatchPixels", surfaceCachePatchPixels);
    jsonRead(j, "surfaceCacheRays", surfaceCacheRays);
    jsonRead(j, "surfaceCacheFrameRays", surfaceCacheFrameRays);
    jsonRead(j, "surfaceCacheFrames", surfaceCacheFrames);
    jsonRead(j, "surfaceCacheResolution", surfaceCacheResolution);
    // Up to 0.10 there were four levels, all of them finer: a project keeps the look it was saved with.
    if (uint32_t before = 0; !j.contains("surfaceCacheLevel") && j.contains("surfaceCacheQuality")) {
        jsonRead(j, "surfaceCacheQuality", before);
        static constexpr uint32_t kNow[] = {0, 3, 4, 5, 5};
        surfaceCacheQuality = kNow[std::min(before, 4u)];
        if (before == 3) {  // (the one between High and Very high)
            if (!surfaceCachePatchPixels) surfaceCachePatchPixels = 24;
            if (!surfaceCacheRays) surfaceCacheRays = 16;
            if (!surfaceCacheFrameRays) surfaceCacheFrameRays = 96000;
        }
    }
    std::string gi = kGiMethodNames[std::min(giMethod, kGiMethods - 1)];
    jsonRead(j, "giMethod", gi);
    for (uint32_t i = 0; i < kGiMethods; ++i)
        if (gi == kGiMethodNames[i]) giMethod = i;
    jsonRead(j, "liveLightPlaces", liveLightPlaces);
    jsonRead(j, "liveLightUpdates", liveLightUpdates);
    jsonRead(j, "liveLightCharacters", liveLightCharacters);
    jsonRead(j, "liveLightGroupTriangles", liveLightGroupTriangles);
    jsonRead(j, "reflectionProbeResolution", reflectionProbeResolution);
    jsonRead(j, "reflectionProbeFaces", reflectionProbeFaces);
    jsonRead(j, "refractionLayers", refractionLayers);
    jsonRead(j, "reliefSteps", reliefSteps);
    jsonRead(j, "reliefSilhouettes", reliefSilhouettes);
    jsonRead(j, "reliefShadows", reliefShadows);
    jsonRead(j, "maxDecals", maxDecals);
    jsonRead(j, "decalResolution", decalResolution);
    jsonRead(j, "lodPixelError", lodPixelError);
    jsonRead(j, "textureMemoryMB", textureMemoryMB);
    jsonRead(j, "vfxSpawnScale", vfxSpawnScale);
    jsonRead(j, "vfxDistanceScale", vfxDistanceScale);
    jsonRead(j, "vfxParticleBudget", vfxParticleBudget);
    jsonRead(j, "vfxMaxLights", vfxMaxLights);
    limit();
}

// What the renderer can take, for values from a file and those a game sets.
void QualityLevel::limit() {
    upscaleSharpness = std::clamp(upscaleSharpness, 0.0f, 1.0f);
    ssrQuality = std::min<uint32_t>(ssrQuality, 4);
    ssgiQuality = std::min<uint32_t>(ssgiQuality, 4);
    liveLightQuality = std::min<uint32_t>(liveLightQuality, 3);
    liveLightPlaces = std::bit_ceil(std::clamp<uint32_t>(liveLightPlaces, 1u << 10, 1u << 26));  // (what buffers can hold)
    liveLightUpdates = std::max<uint32_t>(liveLightUpdates, 64);
    if (reflectionProbeResolution > 0) reflectionProbeResolution = std::bit_floor(std::clamp<uint32_t>(reflectionProbeResolution, 16, 8192));
    decalResolution = std::bit_floor(std::clamp<uint32_t>(decalResolution, 16, 8192));
    lodPixelError = std::max(lodPixelError, 0.0f);
    surfaceCacheQuality = std::min(surfaceCacheQuality, kSurfaceCacheLevels);
    giMethod = std::min(giMethod, kGiMethods - 1);
    vfxSpawnScale = std::max(vfxSpawnScale, 0.0f);
    vfxDistanceScale = std::max(vfxDistanceScale, 0.01f);
    lutSize = lutSize <= 16 ? 16 : lutSize <= 32 ? 32 : 64;
    renderScale = std::max(renderScale, 0.1f);  // above 1: supersampling
    taaSharpness = std::clamp(taaSharpness, 0.0f, 1.0f);
    fogTileSize = fogTileSize <= 8 ? 8 : 16;
    fogSlices = std::clamp<uint32_t>(fogSlices, 16, 2048);  // the size of a 3D texture
    cloudsQuality = std::min<uint32_t>(cloudsQuality, 3);
    waterQuality = std::min<uint32_t>(waterQuality, 3);
    skyUpdateFrames = std::max<uint32_t>(skyUpdateFrames, 1);
}

std::vector<QualityLevel> RenderingSettings::defaultQualityLevels() {
    QualityLevel low;
    low.name = "Low";
    low.highQualityBloom = false;
    low.lutSize = 16;
    low.antiAliasing = AntiAliasing::FXAA;
    low.volumetricFog = false;
    low.fogTileSize = 16;
    low.fogSlices = 32;
    low.cloudsQuality = 0;
    low.waterQuality = 0;
    low.ambientOcclusion = false;
    low.screenSpaceReflections = false;
    low.depthOfField = false;
    low.motionBlur = false;
    low.skyUpdateFrames = 8;
    low.contactShadowSteps = 6;
    low.ssrQuality = 1;
    low.ssgiQuality = 1;
    low.liveLightQuality = 0;
    low.surfaceCacheQuality = 1;
    low.liveLightPlaces = 1u << 17;
    low.liveLightUpdates = 8u << 10;
    low.liveLightCharacters = 8;
    low.reflectionProbeResolution = 64;
    low.refractionLayers = 1;
    low.reliefSteps = 8;
    low.reliefSilhouettes = false;
    low.reliefShadows = false;
    low.maxDecals = 128;
    low.decalResolution = 256;
    low.lodPixelError = 2.0f;
    low.textureMemoryMB = 512;
    low.vfxSpawnScale = 0.5f;
    low.vfxDistanceScale = 0.6f;
    low.vfxParticleBudget = 512u << 10;
    QualityLevel medium;
    medium.name = "Medium";
    medium.highQualityBloom = false;
    medium.antiAliasing = AntiAliasing::SMAA;
    medium.fogTileSize = 16;
    medium.fogSlices = 48;
    medium.cloudsQuality = 1;
    medium.waterQuality = 1;
    medium.screenSpaceReflections = false;
    medium.skyUpdateFrames = 6;
    medium.contactShadowSteps = 8;
    medium.ssrQuality = 2;
    medium.ssgiQuality = 2;
    medium.liveLightQuality = 1;
    medium.surfaceCacheQuality = 2;
    medium.liveLightUpdates = 8u << 10;
    medium.liveLightCharacters = 16;
    medium.reliefSteps = 16;
    medium.reliefSilhouettes = false;
    medium.maxDecals = 256;
    medium.lodPixelError = 1.5f;
    medium.textureMemoryMB = 1024;
    medium.vfxSpawnScale = 0.75f;
    medium.vfxDistanceScale = 0.8f;
    medium.vfxParticleBudget = 1u << 20;
    QualityLevel high;
    high.name = "High";
    QualityLevel ultra;
    ultra.name = "Ultra";
    ultra.lutSize = 64;
    ultra.fogSlices = 128;
    ultra.cloudsQuality = 3;
    ultra.waterQuality = 3;
    ultra.ssrQuality = 4;
    ultra.ssgiQuality = 4;
    ultra.skyUpdateFrames = 2;
    ultra.contactShadowSteps = 16;
    ultra.lodPixelError = 0.5f;
    ultra.liveLightQuality = 3;
    ultra.liveLightPlaces = 1u << 19;
    ultra.liveLightUpdates = 32u << 10;
    ultra.liveLightCharacters = 64;
    ultra.reflectionProbeResolution = 256;
    ultra.reflectionProbeFaces = 2;
    ultra.refractionLayers = 4;
    ultra.reliefSteps = 64;
    ultra.maxDecals = 2048;
    ultra.decalResolution = 1024;
    ultra.textureMemoryMB = 4096;
    ultra.vfxDistanceScale = 1.5f;
    ultra.vfxParticleBudget = 4u << 20;
    return {low, medium, high, ultra};
}

const QualityLevel& RenderingSettings::quality(uint32_t index) const {
    static const QualityLevel fallback;
    if (qualityLevels.empty()) return fallback;
    return qualityLevels[std::min<size_t>(index, qualityLevels.size() - 1)];
}

namespace {
json featuresJson(const std::vector<RendererFeatureEntry>& features) {
    json list = json::array();
    for (const RendererFeatureEntry& e : features)
        list.push_back({{"type", e.type}, {"name", e.name}, {"enabled", e.enabled}, {"injection", e.injection}, {"settings", e.settings}});
    return list;
}
}  // namespace

namespace {
std::atomic<const ShaderWarmupBridge*> g_warmupBridge{nullptr};
}
void setShaderWarmupBridge(const ShaderWarmupBridge* bridge) { g_warmupBridge.store(bridge); }
const ShaderWarmupBridge* shaderWarmupBridge() { return g_warmupBridge.load(); }

namespace {
std::atomic<const DisplayBridge*> g_displayBridge{nullptr};
}
void setDisplayBridge(const DisplayBridge* bridge) { g_displayBridge.store(bridge); }
const DisplayBridge* displayBridge() { return g_displayBridge.load(); }

bool parseResolution(std::string_view text, int32_t& width, int32_t& height) {
    auto number = [&](size_t& i, int32_t& out) {
        while (i < text.size() && text[i] == ' ') ++i;
        const size_t start = i;
        int64_t v = 0;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9' && i - start < 6) v = v * 10 + (text[i++] - '0');
        out = static_cast<int32_t>(v);
        while (i < text.size() && text[i] == ' ') ++i;
        return i > start;
    };
    size_t i = 0;
    int32_t w = 0, h = 0;
    if (!number(i, w) || i >= text.size() || (text[i] != 'x' && text[i] != 'X')) return false;
    ++i;
    if (!number(i, h) || i != text.size()) return false;
    if (w < 320 || h < 200 || w > 16384 || h > 16384) return false;
    width = w;
    height = h;
    return true;
}

bool readDisplayPrefs(const nlohmann::json& prefs, DisplayPrefs& out) {
    out = DisplayPrefs{};
    if (!prefs.is_object()) return false;
    bool any = false;
    if (auto it = prefs.find(kDisplayModePrefsKey); it != prefs.end() && it->is_string()) {
        const std::string& m = it->get_ref<const std::string&>();
        out.mode = m == "windowed" ? 0 : m == "borderless" ? 1 : m == "fullscreen" ? 2 : -1;
        any |= out.mode >= 0;
    }
    if (auto it = prefs.find(kDisplayResolutionPrefsKey); it != prefs.end() && it->is_string()) {
        if (parseResolution(it->get_ref<const std::string&>(), out.width, out.height)) any = true;
        else out.width = out.height = 0;
    }
    if (auto it = prefs.find(kDisplayVsyncPrefsKey); it != prefs.end() && it->is_boolean()) {
        out.vsync = it->get<bool>() ? 1 : 0;
        any = true;
    }
    if (auto it = prefs.find(kDisplayFrameRateLimitPrefsKey); it != prefs.end() && it->is_number_integer()) {
        if (const int64_t fps = it->get<int64_t>(); fps >= 0) {
            out.frameRateLimit = static_cast<int32_t>(std::min<int64_t>(fps, INT32_MAX));
            any = true;
        }
    }
    if (auto it = prefs.find(kDisplayHdrPrefsKey); it != prefs.end() && it->is_boolean()) {
        out.hdr = it->get<bool>() ? 1 : 0;
        any = true;
    }
    const std::pair<const char*, float*> nits[] = {
        {kDisplayHdrPaperWhitePrefsKey, &out.hdrPaperWhite}, {kDisplayHdrPeakPrefsKey, &out.hdrPeak}, {kDisplayHdrUiPrefsKey, &out.hdrUi}};
    for (const auto& [key, value] : nits)
        if (auto it = prefs.find(key); it != prefs.end() && it->is_number())
            if (const float n = it->get<float>(); std::isfinite(n) && n >= 0.0f) {
                *value = n;
                any = true;
            }
    return any;
}

namespace {
std::atomic<int32_t> g_frameRateLimit{0};
}
void setFrameRateLimit(int32_t fps) { g_frameRateLimit.store(std::max(fps, 0), std::memory_order_relaxed); }
int32_t frameRateLimit() { return g_frameRateLimit.load(std::memory_order_relaxed); }

int32_t registerShaderWarmupEvent(World& world) {
    return world.events().registerType<ShaderWarmupCompleted>(kShaderWarmupCompletedName, {
                                                                                         ME_FIELD(ShaderWarmupCompleted, pipelines, UInt, None),
                                                                                         ME_FIELD(ShaderWarmupCompleted, seconds, Float, None),
                                                                                         ME_FIELD(ShaderWarmupCompleted, firstLaunch, UInt, None),
                                                                                         ME_FIELD(ShaderWarmupCompleted, cancelled, UInt, None),
                                                                                     });
}

const char* missingPipelinePolicyName(MissingPipelinePolicy policy) { return policy == MissingPipelinePolicy::SkipUntilReady ? "skip" : "wait"; }

json ShaderWarmupSettings::write() const {
    return {{"firstLaunch", firstLaunch},
            {"onMapLoad", onMapLoad},
            {"background", background},
            {"missingPipeline", missingPipelinePolicyName(missingPipeline)},
            {"recordKeys", recordKeys},
            {"alwaysWarm", alwaysWarm},
            {"threads", threads},
            {"cacheLimitMB", cacheLimitMB},
            {"builtInScreen", builtInScreen}};
}
void ShaderWarmupSettings::read(const json& j) {
    if (!j.is_object()) return;
    jsonRead(j, "firstLaunch", firstLaunch);
    jsonRead(j, "onMapLoad", onMapLoad);
    jsonRead(j, "background", background);
    std::string policy;
    jsonRead(j, "missingPipeline", policy);
    missingPipeline = policy == "skip" ? MissingPipelinePolicy::SkipUntilReady : MissingPipelinePolicy::Wait;
    jsonRead(j, "recordKeys", recordKeys);
    alwaysWarm.clear();
    if (j.contains("alwaysWarm") && j["alwaysWarm"].is_array())
        for (const json& e : j["alwaysWarm"])
            if (e.is_string() && !e.get<std::string>().empty()) alwaysWarm.push_back(e.get<std::string>());
    jsonRead(j, "threads", threads);
    jsonRead(j, "cacheLimitMB", cacheLimitMB);
    jsonRead(j, "builtInScreen", builtInScreen);
    cacheLimitMB = std::max<uint32_t>(cacheLimitMB, 16);
}

json RenderingSettings::write() const {
    const RenderingSettings& s = *this;
    return {{"renderPath", renderPathName(s.renderPath)},
            {"maxLights", s.maxLights},
            {"lightAssignment", gpuWorkName(s.lightAssignment)},
            {"gpuCulling", gpuWorkName(s.gpuCulling)},
            {"occlusionCulling", gpuWorkName(s.occlusionCulling)},
            {"depthPrepass", gpuWorkName(s.depthPrepass)},
            {"meshArenaMB", s.meshArenaMB},
            {"meshMemoryMB", s.meshMemoryMB},
            {"textureStreaming", s.textureStreaming},
            {"textureUploadMB", s.textureUploadMB},
            {"maxPlacedDecals", s.maxPlacedDecals},
            {"materialBatching", s.materialBatching},
            {"shadows", s.shadows.write()},
            {"features", featuresJson(s.features)},
            {"defaultVolumeProfile", s.defaultVolumeProfile ? AssetDatabase::idToString(s.defaultVolumeProfile) : std::string()},
            {"qualityLevels", [&] {
                 json list = json::array();
                 for (const QualityLevel& q : s.qualityLevels) list.push_back(q.write());
                 return list;
             }()},
            {"defaultQuality", s.defaultQuality},
            {"graphicsApi", graphicsApiName(s.graphicsApi)},
            {"fullTier", s.fullTier},
            {"shaderWarmup", s.shaderWarmup.write()}};
}
void RenderingSettings::read(const json& j) {
    RenderingSettings& s = *this;
    jsonRead(j, "maxLights", s.maxLights);
    std::string gpuWork;
    jsonRead(j, "lightAssignment", gpuWork);
    if (!gpuWorkFromName(gpuWork, s.lightAssignment)) s.lightAssignment = GpuWork::Auto;
    gpuWork.clear();
    jsonRead(j, "gpuCulling", gpuWork);
    if (!gpuWorkFromName(gpuWork, s.gpuCulling)) s.gpuCulling = GpuWork::Auto;
    gpuWork.clear();
    jsonRead(j, "occlusionCulling", gpuWork);
    if (!gpuWorkFromName(gpuWork, s.occlusionCulling)) s.occlusionCulling = GpuWork::Auto;
    gpuWork.clear();
    jsonRead(j, "depthPrepass", gpuWork);
    if (!gpuWorkFromName(gpuWork, s.depthPrepass)) s.depthPrepass = GpuWork::Auto;
    jsonRead(j, "meshArenaMB", s.meshArenaMB);
    jsonRead(j, "meshMemoryMB", s.meshMemoryMB);
    jsonRead(j, "textureStreaming", s.textureStreaming);
    jsonRead(j, "textureUploadMB", s.textureUploadMB);
    s.textureUploadMB = std::max<uint32_t>(s.textureUploadMB, 1);
    jsonRead(j, "maxPlacedDecals", s.maxPlacedDecals);
    jsonRead(j, "materialBatching", s.materialBatching);
    if (j.is_object() && j.contains("shadows")) s.shadows.read(j["shadows"]);
    s.features.clear();
    if (j.is_object() && j.contains("features") && j["features"].is_array())
        for (const json& f : j["features"]) {
            if (!f.is_object()) continue;
            RendererFeatureEntry e;
            jsonRead(f, "type", e.type);
            jsonRead(f, "name", e.name);
            jsonRead(f, "enabled", e.enabled);
            jsonRead(f, "injection", e.injection);
            if (f.contains("settings") && f["settings"].is_object()) e.settings = f["settings"];
            if (!e.type.empty()) s.features.push_back(std::move(e));
        }
    std::string profile;
    jsonRead(j, "defaultVolumeProfile", profile);
    s.defaultVolumeProfile = AssetDatabase::idFromString(profile);
    if (j.is_object() && j.contains("qualityLevels") && j["qualityLevels"].is_array() && !j["qualityLevels"].empty()) {
        s.qualityLevels.clear();
        for (const json& q : j["qualityLevels"]) {
            QualityLevel level;
            level.read(q);
            s.qualityLevels.push_back(std::move(level));
        }
    }
    jsonRead(j, "defaultQuality", s.defaultQuality);
    std::string api;
    jsonRead(j, "graphicsApi", api);
    if (!graphicsApiFromName(api, s.graphicsApi)) s.graphicsApi = GraphicsApi::Auto;
    jsonRead(j, "fullTier", s.fullTier);
    s.shaderWarmup = ShaderWarmupSettings{};
    if (j.is_object() && j.contains("shaderWarmup")) s.shaderWarmup.read(j["shaderWarmup"]);
    if (s.qualityLevels.empty()) s.qualityLevels = defaultQualityLevels();
    s.defaultQuality = std::min<uint32_t>(s.defaultQuality, static_cast<uint32_t>(s.qualityLevels.size() - 1));
    s.maxLights = std::max<uint32_t>(s.maxLights, 1);
    std::string path;
    jsonRead(j, "renderPath", path);
    if (!renderPathFromName(path, s.renderPath)) s.renderPath = RenderPath::ClusteredForward;  // unknown names fall back to it
    // (field of view and background are per camera now: the Camera component)
}

}  // namespace me
