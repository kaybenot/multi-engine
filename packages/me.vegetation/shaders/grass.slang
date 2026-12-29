// Grass of package me.vegetation (render/GrassRenderer.cpp): every instance is a place where a tuft of blades grows, the
// blades are made here from the vertex number. Far away fewer places are drawn, with wider blades: the thinning goes by
// the place's `order`, and a place grows out of the ground instead of appearing. Wind: me_wind.slang, the same gusts as
// in the trees.
//
// Set 0 is the scene's frame set, set 1 the plant's.
#define ME_TRANSPARENT 0
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: plants have no light record)
#include "me_tier.slang"
#include "me_lighting.slang"
#include "me_wind.slang"

struct GrassParams
{
    float4 origin;  // xyz = the terrain's corner, w = how far it is drawn (m)
    float4 blade;   // x = height, y = width (m), z = bend, w = wind
    float4 place;   // x = blades per place, y = how far they stand from its middle (m), z = share of the places drawn near the camera
    float4 camera;  // xyz = the camera it is thinned out for (the one of the view, also in its shadow maps)
};

[[vk::binding(0, 1)]] ConstantBuffer<GrassParams> grass;

struct GrassInstance
{
    [[vk::location(0)]] float3 position;   // m from the terrain's corner
    [[vk::location(1)]] float4 groundYaw;  // xy = the ground's normal x, z, z = turn
    [[vk::location(2)]] float4 color;      // sRGB
    [[vk::location(3)]] float2 sizeOrder;  // x = scale, y = 0..1: what stays far away
};

struct GrassVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float3 normalWS;    // of the blade
    float3 groundWS;    // of the ground under it
    float3 color;
    float along;        // 0 = root, 1 = tip
};

float grassHash(uint x)
{
    x = (x ^ (x >> 16)) * 0x45d9f3bu;
    x = (x ^ (x >> 16)) * 0x45d9f3bu;
    return float((x ^ (x >> 16)) & 0xFFFFFFu) / 16777216.0;
}

// The share of the places that is drawn at a distance (GrassRenderer.cpp: grassShare).
float grassShare(float distance)
{
    float x = saturate((1.0 - distance / grass.origin.w) / 0.75);
    return grass.place.z * x * x;
}

[shader("vertex")]
GrassVaryings vsGrass(GrassInstance input, uint vertexId : SV_VulkanVertexID)
{
    // vertexId = blade * 8 + corner; corners 0..5: left and right at three heights, 6: the tip
    static const float kHeights[4] = {0.0, 0.4, 0.75, 1.0};
    uint blade = vertexId / 8u, corner = vertexId % 8u;
    float t = kHeights[corner / 2u];
    float side = corner == 6u ? 0.0 : (corner & 1u) != 0u ? 1.0 : -1.0;

    float2 xz = input.groundYaw.xy * 2.0 - 1.0;
    float3 ground = normalize(float3(xz.x, sqrt(max(1.0 - dot(xz, xz), 0.01)), xz.y));
    float3 foot = grass.origin.xyz + input.position;
    float distanceToCamera = distance(foot, grass.camera.xyz);
    float share = grassShare(distanceToCamera);
    float grown = saturate((share * 1.15 - input.sizeOrder.y) / 0.15);

    uint seed = asuint(input.sizeOrder.y) + blade * 7919u;
    float r0 = grassHash(seed), r1 = grassHash(seed + 1u), r2 = grassHash(seed + 2u), r3 = grassHash(seed + 3u);
    float around = 6.2831853 * r0, facing = 6.2831853 * (r1 + input.groundYaw.z);
    float2 off = float2(cos(around), sin(around)) * sqrt(r2) * grass.place.y;
    foot += float3(off.x, -dot(ground.xz, off) / ground.y, off.y);

    float height = grass.blade.x * input.sizeOrder.x * (0.65 + 0.7 * r3) * grown;
    float2 dir = float2(cos(facing), sin(facing));
    // the wind bends it over, and it trembles
    float2 at = meAbsoluteWorld(foot).xz;
    float force = meWindSpeed() * grass.blade.w;
    float gust = meWindGust(at);
    float time = meFrame.time.x;
    float lean = force * gust * 0.045;
    lean = lean / (1.0 + 0.5 * lean);
    float tremble = min(force * 0.02, 0.25) * sin(time * (6.0 + 3.0 * r0) + 6.2831853 * r1 + dot(at, float2(1.7, 2.3)));
    float2 bend = dir * grass.blade.z * (0.5 + r2) + meWindDirection() * lean + float2(-meWindDirection().y, meWindDirection().x) * tremble;
    float over = length(bend);
    float drop = 1.0 / sqrt(1.0 + over * over);  // (it keeps about its length)
    float3 p = foot;
    p.xz += bend * (height * t * t * drop);
    p.y += height * t * lerp(1.0, drop, t);

    // fewer blades cover the same ground when they are wider
    float width = grass.blade.y * input.sizeOrder.x * min(rsqrt(max(share / max(grass.place.z, 1e-3), 0.08)), 3.5) * lerp(1.0, 0.55, t);
    float2 across = float2(-dir.y, dir.x);
    p.xz += across * (side * 0.5 * width * saturate(grown * 4.0));

    GrassVaryings o;
    o.positionWS = p;
    float2 slope = bend * (2.0 * t * drop);
    float3 tangent = normalize(float3(slope.x, 1.0, slope.y));
    // (a little round: the light goes over it)
    o.normalWS = normalize(cross(float3(across.x, 0.0, across.y), tangent) + float3(across.x, 0.0, across.y) * side * 0.5);
    o.groundWS = ground;
    o.color = meSRGBToLinear(input.color.rgb) * (0.85 + 0.3 * r1);
    o.along = t;
    o.position = grown > 0.0 ? meWorldToClip(meIsShadowPass() ? meShadowCasterPosition(p) : p) : float4(0.0, 0.0, -1.0, 1.0);
    return o;
}

float3 grassNormal(GrassVaryings v)
{
    float3 n = normalize(v.normalWS);
    if (dot(n, meViewDirection(v.positionWS)) < 0.0)
        n = -n;
    // mostly the ground's: a meadow is lit like the hill it grows on
    return normalize(lerp(n, normalize(v.groundWS), 0.65));
}

[shader("fragment")]
float4 psGrass(GrassVaryings v) : SV_Target
{
    MESurface surface;
    surface.normalWS = grassNormal(v);
    // dark between the roots, light tips
    surface.baseColor = v.color * lerp(0.55, 1.15, v.along);
    surface.metallic = 0.0;
    surface.smoothness = 0.25;
    surface.occlusion = lerp(0.45, 1.0, v.along);
    surface.emission = 0;
    surface.alpha = 1;
    surface.light = meNoBaseLight();
    return float4(meShadeLit(surface, v.positionWS, meViewDirection(v.positionWS)), meOpaqueAlpha(surface.smoothness));
}

[shader("fragment")]
float4 psGrassPrepass(GrassVaryings v) : SV_Target
{
    return float4(grassNormal(v) * 0.5 + 0.5, 1.0);
}
