// Multi Engine shader library: shadow maps. The renderer (SceneRenderer.cpp, Shadows.cpp) renders
//   - the main light into cascades: one layer of meShadowCascades per slice of the view
//   - point / spot / area lights into tiles of meShadowAtlas (spot: 1 tile, point / area: 6)
// and every lit pixel looks itself up in them. All filters compare depths in hardware
// (comparison sampler, 2x2 texels bilinear per tap):
//   PCF   1 tap, or a 3x3 / 5x5 / 7x7 texel tent with 4 / 9 / 16 taps (Castano's optimized PCF,
//         as used in The Witness)
//   PCSS  main light only: a blocker search estimates how far the caster is, and the filter
//         widens with that distance (sharp contact shadows, soft far ones)
// Biasing: casters are pushed away from the light in the shadow pass (vsMain, depth bias) and
// receivers look themselves up a little along their normal (normal bias), both in texels of the
// map they use, so the same settings work for every cascade and tile size.
#pragma once
#include "me_core.slang"

// One atlas tile (MEShadowView <-> ShadowViewGpu in SceneRenderer.cpp; std430, 96 bytes).
struct MEShadowView
{
    float4 viewProj[4];  // world -> clip space, 4 columns
    float4 rect;         // xy = atlas uv of the tile's corner, zw = the tile's size in uv
    float4 params;       // x = world size of a texel 1 m from the light
};

[[vk::binding(5, 0)]] StructuredBuffer<MEShadowView> meShadowViews;
[[vk::binding(6, 0)]] ME_DEPTH_TEXTURE(Texture2DArray) meShadowCascades;
[[vk::binding(7, 0)]] ME_DEPTH_TEXTURE(Texture2D) meShadowAtlas;
[[vk::binding(8, 0)]] SamplerComparisonState meShadowCompare;
[[vk::binding(9, 0)]] SamplerState meShadowPoint;

static const float3 ME_POISSON16[16] = {  // z: how far from the middle
    float3(-0.94201624, -0.39906216, 1.02305679), float3(0.94558609, -0.76890725, 1.21874994), float3(-0.09418410, -0.92938870, 0.93414881),
    float3(0.34495938, 0.29387760, 0.45316776), float3(-0.91588581, 0.45771432, 1.02388926), float3(-0.81544232, -0.87912464, 1.19908561),
    float3(-0.38277543, 0.27676845, 0.47235347), float3(0.97484398, 0.75648379, 1.23393213), float3(0.44323325, -0.97511554, 1.07112372),
    float3(0.53742981, -0.47373420, 0.71641810), float3(-0.26496911, -0.41893023, 0.49569261), float3(0.79197514, 0.19090188, 0.81465830),
    float3(-0.24188840, 0.99706507, 1.02598672), float3(-0.81409955, 0.91437590, 1.22427177), float3(0.19984126, 0.78641367, 0.81140803),
    float3(0.14383161, -0.14100790, 0.20142185)
};

// ------------------------------------------------------------------------------ shadow pass
// Where a caster vertex goes in the shadow pass: pushed away from the light by the depth bias,
// so lit surfaces do not shadow themselves ("acne"). Used by vsMain (me_graph_main.slang).
float3 meShadowCasterPosition(float3 positionWS)
{
    float3 travel;
    float texel;
    if (meFrame.shadowCaster.x < 1.5)
    {
        travel = meFrame.cameraDir.xyz;  // the cascade's camera looks along the light
        texel = meFrame.shadowCaster.w;
    }
    else
    {
        float3 d = positionWS - meFrame.cameraPos.xyz;  // the camera is the light
        float dist = max(length(d), 1e-4);
        travel = d / dist;
        texel = dist * meFrame.shadowCaster.w;
    }
    return positionWS + travel * (meFrame.shadowCaster.y * texel);
}
bool meIsShadowPass() { return meFrame.shadowCaster.x > 0.5; }

// ------------------------------------------------------------------------------ filtering
float meShadowTap(bool atlas, float2 uv, float layer, float depth, float4 clampRect)
{
    if (atlas)
        return meShadowAtlas.SampleCmpLevelZero(meShadowCompare, clamp(uv, clampRect.xy, clampRect.zw), depth);
    return meShadowCascades.SampleCmpLevelZero(meShadowCompare, float3(uv, layer), depth);
}

// Weights and texel offsets of one axis of the optimized PCF kernel (unused entries weigh 0).
void meShadowPCFAxis(uint kernel, float s, out float4 w, out float4 o)
{
    if (kernel <= 3)
    {
        w = float4(3 - 2 * s, 1 + 2 * s, 0, 0);
        o = float4((2 - s) / w.x - 1, s / w.y + 1, 0, 0);
    }
    else if (kernel <= 5)
    {
        w = float4(4 - 3 * s, 7, 1 + 3 * s, 0);
        o = float4((3 - 2 * s) / w.x - 2, (3 + s) / w.y, s / w.z + 2, 0);
    }
    else
    {
        w = float4(5 * s - 6, 11 * s - 28, -(11 * s + 17), -(5 * s + 1));
        o = float4((4 * s - 5) / w.x - 3, (4 * s - 16) / w.y - 1, -(7 * s + 5) / w.z + 1, -s / w.w + 3);
    }
}

// The surface a shadow is looked up for, as the map would have it: a wide filter on a surface the light grazes (a floor at
// sunset) reaches places where the surface itself is nearer to the light than the depth it compares with, and would shade
// it in bands ("acne"). Each tap allows for that by itself: a tap where the surface comes nearer to the light compares with
// the surface there, any other with the depth of the point. (Not the same allowance for every tap, whichever way it lies:
// what is this near in front of the surface, like a thin door at the side of its frame, would then cast no shadow.)
struct MEShadowPlane
{
    float2 slope;   // how much deeper (map depth) the surface gets per uv unit
    float steep;    // its length
    float reserve;  // how much nearer than the surface the point is looked up already (map depth; the normal bias)
};
// Of the way to a tap, so much more is allowed for whichever way it lies: round things and normal maps are not their plane.
static const float ME_SHADOW_PLANE_SPARE = 0.25;

// 1 = lit, 0 = in shadow. uv / depth in the map, mapSize in texels.
float meShadowPCF(bool atlas, float2 uv, float depth, float layer, float mapSize, uint kernel, float4 clampRect, MEShadowPlane plane)
{
    // (lights in the atlas do without the plane: their normal bias has to do)
    float reserve = plane.reserve - ME_SHADOW_PLANE_SPARE * 0.5 * float(kernel) * plane.steep / mapSize;
    if (kernel <= 1)
        return meShadowTap(atlas, uv, layer, atlas ? depth : depth + min(reserve, 0.0), clampRect);
    float inv = 1.0 / mapSize;
    float2 t = uv * mapSize;
    float2 base = floor(t + 0.5);
    float2 st = t + 0.5 - base;
    base = (base - 0.5) * inv;
    float4 wu, ou, wv, ov;
    meShadowPCFAxis(kernel, st.x, wu, ou);
    meShadowPCFAxis(kernel, st.y, wv, ov);
    if (kernel <= 3)  // the default, written out: a loop that picks its weights by index costs more than these four taps
    {
        float4 u = base.x + ou.xyxy * inv, v = base.y + ov.xxyy * inv;
        float4 d = depth;
        if (!atlas)
            d += min((u - uv.x) * plane.slope.x + (v - uv.y) * plane.slope.y + reserve, 0.0);
        float4 lit = float4(meShadowTap(atlas, float2(u.x, v.x), layer, d.x, clampRect), meShadowTap(atlas, float2(u.y, v.y), layer, d.y, clampRect),
                            meShadowTap(atlas, float2(u.z, v.z), layer, d.z, clampRect), meShadowTap(atlas, float2(u.w, v.w), layer, d.w, clampRect));
        return saturate(dot(lit, wu.xyxy * wv.xxyy) / 16.0);  // (the weights of an axis add up to 4)
    }
    uint taps = kernel <= 5 ? 3 : 4;
    float sum = 0;
    for (uint j = 0; j < taps; ++j)
        for (uint i = 0; i < taps; ++i)
        {
            float2 at = base + float2(ou[i], ov[j]) * inv;
            float d = atlas ? depth : depth + min(dot(at - uv, plane.slope) + reserve, 0.0);
            sum += wu[i] * wv[j] * meShadowTap(atlas, at, layer, d, clampRect);
        }
    float norm = dot(wu, float4(1, 1, 1, 1)) * dot(wv, float4(1, 1, 1, 1));
    return saturate(sum / norm);
}

// Per-pixel noise in 0..1 (Jimenez, interleaved gradient noise): rotates the PCSS pattern so
// its few taps blur into a smooth penumbra instead of banding. With temporal anti-aliasing or an upscaler it is another one in
// every frame (noise that stays where it is on the screen is a pattern to an upscaler: diagonal stripes in the penumbra).
float meShadowNoise(float3 positionWS)
{
    float4 clip = meWorldToClip(positionWS);
    float2 pixel = (clip.xy / max(abs(clip.w), 1e-6) * 0.5 + 0.5) * meFrame.screen.xy;
    return frac(52.9829189 * frac(dot(floor(pixel), float2(0.06711056, 0.00583715))) + (meFrame.shadowMain.z - 1.0) * 0.618034);
}

// PCSS in a main light cascade (orthographic: depth is linear, penumbra = distance x tan(sun size)).
float meShadowPCSS(float2 uv, float depth, uint cascade, float noise, MEShadowPlane plane)
{
    float mapSize = meFrame.shadowFade.w;
    float texel = 1.0 / mapSize;
    float layer = float(cascade);
    float depthWorld = meFrame.cascadeDepth[cascade];
    float widthWorld = meFrame.cascadeTexel[cascade] * mapSize;
    float sunTan = meFrame.shadowFade.z;
    float angle = noise * 2.0 * ME_PI;
    float2x2 rotation = float2x2(cos(angle), -sin(angle), sin(angle), cos(angle));
    // (the plane turned the other way in place of every tap; with the way to a tap in the table a tap costs one dot product)
    float3 tilt = float3(mul(plane.slope, rotation), -ME_SHADOW_PLANE_SPARE * plane.steep);

    // 1. blocker search: the widest penumbra a caster between the light and this point could cast
    // (limits in texels: cascades fitted to the visible depth have finer texels, so the same world-size
    // penumbra spans more of them; the tap count stays 16 + 16)
    float search = clamp(depth * depthWorld * sunTan / widthWorld, 2.0 * texel, 64.0 * texel);
    float blockers = 0;
    float count = 0;
    for (uint i = 0; i < 16; ++i)
    {
        float2 o = mul(rotation, ME_POISSON16[i].xy) * search;
#if ME_BACKEND_WEBGPU
        uint sw, sh, sl, sm;
        meShadowCascades.GetDimensions(0, sw, sh, sl, sm);
        float d = meShadowCascades.Load(int4(int2(min(uint2(saturate(uv + o) * float2(sw, sh)), uint2(sw - 1, sh - 1))), int(layer), 0));
#else
        float d = meShadowCascades.SampleLevel(meShadowPoint, float3(uv + o, layer), 0);
#endif
        if (d < depth + min(dot(ME_POISSON16[i], tilt) * search + plane.reserve, 0.0))
        {
            blockers += d;
            count += 1;
        }
    }
    if (count == 0)
        return 1.0;
    // 2. penumbra from the average blocker distance, 3. filter that wide
    float distanceWorld = (depth - blockers / count) * depthWorld;
    float radius = clamp(distanceWorld * sunTan / widthWorld, texel, 96.0 * texel);
    float sum = 0;
    for (uint i = 0; i < 16; ++i)
    {
        float2 o = mul(rotation, ME_POISSON16[i].xy) * radius;
        sum += meShadowCascades.SampleCmpLevelZero(meShadowCompare, float3(uv + o, layer), depth + min(dot(ME_POISSON16[i], tilt) * radius + plane.reserve, 0.0));
    }
    return sum / 16.0;
}

// ------------------------------------------------------------------------------ main light
float4x4 meCascadeMatrix(uint i)
{
    return meColumns(meFrame.cascades[i * 4], meFrame.cascades[i * 4 + 1], meFrame.cascades[i * 4 + 2], meFrame.cascades[i * 4 + 3]);
}

// Which cascade a point uses (the first whose slice contains it), or the cascade count if none.
uint meCascadeIndex(float3 positionWS)
{
    uint count = uint(meFrame.shadowMain.x);
    float depth = -meWorldToView(positionWS).z;
    for (uint i = 0; i < count; ++i)
        if (depth <= meFrame.cascadeSplits[i])
            return i;
    return count;
}

// One cascade's shadow of a point: 1 = lit, 0 = in shadow. covered = false when the cascade does not reach the
// point (a cascade drawn a few frames ago, ShadowSettings: staggered updates, covers what the camera saw then;
// freshly drawn cascades always reach their slice, with two texels to spare). The normal bias moves the lookup off
// the surface, more the lower the light over it (x 1..2); the taps allow for the surface's own tilt (MEShadowPlane).
// The PCF kernel is chosen for about the same width in the world in every cascade (the setting's
// kernel in cascade 0, fewer texels in the coarser ones): with a fixed width in texels, the shadow's edge was two
// or three times blurrier past every cascade seam.
float meCascadeShadow(uint c, float3 positionWS, float3 n, float nl, float sinL, float noise, out bool covered)
{
    float mapSize = meFrame.shadowFade.w;
    float raised = meFrame.shadowAtlas.x * meFrame.cascadeTexel[c] * (1.0 + sinL);
    float3 p = positionWS + n * raised;
    float4x4 toCascade = meCascadeMatrix(c);
    float4 clip = mul(toCascade, float4(p, 1));
    float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * 0.5 + 0.5;
    float depth = saturate(ndc.z);
    float margin = 1.0 / mapSize;
    covered = all(uv >= margin) && all(uv <= 1.0 - margin) && ndc.z <= 1.0;
    if (!covered)
        return 1.0;
    // the surface in the map: along its plane, a step to the side is a step along the light by the tilt over n.l
    MEShadowPlane plane;
    float width = meFrame.cascadeTexel[c] * mapSize;  // m
    float steep = 1.0 / (max(nl, 0.05) * max(meFrame.cascadeDepth[c], 1e-3));
    plane.slope = float2(dot(n, toCascade[0].xyz), dot(n, toCascade[1].xyz)) * (0.5 * width * width * steep);
    plane.steep = sinL * width * steep;
    plane.reserve = raised * steep - plane.steep / mapSize;  // (less a texel: what a tap blends reaches that far)
    if (meFrame.shadowMain.z > 0.5)
        return meShadowPCSS(uv, depth, c, noise, plane);  // (its penumbra is in world units already)
    uint kernel = uint(meFrame.shadowMain.w);
    float want = float(kernel) * meFrame.cascadeTexel[0] / max(meFrame.cascadeTexel[c], 1e-6);
    uint k = want >= 6.0 ? 7u : want >= 4.0 ? 5u : want >= 2.0 ? 3u : 1u;
    k = min(k, kernel);
    return meShadowPCF(false, uv, depth, float(c), mapSize, k, float4(0, 0, 1, 1), plane);
}

// How much of the main light reaches a point: 1 = lit, 0 = in shadow (strength applied).
// Both shader stages; normalWS moves the lookup off the surface (normal bias). Over the last 15% of a cascade's
// slice the shadow blends into the next cascade's (two lookups there only), so the seams do not show; not into a
// cascade many times coarser (docs/design/shadows-gi.md §3.7).
// far: how much reaches it where no cascade does (the shadow mask of a lightmap); the cascades fade into it.
float meMainLightShadow(float3 positionWS, float3 normalWS, float far)
{
    uint count = uint(meFrame.shadowMain.x);
    if (count == 0)
        return far;
    float viewDepth = -meWorldToView(positionWS).z;
    if (viewDepth >= meFrame.shadowFade.x)
        return far;
    uint c = meCascadeIndex(positionWS);
    if (c >= count)
        return far;
    float3 n = normalize(normalWS);
    float nl = saturate(dot(n, meFrame.sunDir.xyz));
    float sinL = sqrt(saturate(1.0 - nl * nl));
    float noise = meFrame.shadowMain.z > 0.5 ? meShadowNoise(positionWS) : 0.0;
    bool covered = false;
    float s = 1.0;
    for (; c < count; ++c)
    {
        s = meCascadeShadow(c, positionWS, n, nl, sinL, noise, covered);
        if (covered)
            break;
    }
    if (!covered)
        return far;
    if (c + 1 < count)
    {
        float start = c > 0 ? meFrame.cascadeSplits[c - 1] : 0.0;
        float end = meFrame.cascadeSplits[c];
        float band = 0.15 * max(end - start, 1e-3);
        float t = saturate((viewDepth - (end - band)) / band);
        // only into a cascade of similar detail (fully up to 4x the texel, not at all from 6x): one many times
        // coarser (Compat's 2 cascades, 7x apart) would put its blocky shadow, which loses small casters' shadows to
        // its bias, over the whole band instead of the sharp one
        float ratio = meFrame.cascadeTexel[c + 1] / max(meFrame.cascadeTexel[c], 1e-6);
        float w = t * t * (3.0 - 2.0 * t) * saturate(3.0 - 0.5 * ratio);
        if (w > 0.0)
        {
            bool nextCovered;
            float next = meCascadeShadow(c + 1, positionWS, n, nl, sinL, noise, nextCovered);
            if (nextCovered)
                s = lerp(s, next, w);
        }
    }
    float fade = saturate((meFrame.shadowFade.x - viewDepth) * meFrame.shadowFade.y);
    return lerp(far, lerp(1.0, s, meFrame.shadowMain.y), fade);
}
float meMainLightShadow(float3 positionWS, float3 normalWS) { return meMainLightShadow(positionWS, normalWS, 1.0); }

// ------------------------------------------------------------------------------ local lights
// One atlas tile: 1 = lit, 0 = in shadow (no strength applied). view = index into meShadowViews.
float meShadowViewSample(uint view, float3 positionWS, float3 normalWS, float distanceToLight)
{
    MEShadowView v = meShadowViews[view];
    float texel = distanceToLight * v.params.x;
    float3 p = positionWS + normalize(normalWS) * (meFrame.shadowAtlas.x * texel);
    float4 clip = mul(meColumns(v.viewProj[0], v.viewProj[1], v.viewProj[2], v.viewProj[3]), float4(p, 1));
    if (clip.w <= 1e-5)
        return 1.0;
    float3 ndc = clip.xyz / clip.w;
    if (any(abs(ndc.xy) > 1.0))
        return 1.0;
    float2 uv = v.rect.xy + (ndc.xy * 0.5 + 0.5) * v.rect.zw;
    float halfTexel = 0.5 * meFrame.shadowAtlas.z;
    float4 clampRect = float4(v.rect.xy + halfTexel, v.rect.xy + v.rect.zw - halfTexel);
    MEShadowPlane none = { float2(0, 0), 0.0, 0.0 };
    return meShadowPCF(true, uv, saturate(ndc.z), 0, meFrame.shadowAtlas.y, uint(meFrame.shadowAtlas.w), clampRect, none);
}

// The cube face (0..5: +X -X +Y -Y +Z -Z) a direction from a point / area light falls on.
uint meCubeFace(float3 d)
{
    float3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z)
        return d.x >= 0 ? 0 : 1;
    if (a.y >= a.z)
        return d.y >= 0 ? 2 : 3;
    return d.z >= 0 ? 4 : 5;
}
