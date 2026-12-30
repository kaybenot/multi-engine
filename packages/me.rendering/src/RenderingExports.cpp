// The C functions the package's C# assembly (MultiEngine.Rendering) calls with
// [DllImport("me.rendering")]: run-time changes of volume profiles, the quality level.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/Export.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/Environment.h"
#include "me/rendering/PlacedDecals.h"
#include "me/rendering/QualityOptions.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rendering/TextureStreaming.h"
#include "me/runtime/WorldHost.h"

using namespace me;

// parameter: "effect.parameter"; values4: floats (numbers, colors, vectors), integer: switches and
// enums, asset: textures (whichever the parameter's kind uses). 1 = done.
extern "C" ME_EXPORT int32_t meVolumeProfileSet(uint64_t profile, const char* parameter, const float* values4, int32_t integer, uint64_t asset) {
    if (!parameter || !values4) return 0;
    const int index = findEnvironmentParam(parameter);
    if (index < 0) return 0;
    EnvValue v;
    std::memcpy(v.f.data(), values4, sizeof(float) * 4);
    v.i = integer;
    v.asset = asset;
    return VolumeProfileCache::instance().setRuntime(profile, index, v) ? 1 : 0;
}

extern "C" ME_EXPORT void meVolumeProfileClear(uint64_t profile) { VolumeProfileCache::instance().clearRuntime(profile); }

extern "C" ME_EXPORT int32_t meRenderingGetQuality() { return activeQualityLevel(); }
extern "C" ME_EXPORT void meRenderingSetQuality(int32_t level) { setActiveQualityLevel(level < 0 ? -1 : level); }

// The player's shadow overrides (ShadowOverrides): which 0 contact shadows, 1 cascade updates, 2 fit to depth,
// 3 sun direction step (degrees), 4 screen-space GI quality (0 off .. 3), 5 live light quality (0 off .. 3), 6 surface cache quality
// (0 off .. 5), 7 global illumination method (0 = the map's), 8 anti-aliasing, 9 render path, 10 ambient occlusion, 11 depth of field,
// 12 motion blur, 13 .. 17 the surface cache's patch pixels, rays, rays of a frame, resolution, updates, 18 screen-space reflections quality (0 off .. 4),
// 19 steps of reliefs, 20 their silhouettes, 21 their own shadows; value < 0 = the project's setting.
extern "C" ME_EXPORT float meRenderingGetShadowOverride(int32_t which) {
    const ShadowOverrides& o = shadowOverrides();
    switch (which) {
        case 0: return static_cast<float>(o.contactShadows);
        case 1: return static_cast<float>(o.cascadeUpdate);
        case 2: return static_cast<float>(o.fitToDepth);
        case 3: return o.sunDirectionStep;
        case 4: return static_cast<float>(o.ssgiQuality);
        case 5: return static_cast<float>(o.liveLightQuality);
        case 6: return static_cast<float>(o.surfaceCacheQuality);
        case 7: return static_cast<float>(o.giMethod);
        case 8: return static_cast<float>(o.antiAliasing);
        case 9: return static_cast<float>(o.renderPath);
        case 10: return static_cast<float>(o.ambientOcclusion);
        case 11: return static_cast<float>(o.depthOfField);
        case 12: return static_cast<float>(o.motionBlur);
        case 13: return static_cast<float>(o.surfaceCachePatchPixels);
        case 14: return static_cast<float>(o.surfaceCacheRays);
        case 15: return static_cast<float>(o.surfaceCacheFrameRays);
        case 16: return static_cast<float>(o.surfaceCacheResolution);
        case 17: return static_cast<float>(o.surfaceCacheFrames);
        case 18: return static_cast<float>(o.ssrQuality);
        case 19: return static_cast<float>(o.reliefSteps);
        case 20: return static_cast<float>(o.reliefSilhouettes);
        case 21: return static_cast<float>(o.reliefShadows);
        default: return -1.0f;
    }
}
extern "C" ME_EXPORT void meRenderingSetShadowOverride(int32_t which, float value) {
    ShadowOverrides& o = shadowOverrides();
    const int flag = value < 0.0f ? -1 : static_cast<int>(value + 0.5f);
    switch (which) {
        case 0: o.contactShadows = flag; break;
        case 1: o.cascadeUpdate = flag; break;
        case 2: o.fitToDepth = flag; break;
        case 3: o.sunDirectionStep = value < 0.0f ? -1.0f : value; break;
        case 4: o.ssgiQuality = flag; break;
        case 5: o.liveLightQuality = flag; break;
        case 6: o.surfaceCacheQuality = flag; break;
        case 7: o.giMethod = flag; break;
        case 8: o.antiAliasing = flag; break;
        case 9: o.renderPath = flag; break;
        case 10: o.ambientOcclusion = flag; break;
        case 11: o.depthOfField = flag; break;
        case 12: o.motionBlur = flag; break;
        case 13: o.surfaceCachePatchPixels = flag; break;
        case 14: o.surfaceCacheRays = flag; break;
        case 15: o.surfaceCacheFrameRays = flag; break;
        case 16: o.surfaceCacheResolution = flag; break;
        case 17: o.surfaceCacheFrames = flag; break;
        case 18: o.ssrQuality = flag; break;
        case 19: o.reliefSteps = flag; break;
        case 20: o.reliefSilhouettes = flag; break;
        case 21: o.reliefShadows = flag; break;
        default: break;
    }
}

namespace {
int32_t copyText(const std::string& text, char* out, int32_t size) {
    if (out && size > 0) {
        const size_t n = std::min(text.size(), static_cast<size_t>(size - 1));
        std::memcpy(out, text.data(), n);
        out[n] = '\0';
    }
    return static_cast<int32_t>(text.size());
}
const std::vector<UpscalingInfo::Entry>& upscalingEntries(int32_t generators) {
    return generators ? upscalingInfo().frameGenerators : upscalingInfo().upscalers;
}
}  // namespace

// The project's quality levels: how many there are, the one in use, the name of one.
extern "C" ME_EXPORT int32_t meRenderingQualityLevelCount() { return static_cast<int32_t>(projectQualityLevels().size()); }
extern "C" ME_EXPORT int32_t meRenderingCurrentQuality() { return static_cast<int32_t>(currentQualityLevel()); }
extern "C" ME_EXPORT int32_t meRenderingQualityLevelName(int32_t level, char* out, int32_t size) {
    const auto& levels = projectQualityLevels();
    return level >= 0 && level < static_cast<int32_t>(levels.size()) ? copyText(levels[static_cast<size_t>(level)].name, out, size) : 0;
}

// Values of a quality level by their name (QualityOption). 0: there is no such value or level.
// level < 0: the one in use with the player's choices; else what the project has for that level.
extern "C" ME_EXPORT int32_t meRenderingQualityValue(const char* name, int32_t level, float* out) {
    const QualityOption* option = name ? findQualityOption(name) : nullptr;
    const auto& levels = projectQualityLevels();
    if (!option || !out || level >= static_cast<int32_t>(levels.size())) return 0;
    *out = option->get(level < 0 ? withQualityOverrides(levels[currentQualityLevel()]) : levels[static_cast<size_t>(level)]);
    return 1;
}
// The player's choice of one: < 0 none. value null: back to the level's.
extern "C" ME_EXPORT float meRenderingQualityChoice(const char* name) {
    const QualityOption* option = name ? findQualityOption(name) : nullptr;
    return option ? qualityChoice(*option).value_or(-1.0f) : -1.0f;
}
extern "C" ME_EXPORT int32_t meRenderingSetQualityChoice(const char* name, const float* value) {
    const QualityOption* option = name ? findQualityOption(name) : nullptr;
    if (!option) return 0;
    setQualityChoice(*option, value ? std::optional<float>(*value) : std::nullopt);
    return 1;
}
extern "C" ME_EXPORT void meRenderingResetQualityChoices() { resetQualityChoices(); }

// The player's upscaling (UpscalingOverrides): which 0 quality, 1 sharpness, 2 generated frames; value < 0 = the quality level's.
extern "C" ME_EXPORT float meRenderingGetUpscaling(int32_t which) {
    const UpscalingOverrides& o = upscalingOverrides();
    return which == 0 ? static_cast<float>(o.quality) : which == 1 ? o.sharpness : which == 2 ? static_cast<float>(o.generatedFrames) : -1.0f;
}
extern "C" ME_EXPORT void meRenderingSetUpscaling(int32_t which, float value) {
    UpscalingOverrides& o = upscalingOverrides();
    const int whole = value < 0.0f ? -1 : static_cast<int>(value + 0.5f);
    if (which == 0) o.quality = whole;
    else if (which == 1) o.sharpness = value < 0.0f ? -1.0f : value;
    else if (which == 2) o.generatedFrames = whole;
}
// which: 0 the player's upscaler, 1 the player's frame generator (UTF-8, null = the quality level's; read: -1 = the level's),
// 2 the upscaler in use, 3 the frame generator in use, 4 why the frames asked for are not generated (only read).
extern "C" ME_EXPORT int32_t meRenderingGetUpscalingName(int32_t which, char* out, int32_t size) {
    const UpscalingOverrides& o = upscalingOverrides();
    if (which == 0) return o.upscaler ? copyText(*o.upscaler, out, size) : -1;
    if (which == 1) return o.frameGenerator ? copyText(*o.frameGenerator, out, size) : -1;
    if (which == 4) return copyText(frameGenerationProblem(), out, size);
    return copyText(which == 2 ? upscalingInfo().upscaler : upscalingInfo().frameGenerator, out, size);
}
extern "C" ME_EXPORT void meRenderingSetUpscalingName(int32_t which, const char* name) {
    std::optional<std::string>& target = which == 0 ? upscalingOverrides().upscaler : upscalingOverrides().frameGenerator;
    if (name) target = name;
    else target.reset();
}
// What can run here: generators 0 upscalers / 1 frame generators.
extern "C" ME_EXPORT int32_t meRenderingUpscalingCount(int32_t generators) { return static_cast<int32_t>(upscalingEntries(generators).size()); }
// text: 0 id, 1 name, 2 why it cannot run
extern "C" ME_EXPORT int32_t meRenderingUpscalingText(int32_t generators, int32_t index, int32_t text, char* out, int32_t size) {
    const auto& list = upscalingEntries(generators);
    if (index < 0 || static_cast<size_t>(index) >= list.size()) return 0;
    const UpscalingInfo::Entry& e = list[static_cast<size_t>(index)];
    return copyText(text == 0 ? e.id : text == 1 ? e.name : e.reason, out, size);
}
// -1 it cannot run, else the most frames it generates (upscalers: 0)
extern "C" ME_EXPORT int32_t meRenderingUpscalingState(int32_t generators, int32_t index) {
    const auto& list = upscalingEntries(generators);
    if (index < 0 || static_cast<size_t>(index) >= list.size() || !list[static_cast<size_t>(index)].available) return -1;
    return static_cast<int32_t>(list[static_cast<size_t>(index)].maxFrames);
}
extern "C" ME_EXPORT int32_t meRenderingGeneratedFrames() { return static_cast<int32_t>(upscalingInfo().generatedFrames); }

// The graphics device (GraphicsInfo): backend 0 none / 1 Vulkan / 2 WebGPU, tier 0 Full / 1 Compat.
extern "C" ME_EXPORT int32_t meRenderingGraphicsBackend() { return static_cast<int32_t>(graphicsInfo().backend); }
extern "C" ME_EXPORT int32_t meRenderingRayTracing() { return graphicsInfo().rayTracing ? 1 : 0; }
extern "C" ME_EXPORT int32_t meRenderingSurfaceCache() { return graphicsInfo().surfaceCache ? 1 : 0; }
extern "C" ME_EXPORT int32_t meRenderingRenderPaths() { return static_cast<int32_t>(renderPathsAvailable()); }
extern "C" ME_EXPORT int32_t meRenderingGraphicsTier() { return static_cast<int32_t>(graphicsInfo().tier); }
// which: 0 tier reason, 1 adapter, 2 API version, 3 backend reason. Copies at most size - 1 bytes (UTF-8) + 0;
// returns the full length.
extern "C" ME_EXPORT int32_t meRenderingGraphicsText(int32_t which, char* out, int32_t size) {
    const GraphicsInfo& g = graphicsInfo();
    const std::string& text = which == 0 ? g.tierReason : which == 1 ? g.adapter : which == 2 ? g.api : g.backendReason;
    if (out && size > 0) {
        const size_t n = std::min(text.size(), static_cast<size_t>(size - 1));
        std::memcpy(out, text.data(), n);
        out[n] = '\0';
    }
    return static_cast<int32_t>(text.size());
}

// 1 when this build can draw with the API (1 Vulkan: always in a client, 2 WebGPU: package me.graphics.webgpu).
extern "C" ME_EXPORT int32_t meRenderingGraphicsApiAvailable(int32_t api) {
    const GraphicsInfo& g = graphicsInfo();
    if (g.backend == GraphicsInfo::Backend::None) return 0;  // no window (the dedicated server)
    return api == 1 ? 1 : api == 2 ? (g.webgpuAvailable ? 1 : 0) : 0;
}

// out: GPU ms (-1: not measured), draw calls, triangles (as float)
extern "C" ME_EXPORT void meRenderingLastFrame(float* out3) {
    if (!out3) return;
    const FrameStats& s = lastFrameStats();
    out3[0] = s.gpuMs;
    out3[1] = static_cast<float>(s.drawCalls);
    out3[2] = static_cast<float>(s.triangles);
}

// Texture streaming: 0 active, 1 everything is sharp, 2 textures that get sharper, 3 bytes, 4 limit, 5 wanted bytes.
extern "C" ME_EXPORT int64_t meRenderingTextureStreaming(int32_t which) {
    const TextureStreamingInfo& i = textureStreamingInfo();
    switch (which) {
        case 0: return i.active ? 1 : 0;
        case 1: return i.sharp ? 1 : 0;
        case 2: return i.waiting;
        case 3: return static_cast<int64_t>(i.bytes);
        case 4: return static_cast<int64_t>(i.limit);
        case 5: return static_cast<int64_t>(i.wanted);
        default: return 0;
    }
}
// The player's texture memory in MB (0: no limit, -1: the quality level's).
extern "C" ME_EXPORT int32_t meRenderingGetTextureMemory() { return textureStreamingOverride().memoryMB; }
extern "C" ME_EXPORT void meRenderingSetTextureMemory(int32_t megabytes) { textureStreamingOverride().memoryMB = std::max(megabytes, -1); }

// The display settings (DisplayBridge): 0 without the game client's window (the editor, the server).
extern "C" ME_EXPORT int32_t meDisplayState(int32_t* out4) {
    const DisplayBridge* b = displayBridge();
    if (!b || !b->state || !out4) return 0;
    b->state(out4);
    return 1;
}
extern "C" ME_EXPORT int32_t meDisplayResolutions(int32_t* out, int32_t max) {
    const DisplayBridge* b = displayBridge();
    return b && b->resolutions ? b->resolutions(out, std::max(max, 0)) : 0;
}
extern "C" ME_EXPORT int32_t meDisplayApply(int32_t mode, int32_t width, int32_t height, int32_t vsync) {
    const DisplayBridge* b = displayBridge();
    if (!b || !b->apply || mode < 0 || mode > 2) return 0;
    return b->apply(mode, width, height, vsync ? 1 : 0);
}

// HDR output: out7 = available, active, paper white, peak, UI, the display's white, its peak (nits); the reason why it is
// not available as UTF-8 into `reason` (cut at `max`). Returns its length, -1 without a game window.
extern "C" ME_EXPORT int32_t meDisplayHdrStatus(float* out7, char* reason, int32_t max) {
    const DisplayBridge* b = displayBridge();
    if (!b || !b->hdrStatus || !out7) return -1;
    HdrStatus s;
    std::string why;
    b->hdrStatus(s, why);
    const float values[7] = {static_cast<float>(s.available), static_cast<float>(s.active), s.paperWhite, s.peak, s.ui, s.displayWhite, s.displayPeak};
    std::copy(std::begin(values), std::end(values), out7);
    const size_t n = reason && max > 0 ? std::min(why.size(), static_cast<size_t>(max)) : 0;
    std::copy_n(why.data(), n, reason);
    return static_cast<int32_t>(n);
}
// out4 = on (0 / 1), paper white, peak, UI (nits, 0 = follow the display)
extern "C" ME_EXPORT int32_t meDisplayHdrChoice(float* out4) {
    const DisplayBridge* b = displayBridge();
    if (!b || !b->hdrChoice || !out4) return 0;
    HdrChoice c;
    b->hdrChoice(c);
    out4[0] = static_cast<float>(c.enabled);
    out4[1] = c.paperWhite;
    out4[2] = c.peak;
    out4[3] = c.ui;
    return 1;
}
extern "C" ME_EXPORT int32_t meDisplaySetHdr(int32_t enabled, float paperWhite, float peak, float ui) {
    const DisplayBridge* b = displayBridge();
    if (!b || !b->setHdr) return 0;
    const auto nits = [](float v) { return std::isfinite(v) ? std::max(v, 0.0f) : 0.0f; };
    b->setHdr({enabled ? 1 : 0, nits(paperWhite), nits(peak), nits(ui)});
    return 1;
}
extern "C" ME_EXPORT void meDisplayHdrPattern(float x, float y, float width, float height) {
    if (const DisplayBridge* b = displayBridge(); b && b->hdrPattern) b->hdrPattern(x, y, std::max(width, 0.0f), std::max(height, 0.0f));
}

// The frame rate limit (0 = none): the game client's and the editor's play mode; a dedicated server ignores it.
extern "C" ME_EXPORT int32_t meFrameRateLimit() { return frameRateLimit(); }
extern "C" ME_EXPORT void meSetFrameRateLimit(int32_t fps) { setFrameRateLimit(fps); }

// The shader warm-up (ShaderWarmupBridge, docs/design/pipeline-cache.md): no-ops without a renderer.
extern "C" ME_EXPORT void meShaderWarmupStatus(ShaderWarmupStatus* out) {
    if (!out) return;
    *out = ShaderWarmupStatus{};
    if (const ShaderWarmupBridge* b = shaderWarmupBridge(); b && b->status) b->status(out);
}
extern "C" ME_EXPORT uint64_t meShaderWarmupBegin(uint32_t scope, const char* map) {
    const ShaderWarmupBridge* b = shaderWarmupBridge();
    return b && b->begin ? b->begin(scope, map ? map : "") : 0;
}
extern "C" ME_EXPORT float meShaderWarmupProgress(uint64_t id) {
    const ShaderWarmupBridge* b = shaderWarmupBridge();
    return b && b->progress && id ? b->progress(id) : 1.0f;
}
extern "C" ME_EXPORT void meShaderWarmupCancel(uint64_t id) {
    if (const ShaderWarmupBridge* b = shaderWarmupBridge(); b && b->cancel && id) b->cancel(id);
}
extern "C" ME_EXPORT int32_t meShaderWarmupPrewarm(uint64_t asset) {
    const ShaderWarmupBridge* b = shaderWarmupBridge();
    return b && b->prewarm ? b->prewarm(asset) : 0;
}
extern "C" ME_EXPORT void meShaderWarmupClearCache() {
    if (const ShaderWarmupBridge* b = shaderWarmupBridge(); b && b->clearCache) b->clearCache();
}
extern "C" ME_EXPORT int32_t meRenderingGetMissingPipelinePolicy() {
    const ShaderWarmupBridge* b = shaderWarmupBridge();
    return b && b->policy ? b->policy() : 0;
}
extern "C" ME_EXPORT void meRenderingSetMissingPipelinePolicy(int32_t policy) {
    if (const ShaderWarmupBridge* b = shaderWarmupBridge(); b && b->setPolicy) b->setPolicy(policy == 1 ? 1 : 0);
}

// ---- meshes made by game code (MultiEngine.RuntimeMeshes)

namespace {
// NativeMesh in RuntimeMeshes.cs.
struct RuntimeMeshInput {
    const float* positions;  // 3 per vertex
    const float* normals;    // null: worked out
    const float* uvs;        // 2 per vertex; null: 0
    const uint32_t* colors;  // null: white
    const uint32_t* indices;
    const SubMesh* parts;
    int32_t vertexCount, indexCount, partCount;
    int32_t use;  // bits: 1 drawn, 2 collides, 4 simplified for the distance
};
}  // namespace

extern "C" ME_EXPORT uint64_t meRuntimeMeshId(const char* name, int32_t length) {
    return name && length > 0 ? RuntimeMeshes::idOf({name, static_cast<size_t>(length)}) : 0;
}
extern "C" ME_EXPORT uint64_t meRuntimeMeshOwner() { return RuntimeMeshes::newOwner(); }

// The mesh's id; 0 with a text (UTF-8, cut to size - 1 bytes) when it is no usable mesh.
extern "C" ME_EXPORT uint64_t meRuntimeMeshSet(uint64_t owner, const char* name, int32_t length, const RuntimeMeshInput* in, char* error, int32_t errorSize) {
    std::string problem;
    uint64_t id = 0;
    if (!name || length <= 0 || !in) {
        problem = "no name or no mesh";
    } else {
        MeshData mesh;
        mesh.vertices.resize(static_cast<size_t>(std::max(in->vertexCount, 0)));
        for (size_t i = 0; i < mesh.vertices.size(); ++i) {
            MeshVertex& v = mesh.vertices[i];
            std::memcpy(v.position, in->positions + 3 * i, sizeof(v.position));
            if (in->normals) std::memcpy(v.normal, in->normals + 3 * i, sizeof(v.normal));
            v.color = in->colors ? in->colors[i] : 0xFFFFFFFFu;
            if (in->uvs) std::memcpy(v.uv, in->uvs + 2 * i, sizeof(v.uv));
        }
        if (in->indexCount > 0) mesh.indices.assign(in->indices, in->indices + in->indexCount);
        if (in->partCount > 0) mesh.submeshes.assign(in->parts, in->parts + in->partCount);
        computeBounds(mesh);
        if (!in->normals) computeNormals(mesh);
        id = setRuntimeMesh(owner, {name, static_cast<size_t>(length)}, mesh, (in->use & 1) != 0, (in->use & 2) != 0, &problem, (in->use & 4) != 0);
    }
    if (id == 0 && error && errorSize > 0) {
        const size_t n = std::min(problem.size(), static_cast<size_t>(errorSize - 1));
        std::memcpy(error, problem.data(), n);
        error[n] = '\0';
    }
    return id;
}

extern "C" ME_EXPORT int32_t meRuntimeMeshRemove(uint64_t owner, uint64_t id) { return RuntimeMeshes::instance().remove(owner, id) ? 1 : 0; }
extern "C" ME_EXPORT void meRuntimeMeshRemoveAll(uint64_t owner) { RuntimeMeshes::instance().removeAll(owner); }
extern "C" ME_EXPORT int32_t meRuntimeMeshExists(uint64_t id) { return RuntimeMeshes::instance().contains(id) ? 1 : 0; }

// ---- decals placed by game code (MultiEngine.Decals): host is the WorldHost of the calling client

extern "C" ME_EXPORT uint64_t meDecalPlace(void* host, const Decal* decal, const float* position6, const float* rotation4, uint32_t attachedTo, float lifetime, float fadeOut) {
    if (!host || !decal || !position6 || !rotation4) return 0;
    PlacedDecal d;
    d.decal = *decal;
    d.position = worldPosition(position6);
    d.rotation = {rotation4[0], rotation4[1], rotation4[2], rotation4[3]};
    d.attachedTo = attachedTo;
    d.lifetime = lifetime;
    d.fadeOut = fadeOut;
    return PlacedDecals::instance().place(&worldHostOf(host)->hostWorld(), d);
}
extern "C" ME_EXPORT int32_t meDecalRemove(uint64_t id) { return PlacedDecals::instance().remove(id) ? 1 : 0; }
extern "C" ME_EXPORT void meDecalClear(void* host) {
    if (host) PlacedDecals::instance().clear(&worldHostOf(host)->hostWorld());
}
extern "C" ME_EXPORT int32_t meDecalCount(void* host) {
    return host ? static_cast<int32_t>(PlacedDecals::instance().count(&worldHostOf(host)->hostWorld())) : 0;
}

// ---- blend shapes (MultiEngine.BlendShapeWeights): host is the WorldHost of the calling client

namespace {
struct ShownShapes {
    const World* world = nullptr;
    std::shared_ptr<const BlendShapeSet> set;
    const BlendShapes* own = nullptr;
};
ShownShapes shapesOf(void* host, uint32_t entity) {
    ShownShapes s;
    if (!host) return s;
    const World& world = worldHostOf(host)->hostWorld();
    s.world = &world;
    if (const Model* model = world.get<Model>(entity)) s.set = blendShapesOf(model->mesh);
    s.own = world.get<BlendShapes>(entity);
    return s;
}
}  // namespace

extern "C" ME_EXPORT void meBlendShapeSet(void* host, uint32_t entity, uint32_t shape, float weight) {
    if (!host || !shape || !std::isfinite(weight)) return;
    const World& world = worldHostOf(host)->hostWorld();
    if (world.alive(entity)) BlendShapeWeights::instance().set(&world, entity, shape, weight);
}
// shape 0: all of them
extern "C" ME_EXPORT void meBlendShapeClear(void* host, uint32_t entity, uint32_t shape) {
    if (!host) return;
    const World* world = &worldHostOf(host)->hostWorld();
    if (shape) BlendShapeWeights::instance().clear(world, entity, shape);
    else BlendShapeWeights::instance().clearAll(world, entity);
}
// As it is drawn, whoever set it.
extern "C" ME_EXPORT float meBlendShapeGet(void* host, uint32_t entity, uint32_t shape) {
    const ShownShapes s = shapesOf(host, entity);
    if (s.set) return BlendShapeWeights::instance().weightOf(s.world, entity, *s.set, s.own, shape);
    float weight = 0.0f;  // (the mesh is still being loaded)
    if (s.world && !BlendShapeWeights::instance().get(s.world, entity, shape, weight) && s.own)
        if (const float* own = s.own->find(shape)) weight = *own;
    return weight;
}
// -1: the mesh is not loaded or has none
extern "C" ME_EXPORT int32_t meBlendShapeCount(void* host, uint32_t entity) {
    const ShownShapes s = shapesOf(host, entity);
    return s.set ? static_cast<int32_t>(s.set->names.size()) : -1;
}
extern "C" ME_EXPORT int32_t meBlendShapeName(void* host, uint32_t entity, int32_t index, char* out, int32_t size) {
    const ShownShapes s = shapesOf(host, entity);
    return s.set && index >= 0 && static_cast<size_t>(index) < s.set->names.size() ? copyText(s.set->names[static_cast<size_t>(index)], out, size) : 0;
}
