// Impostors of package me.vegetation (render/ImpostorRenderer.cpp): a plant far away is a flat picture, chosen from
// kViews x kViews pictures of its model taken from all around and above and blended between the three nearest. The
// pictures hold the surface (color, normal, smoothness, occlusion), not the light, so the sun, the shadows and the time
// of day go on as on the model.
//
// Drawing: set 0 is the scene's frame set, set 1 the plant's. Making the pictures (vsPicture, psPack, psShrink): set 0
// is their own.
#define ME_TRANSPARENT 0
#define ME_MATERIAL_TEXTURES 2  // (me_tier.slang)
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: plants have no light record)
#include "me_tier.slang"
#include "me_lighting.slang"
#include "me_screen.slang"
#include "me_wind.slang"
#include "impostor_views.slang"

struct ImpostorParams
{
    float4 origin;  // xyz = the terrain's corner, w = how far they are drawn (m)
    float4 model;   // xyz = the middle of the model, w = radius of the ball around it (m)
    float4 params;  // x = share of the places drawn near the camera, y = wind, z = how far they cast shadows (m)
    float4 camera;  // xyz = the camera of the view, also in its shadow maps
};

[[vk::binding(0, 1)]] ConstantBuffer<ImpostorParams> plant;
[[vk::binding(1, 1)]] Sampler2D colorPictures;   // rgb = base color (sRGB), a = 1 where the plant is
[[vk::binding(2, 1)]] Sampler2D normalPictures;  // xy = normal (impostor_views.slang), z = smoothness, w = occlusion

struct ImpostorInstance
{
    [[vk::location(0)]] float4 positionScale;  // m from the terrain's corner
    [[vk::location(1)]] float4 rotation;       // quaternion
    [[vk::location(2)]] float4 color;          // sRGB
    [[vk::location(3)]] float order;           // below 0: always there
};

struct ImpostorVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float2 uv0;
    float2 uv1;
    float2 uv2;
    nointerpolation float4 tiles01;
    nointerpolation float2 tile2;
    nointerpolation float3 weights;
    nointerpolation float4 rotation;
    nointerpolation float3 color;
};

float3 turned(float4 q, float3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

// The upper half of all directions on a square (hemi-octahedral), 0..1.
float2 gridOf(float3 d)
{
    d.y = max(d.y, 0.0);
    float2 p = d.xz / max(abs(d.x) + d.y + abs(d.z), 1e-5);
    return float2(p.x + p.y, p.x - p.y) * 0.5 + 0.5;
}

// Where a line along d through point c (from the model's middle, in radii) meets the picture taken from the grid's `tile`.
float2 pictureUv(float3 c, float3 d, float2 tile)
{
    float3 f = directionOf(tile / float(kViews - 1)), right, up;
    basis(f, right, up);
    float3 q = c - d * (dot(c, f) / max(dot(d, f), 0.25));
    return float2(dot(q, right), -dot(q, up)) * 0.5 + 0.5;
}

[shader("vertex")]
ImpostorVaryings vsImpostor(ImpostorInstance input, uint vertexId : SV_VulkanVertexID)
{
    static const float2 kCorners[6] = {float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1)};
    float2 corner = kCorners[vertexId];
    float3 foot = plant.origin.xyz + input.positionScale.xyz;
    float scale = input.positionScale.w;
    float4 inverseRotation = float4(-input.rotation.xyz, input.rotation.w);
    float3 center = foot + turned(input.rotation, plant.model.xyz * scale);

    float3 d = normalize(turned(inverseRotation, meViewDirection(center)));
    float3 right, up;
    basis(d, right, up);
    float3 c = right * corner.x + up * corner.y;

    ImpostorVaryings o;
    float2 g = gridOf(d) * float(kViews - 1);
    float2 cell = min(floor(g), float(kViews - 2)), f = saturate(g - cell);
    float2 tile0 = cell, tile1 = cell + (f.x > f.y ? float2(1, 0) : float2(0, 1)), tile2 = cell + 1.0;
    float3 w = f.x > f.y ? float3(1.0 - f.x, f.x - f.y, f.y) : float3(1.0 - f.y, f.y - f.x, f.x);
    w *= w;  // (sharper: mostly the nearest)
    o.weights = w / (w.x + w.y + w.z);
    o.tiles01 = float4(tile0, tile1);
    o.tile2 = tile2;
    o.uv0 = pictureUv(c, d, tile0);
    o.uv1 = pictureUv(c, d, tile1);
    o.uv2 = pictureUv(c, d, tile2);

    float3 p = center + turned(input.rotation, c) * (plant.model.w * scale);
    p += meWindSway(foot, float3(foot.x, p.y, foot.z), plant.params.y);
    o.positionWS = p;
    o.rotation = input.rotation;
    o.color = meSRGBToLinear(input.color.rgb);
    float away = distance(foot, plant.camera.xyz);
    float share = plant.params.x * saturate((plant.origin.w - away) / (plant.origin.w * 0.3333));
    bool there = input.order < share && (!meIsShadowPass() || away < plant.params.z);
    o.position = there ? meWorldToClip(meIsShadowPass() ? meShadowCasterPosition(p) : p) : float4(0.0, 0.0, -1.0, 1.0);
    return o;
}

struct ImpostorSurface
{
    float3 color;
    float alpha;
    float3 normal;  // of the model as it stands
    float smoothness, occlusion;
};

ImpostorSurface sampleImpostor(ImpostorVaryings v)
{
    float2 uvs[3] = {v.uv0, v.uv1, v.uv2};
    float2 tiles[3] = {v.tiles01.xy, v.tiles01.zw, v.tile2};
    float weights[3] = {v.weights.x, v.weights.y, v.weights.z};
    float4 color = 0.0, normal = 0.0;
    float2 material = 0.0;
    for (int i = 0; i < 3; ++i)
    {
        float2 uv = uvs[i], dx = ddx(uv) / float(kViews), dy = ddy(uv) / float(kViews);
        float inside = all(uv > 0.0) && all(uv < 1.0) ? 1.0 : 0.0;
        float2 at = (tiles[i] + saturate(uv)) / float(kViews);
        float4 c = colorPictures.SampleGrad(at, dx, dy), n = normalPictures.SampleGrad(at, dx, dy);
        float w = weights[i] * c.a * inside;
        color += float4(meSRGBToLinear(c.rgb), 1.0) * w;
        normal.xyz += pictureNormal(n.xy, tiles[i]) * w;
        material += n.zw * w;
    }
    ImpostorSurface s;
    float share = max(color.a, 1e-4);
    s.color = color.rgb / share * v.color;
    s.alpha = color.a;
    s.normal = normalize(turned(v.rotation, normal.xyz) + float3(0.0, 1e-4, 0.0));
    s.smoothness = material.x / share;
    s.occlusion = material.y / share;
    return s;
}

static const float kThere = 0.4;  // (a little below half: thin twigs stay)

[shader("fragment")]
float4 psImpostor(ImpostorVaryings v) : SV_Target
{
    ImpostorSurface s = sampleImpostor(v);
    if (s.alpha < kThere)
        discard;
    MESurface surface;
    surface.baseColor = s.color;
    surface.normalWS = s.normal;
    surface.metallic = 0.0;
    surface.smoothness = s.smoothness;
    surface.occlusion = s.occlusion;
    surface.emission = 0;
    surface.alpha = 1;
    surface.light = meNoBaseLight();
    return float4(meShadeLit(surface, v.positionWS, meViewDirection(v.positionWS)), meOpaqueAlpha(surface.smoothness));
}

[shader("fragment")]
float4 psImpostorPrepass(ImpostorVaryings v) : SV_Target
{
    ImpostorSurface s = sampleImpostor(v);
    if (s.alpha < kThere)
        discard;
    return float4(s.normal * 0.5 + 0.5, 1.0);
}

[shader("fragment")]
void psImpostorShadow(ImpostorVaryings v)
{
    if (sampleImpostor(v).alpha < kThere)
        discard;
}
