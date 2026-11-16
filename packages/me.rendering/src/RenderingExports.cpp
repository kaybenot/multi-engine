// The C functions the package's C# assembly (MultiEngine.Rendering) calls with
// [DllImport("me.rendering")]: run-time changes of volume profiles, the quality level.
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

// out: GPU ms (-1: not measured), draw calls, triangles (as float)
extern "C" ME_EXPORT void meRenderingLastFrame(float* out3) {
    if (!out3) return;
    const FrameStats& s = lastFrameStats();
    out3[0] = s.gpuMs;
    out3[1] = static_cast<float>(s.drawCalls);
    out3[2] = static_cast<float>(s.triangles);
}
