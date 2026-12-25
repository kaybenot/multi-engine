#pragma once
// A light the way shaders read it, for the light clusters and for renderer extensions that look at lights themselves.
#include "me/render/SceneTypes.h"

namespace me::render {

// MELight in me_lighting.slang (std430, 96 bytes).
struct GpuLight {
    float positionRange[4];
    float colorType[4];
    float directionCos[4];
    float params[4];
    float right[4];  // w = shadow strength
    float up[4];     // w = first shadow view + 1 (0 = no shadow), set by the shadow planner
};
static_assert(sizeof(GpuLight) == 96);
GpuLight packLight(const SceneLight& light);  // (its intensity as it is: shaderIntensity() makes it the shaders')
inline constexpr float kGpuLightProbe = 5.0f;  // colorType[3] of a reflection probe (ME_LIGHT_PROBE in me_lighting.slang), after the LightTypes
inline constexpr float kGpuLightDecal = 6.0f;  // of a decal (ME_LIGHT_DECAL)

// Lux and lumens to what a white surface shows (nits), times the exposure the picture is drawn with.
inline float shaderIntensity(const SceneLight& l, float preExposure) {
    constexpr float kPi = 3.14159265358979f;
    switch (l.type) {
        case LightType::Directional: return l.intensity / kPi * preExposure;
        case LightType::Rect:
        case LightType::Disc: return l.intensity / (kPi * kPi * (l.twoSided ? 2.0f : 1.0f)) * preExposure;
        default: return l.intensity / (4.0f * kPi * kPi) * preExposure;
    }
}

}  // namespace me::render
