// The sky passes' parameters (src/Sky.cpp: SkyParams) and the functions both sky.slang and
// skycube.slang use: the sky's luminance in a direction, for every sky type.
#pragma once
#include "me_atmosphere.slang"

struct SkyParams
{
    float4 invViewProj[4];  // camera, jittered: view rays of the sky pass
    float4 camera;          // xyz = camera in atmosphere space (km, planet center at 0), w = altitude (km)
    float4 cameraWorld;     // xyz = camera (m)
    float4 sunDir;          // xyz = towards the sun, w = sun illuminance (lux, above the atmosphere) x the sky's multiplier
    float4 sunColor;        // rgb = the sun's color (linear), w = cos(angular radius of the disk)
    float4 sky0;            // x = type (1 gradient, 2 cubemap, 3 physical), y = multiplier (2^exposure x pre-exposure), z = cube scale, w = sun disk intensity
    float4 gradTop;         // rgb, w = horizon sharpness
    float4 gradMiddle;      // rgb, w = intensity (nits)
    float4 gradBottom;      // rgb
    float4 cubemap;         // x = rotation (turns), y = intensity (nits), z = 1: has a texture, w = its width (texels)
    float4 cubeTint;        // rgb
    float4 night;           // rgb = night sky (nits)
    float4 lut;             // xy = output size, zw = 1 / size
    MEAtmosphere atmosphere;
    float4 ap;              // x = slices, y = max distance (km), z = strength
    float4 faces;           // x = first cube face to render, y = count, z = cube size, w = 1: the sun disk in the cube
};
[[vk::binding(0, 0)]] ConstantBuffer<SkyParams> sky;

float4x4 skyColumns(float4 c0, float4 c1, float4 c2, float4 c3)
{
    return float4x4(c0.x, c1.x, c2.x, c3.x, c0.y, c1.y, c2.y, c3.y, c0.z, c1.z, c2.z, c3.z, c0.w, c1.w, c2.w, c3.w);
}

// ---- sky-view LUT mapping: u = azimuth around "up" from the sun's direction, v = altitude
// relative to the horizon (non-linear: detail near the horizon)
// the angle of the horizon below the horizontal plane (negative) at a distance h from the planet's center
float skyHorizonAltitude(float h, float r) { return -acos(clamp(r / h, -1.0, 1.0)); }

void skyFrame(float3 up, float3 sunDir, out float3 forward, out float3 right)
{
    float3 h = sunDir - up * dot(sunDir, up);
    forward = dot(h, h) > 1e-8 ? normalize(h) : (abs(up.x) < 0.9 ? normalize(cross(up, float3(1, 0, 0))) : normalize(cross(up, float3(0, 0, 1))));
    right = cross(up, forward);
}

float2 skyViewUv(float3 dir, float3 up, float3 sunDir, float h, float r)
{
    float3 forward, right;
    skyFrame(up, sunDir, forward, right);
    float alt = asin(clamp(dot(dir, up), -1.0, 1.0)) - skyHorizonAltitude(h, r);
    float az = atan2(dot(dir, right), dot(dir, forward));
    float v = 0.5 + 0.5 * sign(alt) * sqrt(saturate(abs(alt) / (ATM_PI * 0.5)));
    return float2(az / (2.0 * ATM_PI) + 0.5, v);
}

float3 skyViewDir(float2 uv, float3 up, float3 sunDir, float h, float r)
{
    float3 forward, right;
    skyFrame(up, sunDir, forward, right);
    float c = (uv.y - 0.5) * 2.0;
    float alt = sign(c) * c * c * (ATM_PI * 0.5) + skyHorizonAltitude(h, r);
    float az = (uv.x - 0.5) * 2.0 * ATM_PI;
    float ca = cos(alt);
    return up * sin(alt) + ca * (forward * cos(az) + right * sin(az));
}

// ---- the non-physical skies (nits)
float3 skyGradient(float3 dir)
{
    float t = dir.y * sky.gradTop.w;
    float3 c = t >= 0 ? lerp(sky.gradMiddle.rgb, sky.gradTop.rgb, saturate(t)) : lerp(sky.gradMiddle.rgb, sky.gradBottom.rgb, saturate(-t));
    return c * sky.gradMiddle.w;
}

float2 skyEquirectUv(float3 dir)
{
    float u = atan2(dir.x, -dir.z) / (2.0 * ATM_PI) + 0.5 + sky.cubemap.x;
    float v = acos(clamp(dir.y, -1.0, 1.0)) / ATM_PI;
    return float2(frac(u), v);
}
