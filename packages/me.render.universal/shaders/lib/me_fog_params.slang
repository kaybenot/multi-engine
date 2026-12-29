// The fog passes' own parameters (set 1; src/Fog.cpp: FogParams). Everything else comes from the
// frame (set 0, me_core.slang / me_fog.slang).
#pragma once

struct FogParams
{
    float4 grid;          // x, y = froxel columns / rows, z = slices, w = this frame's depth jitter (-0.5..0.5)
    float4 prevCamera;    // xyz = last frame's camera position, w = 1 orthographic
    float4 prevViewProj[4];
    float4 scatter;       // rgb = albedo, w = anisotropy (Henyey-Greenstein g)
    float4 mult;          // x = sun, y = local lights, z = ambient, w = temporal blend (0 = no history)
    float4 noise;         // x = intensity, y = 1 / size, z = time, w = local fog volumes
    float4 wind;          // xyz = m/s, w = history exposure ratio (this frame's pre-exposure / the history's)
    float4 prevForward;   // xyz = last frame's camera forward, w = 1 sceneDepth holds this frame's depth
    float4 jitter;        // xy = this frame's place in a cell's column and row (0..1), z = 1: some light has changed since the last frame, w = 1 or 2 in turn: hidden cells
                          // are worked out in every other frame (0: in all, there is no last one)
};

// One LocalFogVolume (std430, 112 bytes; src/Fog.cpp: FogVolumeGpu). With fog.jitter.z there is one more per light after them, in the order
// of meLights, with what the light was in the last frame: worldToLocal[0] = position, 1 = it has changed; [1] = color, times its strength
// in the fog; [2] = direction, cos(outer angle).
struct FogVolume
{
    float4 worldToLocal[3];  // rows: local = (dot(row0, p1), dot(row1, p1), dot(row2, p1)), p1 = (p, 1)
    float4 halfSize;         // xyz = half size (m), w = blend distance (m)
    float4 albedoExtinction; // rgb = albedo, w = extinction (1/m)
    float4 noise;            // x = intensity, y = 1 / size, zw = -
    float4 scroll;           // xyz = m/s
};

[[vk::binding(0, 1)]] ConstantBuffer<FogParams> fog;
