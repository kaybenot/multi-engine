#pragma once
// The G-buffer of the deferred lighting path, on the CPU: its targets' formats and the packing the shader library
// does (packages/me.render.universal/shaders/lib/me_gbuffer.slang: psGBuffer writes it, the lighting pass of
// shaders/deferred.slang reads it). The renderer never calls these: they mirror the shaders for tests and tools
// (what precision a surface keeps on its way through the G-buffer). Change both together.
//
//   target 0  RGBA8 unorm   rgb = base color, sRGB-encoded         a = occlusion
//   target 1  RGBA16 float  rgb = normal in 0..1                   a = 1 + smoothness (at least 1/1024: the prepass writes 1); 0 = no normal
//   target 2  RGBA16 float  rgb = emission (linear, not exposed)    a = 1 + metallic + 2 x highlight (0..15); 0 = no surface
// A surface in the shadow of its own relief: target 2's alpha is 64 or more, metallic, highlight and that shadow packed (packRelief).
// Leaves: target 2's alpha is that value below 0, its rgb what they let through instead of the emission. Leaves that glow
// have both in there, packed, below 0 too.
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
/// The steps of the editor's selection highlight (ME_GBUFFER_HIGHLIGHTS).
inline constexpr float kHighlightSteps = 15.0f;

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
    bool leaves = false;               // the material type Leaves
    Vec3 through{0.0f, 0.0f, 0.0f};    // leaves: translucency x its color
    float reliefSun = 1.0f;            // the main light that reaches it past its own relief 0..1 (leaves do not keep it)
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

/// meGBufferBits, meGBufferBitsOf: 15 bits in a half float below 0.
inline float packBits(uint32_t bits) { return -std::ldexp(static_cast<float>(1024u + (bits & 1023u)), static_cast<int>(bits >> 10u) - 24); }
inline uint32_t unpackBits(float packed) {
    const int exponent = std::ilogb(-packed);
    return static_cast<uint32_t>(exponent + 14) << 10u | (static_cast<uint32_t>(std::nearbyint(std::ldexp(-packed, 10 - exponent))) & 1023u);
}
/// meGBufferPackGlow, meGBufferUnpackGlow, one channel.
inline float packGlow(float emission, float through) {
    const auto e = static_cast<uint32_t>(std::nearbyint(std::clamp((std::log2(std::max(emission, 1e-8f)) + 16.0f) * (2046.0f / 32.0f) + 1.0f, 0.0f, 2047.0f)));
    return packBits(e | static_cast<uint32_t>(std::nearbyint(std::sqrt(saturate(through)) * 14.0f)) << 11u);
}
inline void unpackGlow(float packed, float& emission, float& through) {
    const uint32_t bits = unpackBits(packed), e = bits & 2047u;
    emission = e ? std::exp2((static_cast<float>(e) - 1.0f) * (32.0f / 2046.0f) - 16.0f) : 0.0f;
    through = static_cast<float>(bits >> 11u) / 14.0f;
    through *= through;
}

/// meGBufferPackRelief, meGBufferUnpackRelief: 13 bits in a half float from 64 on.
inline float packRelief(float metallic, float step, float sun) {
    const uint32_t bits = static_cast<uint32_t>(std::nearbyint(saturate(metallic) * 15.0f)) | static_cast<uint32_t>(step) << 4u |
                          static_cast<uint32_t>(std::nearbyint(saturate(sun) * 31.0f)) << 8u;
    return std::ldexp(static_cast<float>(1024u + (bits & 1023u)), static_cast<int>(bits >> 10u) - 4);
}
inline void unpackRelief(float packed, float& metallic, float& step, float& sun) {
    const int exponent = std::ilogb(packed);
    const uint32_t bits = static_cast<uint32_t>(exponent - 6) << 10u | (static_cast<uint32_t>(std::nearbyint(std::ldexp(packed, 10 - exponent))) & 1023u);
    metallic = static_cast<float>(bits & 15u) / 15.0f;
    step = static_cast<float>(bits >> 4u & 15u);
    sun = static_cast<float>(bits >> 8u) / 31.0f;
}

/// meEncodeGBuffer, then the targets' formats.
inline GBufferTexels encodeGBuffer(const GBufferSurface& s) {
    GBufferTexels t;
    const Vec3 c{saturate(s.baseColor.x), saturate(s.baseColor.y), saturate(s.baseColor.z)};
    t.target0 = {roundToUnorm8(linearToSrgb(c.x)), roundToUnorm8(linearToSrgb(c.y)), roundToUnorm8(linearToSrgb(c.z)), roundToUnorm8(saturate(s.occlusion))};
    const Vec3 n = normalize(s.normal);
    t.target1 = {roundToHalf(n.x * 0.5f + 0.5f), roundToHalf(n.y * 0.5f + 0.5f), roundToHalf(n.z * 0.5f + 0.5f), roundToHalf(1.0f + std::max(saturate(s.smoothness), 1.0f / 1024.0f))};
    auto emission = [](float e) { return roundToHalf(std::clamp(e, -kMaxEmission, kMaxEmission)); };
    t.target2 = {emission(s.emission.x), emission(s.emission.y), emission(s.emission.z),
                 roundToHalf(1.0f + saturate(s.metallic) + 2.0f * std::nearbyint(saturate(s.highlight) * kHighlightSteps))};
    if (!s.leaves && s.reliefSun < 0.98f) t.target2[3] = roundToHalf(packRelief(s.metallic, std::nearbyint(saturate(s.highlight) * kHighlightSteps), s.reliefSun));
    if (s.leaves) {
        const Vec3 in{std::max(s.through.x, 0.0f), std::max(s.through.y, 0.0f), std::max(s.through.z, 0.0f)};
        const bool glows = s.emission.x > 0.0f || s.emission.y > 0.0f || s.emission.z > 0.0f;
        auto channel = [&](float e, float t) { return roundToHalf(glows ? packGlow(e, t) : std::min(t, kMaxEmission)); };
        t.target2 = {channel(s.emission.x, in.x), channel(s.emission.y, in.y), channel(s.emission.z, in.z), -t.target2[3]};
    }
    return t;
}

/// The cleared targets: no surface (decodeGBuffer returns false).
inline GBufferTexels clearedGBuffer() { return GBufferTexels{}; }

/// meDecodeGBuffer, for either material type: false where no surface was written.
inline bool decodeGBuffer(const GBufferTexels& t, GBufferSurface& s) {
    s.baseColor = {srgbToLinear(t.target0[0]), srgbToLinear(t.target0[1]), srgbToLinear(t.target0[2])};
    s.occlusion = t.target0[3];
    s.normal = normalize(Vec3{t.target1[0] * 2.0f - 1.0f, t.target1[1] * 2.0f - 1.0f, t.target1[2] * 2.0f - 1.0f});
    s.smoothness = saturate(t.target1[3] - 1.0f);
    const float mark = std::fabs(t.target2[3]);
    float step = std::clamp(std::floor((mark - 1.0f) * 0.5f), 0.0f, kHighlightSteps);
    s.metallic = saturate(mark - 1.0f - 2.0f * step);
    s.reliefSun = 1.0f;
    if (mark >= 48.0f) unpackRelief(mark, s.metallic, step, s.reliefSun);
    s.emission = {t.target2[0], t.target2[1], t.target2[2]};
    s.highlight = step / kHighlightSteps;
    s.leaves = t.target2[3] < 0.0f;
    s.through = {0.0f, 0.0f, 0.0f};
    if (s.leaves) {
        s.through = s.emission;
        s.emission = {0.0f, 0.0f, 0.0f};
        if (t.target2[0] < 0.0f) {
            unpackGlow(t.target2[0], s.emission.x, s.through.x);
            unpackGlow(t.target2[1], s.emission.y, s.through.y);
            unpackGlow(t.target2[2], s.emission.z, s.through.z);
        }
    }
    return mark >= 0.5f;
}

}  // namespace me::render::deferred
