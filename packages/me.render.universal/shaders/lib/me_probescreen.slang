// Multi Engine shader library: the light probes' light of what the camera sees, asked in a pass of its own, once or twice for every
// block of 2 x 2 pixels (docs/design/light-probes.md, "Asked once for the screen").
//
// Asking the probes about a place costs up to 45 texture reads where something stands between them, and in the shader of a surface
// all pixels of a group wait for the one that has to ask. What they answer changes little from pixel to pixel, so
// shaders/probescreen.slang asks after the depth is known, and surfaces only read: the answer for their block, or the second one,
// for what lies on another surface than the block's first pixel (the edge of something).
//
// One image, four parts beside each other for the first answers and four below them for the second, a texel for every block
// (pre-exposed, already times the weight): l0 and what the weight lacks to 1 (2: nothing there. The weight itself would be rounded to
// 0.9995: enough of a bright sky to show as grain in a dark room); l1x, l1y, l1z, with the plane of the surface: its
// normal (octahedral), and how far in front of the camera it passes. It is bound where screen-space GI has its light: with that,
// surfaces do not ask probes much.
#pragma once
#include "me_core.slang"
#include "me_probes.slang"

bool meProbesOnScreen() { return meProbesOn() && meFrame.probes[3].z > 0.5; }
int2 meProbeScreenSize() { return (int2(meFrame.screen.xy) + 1) / 2; }

// How far a place on a surface (n) is from the camera along it: the same for all places of a plane.
float meProbeScreenPlane(float3 positionWS, float3 n) { return dot(n, positionWS - meFrame.cameraPos.xyz); }

// How little an answer, asked for a surface with this normal and plane, fits a place on one with the normal n. Below 1: the same surface.
float meProbeScreenMiss(float3 positionWS, float3 n, float depth, float3 normal, float plane)
{
    return abs(meProbeScreenPlane(positionWS, normal) - plane) / (0.02 + 0.008 * depth) + 2.0 * saturate(1.0 - dot(n, normal));
}

struct MEProbeAnswer
{
    float4 a;
    float4 b;
    float4 c;
    float4 d;
};
MEProbeAnswer meProbeScreenAnswer(Texture2D<float4> asked, int2 at, int2 size)
{
    MEProbeAnswer r;
    r.a = asked.Load(int3(at, 0));
    r.b = asked.Load(int3(at + int2(size.x, 0), 0));
    r.c = asked.Load(int3(at + int2(0, size.y), 0));
    r.d = asked.Load(int3(at + size, 0));
    return r;
}

// The answer for a place on the screen, whose normal is that of its shape (mePlaceNormal). False: nobody asked here (the surface is
// not in the prepass).
bool meProbesFromScreen(Texture2D<float4> asked, float3 positionWS, float3 n, out MEProbeSample s)
{
    s.l0 = s.l1x = s.l1y = s.l1z = 0.0;
    s.weight = 0.0;
    const float4 clip = meWorldToClip(positionWS);
    if (clip.w <= 0.0)
        return false;
    const int2 size = meProbeScreenSize();
    const int2 pixel = clamp(int2((clip.xy / clip.w * 0.5 + 0.5) * meFrame.screen.xy), int2(0, 0), int2(meFrame.screen.xy) - 1), at = pixel >> 1;
    MEProbeAnswer best = meProbeScreenAnswer(asked, at, size);
    const float miss = best.a.a > 1.5 ? 1e6 : meProbeScreenMiss(positionWS, n, clip.w, meOctDecode(float2(best.b.a, best.c.a)), best.d.a);
    if (miss > 1.0 || all((pixel & 1) == 1))  // (the block's last pixel has its own where the light changes hard)
    {
        const MEProbeAnswer other = meProbeScreenAnswer(asked, at + int2(0, size.y * 2), size);
        if (other.a.a < 1.5 && meProbeScreenMiss(positionWS, n, clip.w, meOctDecode(float2(other.b.a, other.c.a)), other.d.a) < max(miss, 1.0))
            best = other;
    }
    if (best.a.a > 1.5)
        return false;
    const float nits = meFrame.exposure.y;
    s.l0 = best.a.rgb * nits;
    s.l1x = best.b.rgb * nits;
    s.l1y = best.c.rgb * nits;
    s.l1z = best.d.rgb * nits;
    s.weight = 1.0 - best.a.a;
    return true;
}
