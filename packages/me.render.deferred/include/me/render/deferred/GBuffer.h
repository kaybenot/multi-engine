#pragma once
// The G-buffer of the deferred lighting path, on the CPU: its targets' formats and the packing the shader library
// does (packages/me.render.universal/shaders/lib/me_gbuffer.slang: psGBuffer writes it, the lighting pass of
// shaders/deferred.slang reads it). The renderer never calls these: they mirror the shaders for tests and tools
// (what precision a surface keeps on its way through the G-buffer). Change both together.
//
//   target 0  RGBA8 unorm   rgb = base color, sRGB-encoded         a = occlusion
//   target 1  RGBA16 float  xy  = normal, octahedral in 0..1        z = smoothness, w = metallic
//   target 2  RGBA16 float  rgb = emission (linear, not exposed)    a = 1 + editor selection highlight; 0 = no surface
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "me/core/Math.h"
#include "me/rhi/Rhi.h"

namespace me::render::deferred {

inline constexpr std::array<rhi::Format, 3> kGBufferFormats = {rhi::Format::RGBA8Unorm, rhi::Format::RGBA16Float, rhi::Format::RGBA16Float};
/// The largest emission a half float keeps (ME_GBUFFER_MAX_EMISSION).
inline constexpr float kMaxEmission = 65000.0f;

/// Bytes per pixel of the G-buffer's color targets (the depth is the camera's own).
inline uint32_t gbufferBytesPerPixel() {
    uint32_t bytes = 0;
    for (rhi::Format f : kGBufferFormats) bytes += rhi::bytesPerPixel(f);
    return bytes;
}

/// What the lighting sees of a surface (MESurface + the editor's highlight).
struct GBufferSurface {
    Vec3 baseColor{0.5f, 0.5f, 0.5f};  // linear
    Vec3 normal{0.0f, 1.0f, 0.0f};     // world space, unit length
    float metallic = 0.0f;
    float smoothness = 0.5f;
    Vec3 emission{0.0f, 0.0f, 0.0f};   // linear
    float occlusion = 1.0f;
    float highlight = 0.0f;            // editor selection 0..1
};

/// The three targets' texels as the GPU stores them (quantized to the formats).
struct GBufferTexels {
    std::array<float, 4> target0{}, target1{}, target2{};
};

/// A float through a half float (round to nearest even), as an RGBA16 float target stores it.
inline float roundToHalf(float v) {
    if (std::isnan(v)) return v;
    const float a = std::fabs(v);
    if (a >= 65520.0f) return std::copysign(INFINITY, v);
    if (a < 6.103515625e-05f) {  // subnormal halves: steps of 2^-24
        const float step = 5.9604644775390625e-08f;
        return std::copysign(std::nearbyint(a / step) * step, v);
    }
    const int exponent = std::ilogb(a);
    const float step = std::ldexp(1.0f, exponent - 10);  // 10 mantissa bits
    return std::copysign(std::nearbyint(a / step) * step, v);
}

/// A 0..1 value through an 8-bit unorm channel.
inline float roundToUnorm8(float v) { return std::nearbyint(std::clamp(v, 0.0f, 1.0f) * 255.0f) / 255.0f; }

inline float saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }

/// Octahedral encoding of a unit vector into 0..1 (meOctEncode in shaders/lib/me_screen.slang).
inline std::array<float, 2> octEncode(Vec3 n) {
    const float sum = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    if (sum > 0.0f) n = n * (1.0f / sum);
    float ex = n.x, ey = n.y;
    if (n.z < 0.0f) {
        ex = (1.0f - std::fabs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f);
        ey = (1.0f - std::fabs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
    }
    return {ex * 0.5f + 0.5f, ey * 0.5f + 0.5f};
}
inline Vec3 octDecode(float x, float y) {
    x = x * 2.0f - 1.0f;
    y = y * 2.0f - 1.0f;
    Vec3 n{x, y, 1.0f - std::fabs(x) - std::fabs(y)};
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return normalize(n);
}

/// meEncodeGBuffer, then the targets' formats.
inline GBufferTexels encodeGBuffer(const GBufferSurface& s) {
    GBufferTexels t;
    const Vec3 c{saturate(s.baseColor.x), saturate(s.baseColor.y), saturate(s.baseColor.z)};
    t.target0 = {roundToUnorm8(linearToSrgb(c.x)), roundToUnorm8(linearToSrgb(c.y)), roundToUnorm8(linearToSrgb(c.z)), roundToUnorm8(saturate(s.occlusion))};
    const std::array<float, 2> n = octEncode(normalize(s.normal));
    t.target1 = {roundToHalf(n[0]), roundToHalf(n[1]), roundToHalf(saturate(s.smoothness)), roundToHalf(saturate(s.metallic))};
    auto emission = [](float e) { return roundToHalf(std::clamp(e, -kMaxEmission, kMaxEmission)); };
    t.target2 = {emission(s.emission.x), emission(s.emission.y), emission(s.emission.z), roundToHalf(1.0f + saturate(s.highlight))};
    return t;
}

/// The cleared targets: no surface (decodeGBuffer returns false).
inline GBufferTexels clearedGBuffer() { return GBufferTexels{}; }

/// meDecodeGBuffer: false where no surface was written.
inline bool decodeGBuffer(const GBufferTexels& t, GBufferSurface& s) {
    s.baseColor = {srgbToLinear(t.target0[0]), srgbToLinear(t.target0[1]), srgbToLinear(t.target0[2])};
    s.occlusion = t.target0[3];
    s.normal = octDecode(t.target1[0], t.target1[1]);
    s.smoothness = t.target1[2];
    s.metallic = t.target1[3];
    s.emission = {t.target2[0], t.target2[1], t.target2[2]};
    s.highlight = saturate(t.target2[3] - 1.0f);
    return t.target2[3] >= 0.5f;
}

}  // namespace me::render::deferred
