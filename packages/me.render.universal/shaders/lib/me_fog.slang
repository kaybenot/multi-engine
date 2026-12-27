// Multi Engine shader library: fog (src/Fog.cpp). Exponential height fog computed analytically
// along the view ray, and near the camera optionally a volumetric fog: a froxel grid (screen
// tiles x depth slices) lit by the sun with its shadows, the ambient light and the clustered
// lights, already integrated from the camera (meFogVolume: rgb = in-scattered light, a =
// transmittance). Both take the light of the place they are in where something knows it (light
// probes, a live GI method): the air of a dark room does not glow with the sky outside. Opaque surfaces get the fog in one full-screen pass after they are drawn;
// transparent materials call meApplyFog() themselves.
#pragma once
#include "me_lighting.slang"

[[vk::binding(14, 0)]] Texture3D<float4> meFogVolume;

static const float ME_FOG_PI = 3.14159265358979;

bool meFogEnabled() { return meFrame.fog0.x > 0.5; }

// Extinction of the height fog at an altitude (1/m): full below the base height, then exponential.
float meFogDensity(float y) { return meFrame.fog0.y * exp(-max(y - meFrame.fog0.z, 0.0) / meFrame.fog0.w); }

// Optical depth of the height fog from o + d * t0 to o + d * t1 (d normalized).
float meFogOpticalDepth(float3 o, float3 d, float t0, float t1)
{
    float len = t1 - t0;
    if (len <= 0.0)
        return 0.0;
    float s0 = meFrame.fog0.y, b = meFrame.fog0.z, H = meFrame.fog0.w;
    float y0 = o.y + d.y * t0;
    if (abs(d.y) < 1e-4)
        return meFogDensity(y0) * len;
    // the part below the base height (constant density) and the part above (exponential)
    float below, above, ya;
    if (d.y > 0.0)
    {
        below = y0 < b ? min(len, (b - y0) / d.y) : 0.0;
        above = len - below;
        ya = y0 + d.y * below;
    }
    else
    {
        above = y0 > b ? min(len, (y0 - b) / -d.y) : 0.0;
        below = len - above;
        ya = y0;
    }
    float depth = s0 * below;
    if (above > 0.0)
    {
        float ye = ya + d.y * above;
        depth += s0 * H / d.y * (exp(-(ya - b) / H) - exp(-(ye - b) / H));
    }
    return max(depth, 0.0);
}

// The color of the analytic fog (pre-exposed radiance): the blurred sky in that direction
// (ambient light without a sky) x tint, or a constant color.
float3 meFogColor(float3 d)
{
    if (meFrame.fog1.w > 0.5)
        return meFrame.fog1.rgb;
    return meReflection(d, 1.0) * meFrame.fog1.rgb;
}

// True when something may know that a place gets less light than the open sky gives: a room, an arcade, a cave. The analytic fog is
// as much darker there (MEAirLight::open). A constant color stays as it was set.
bool meFogKnowsPlaces() { return meFrame.fog1.w < 0.5 && (meProbesOn() || meHasGiVolume()); }

// Where a view ray through p starts: the camera (perspective) or its plane (orthographic).
float3 meFogRayOrigin(float3 p)
{
    if (meFrame.cameraPos.w > 0.5)
    {
        float3 f = meFrame.cameraDir.xyz;
        return p - f * dot(p - meFrame.cameraPos.xyz, f);
    }
    return meFrame.cameraPos.xyz;
}

// Froxel grid: slice coordinate (0..slices) of a distance along the ray, and back.
float meFogSliceOf(float distance) { return meFrame.fog2.w * pow(saturate(distance / max(meFrame.fog2.y, 1e-4)), 1.0 / meFrame.fog2.z); }
float meFogDistanceOf(float slice) { return meFrame.fog2.y * pow(saturate(slice / meFrame.fog2.w), meFrame.fog2.z); }

// The integrated volume up to a distance (rgb = in-scattering, a = transmittance).
float4 meFogVolumeAt(float2 gridUv, float distance)
{
    float slices = meFrame.fog2.w;
    float z = meFogSliceOf(distance);  // texel z holds the integral to the end of slice z
    if (z < 1.0)
    {
        float4 first = meFogVolume.SampleLevel(meSkySampler, float3(gridUv, 0.5 / slices), 0);
        return float4(first.rgb * z, lerp(1.0, first.a, z));
    }
    return meFogVolume.SampleLevel(meSkySampler, float3(gridUv, (z - 0.5) / slices), 0);
}

// The fog between the ray's origin o and `distance` along d: rgb = in-scattered light, a = transmittance. The analytic part is
// lit in `steps` pieces, short ones near the camera.
float4 meFogAlong(float3 o, float3 d, float distance, float2 gridUv, uint steps)
{
    float4 f = float4(0, 0, 0, 1);
    if (!meFogEnabled())
        return f;
    distance = min(distance, meFrame.fog2.x);
    float start = 0.0;
    if (meFrame.fog2.y > 0.0)
    {
        start = min(distance, meFrame.fog2.y);
        f = meFogVolumeAt(gridUv, start);
    }
    if (distance > start)
    {
        const float3 color = meFogColor(d);
        const uint count = meFogKnowsPlaces() ? steps : 1u;
        float from = start;
        for (uint i = 0u; i < count; ++i)
        {
            const float share = float(i + 1u) / float(count);
            const float to = i + 1u == count ? distance : start + (distance - start) * share * share * share;
            const float t = exp(-meFogOpticalDepth(o, d, from, to));
            const float open = count > 1u ? meAirLight(o + d * (0.5 * (from + to))).open : 1.0;
            f.rgb += f.a * color * (open * (1.0 - t));
            f.a *= t;
            from = to;
        }
    }
    return f;
}

// Fog on a surface at positionWS (transparent materials; opaque ones get it after they are drawn).
float3 meApplyFog(float3 color, float3 positionWS)
{
    if (!meFogEnabled())
        return color;
    float3 o = meFogRayOrigin(positionWS);
    float3 v = positionWS - o;
    float distance = length(v);
    float4 clip = mul(meViewProjMatrix(), float4(positionWS, 1.0));
    float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    float4 f = meFogAlong(o, v / max(distance, 1e-6), distance, uv * meFrame.fog3.xy, 4);
    return color * f.a + f.rgb;
}
