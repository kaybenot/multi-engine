// The C functions the package's C# assembly (MultiEngine.Rendering) calls with
// [DllImport("me.rendering")]: run-time changes of volume profiles, the quality level.
#include <algorithm>
#include <cstring>

#include "me/core/Export.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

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
// 3 sun direction step (degrees), 4 screen-space GI quality (0 off .. 3); value < 0 = the project's setting.
extern "C" ME_EXPORT float meRenderingGetShadowOverride(int32_t which) {
    const ShadowOverrides& o = shadowOverrides();
    switch (which) {
        case 0: return static_cast<float>(o.contactShadows);
        case 1: return static_cast<float>(o.cascadeUpdate);
        case 2: return static_cast<float>(o.fitToDepth);
        case 3: return o.sunDirectionStep;
        case 4: return static_cast<float>(o.ssgiQuality);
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
        default: break;
    }
}

// The graphics device (GraphicsInfo): backend 0 none / 1 Vulkan / 2 WebGPU, tier 0 Full / 1 Compat.
extern "C" ME_EXPORT int32_t meRenderingGraphicsBackend() { return static_cast<int32_t>(graphicsInfo().backend); }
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
