// Multi Engine shader library: shared tools of the screen-space effects (docs/design/ssgi.md §3).
//
// Pure functions without bindings, used by the effects' compute passes (screen.slang, screenfx.slang,
// ssgi.slang) and by materials (me_lighting.slang reads screen-space global illumination with them):
// linear depth, reprojection into the previous frame, history weights, bilateral upsampling of a
// low-resolution image, normals rebuilt from depth, octahedral normal encoding.
#pragma once

// ------------------------------------------------------------------------------ depth
// The view depth (m, positive in front of the camera) of a raw depth-buffer value, from four entries
// of the inverse projection (ScreenEffects: depthToEye): -(x d + y) / (z d + w).
float meScreenEyeDepth(float rawDepth, float4 depthToEye)
{
    return -(depthToEye.x * rawDepth + depthToEye.y) / (depthToEye.z * rawDepth + depthToEye.w);
}

// What the depth pyramid holds where nothing was drawn (the sky): farther than anything, still finite
// in half floats (the color history keeps it in its alpha channel).
static const float ME_SCREEN_SKY_DEPTH = 65000.0;
bool meScreenIsSky(float viewDepth) { return viewDepth >= ME_SCREEN_SKY_DEPTH * 0.5; }

// A view-space position (looking along -z) from a screen uv (0..1, as the depth texture is addressed)
// and a view depth. uvToView: the view ray at depth 1 is ((uv.x 2 - 1) x + z, (uv.y 2 - 1) y + w, -1),
// worked out on the CPU from the inverse of the (jittered) projection (ScreenEffects: uvToView).
float3 meScreenViewRay(float2 uv, float4 uvToView) { return float3((uv * 2.0 - 1.0) * uvToView.xy + uvToView.zw, -1.0); }
float3 meScreenViewPosition(float2 uv, float viewDepth, float4 uvToView) { return meScreenViewRay(uv, uvToView) * viewDepth; }
// The screen uv of a view-space point (the inverse of meScreenViewPosition).
float2 meScreenViewToUv(float3 p, float4 uvToView) { return ((p.xy / -p.z - uvToView.zw) / uvToView.xy) * 0.5 + 0.5; }

// ------------------------------------------------------------------------------ reprojection
// The uv a point had in the previous frame (prevViewProj: last frame's world -> clip, columns).
// Points that did not move (screen-space effects do not know how a sample moved).
// prevDepthW: the point's view depth in the previous frame (clip w).
float2 meScreenPrevUv(float3 positionWS, float4x4 prevViewProj, out float prevDepthW)
{
    float4 c = mul(prevViewProj, float4(positionWS, 1.0));
    prevDepthW = c.w;
    return c.xy / max(c.w, 1e-6) * 0.5 + 0.5;  // (Vulkan clip space: y down, like the textures)
}

// The uv of a pixel in the previous frame from the motion vectors (uv units, this frame - last frame).
float2 meScreenReproject(float2 uv, float2 motion) { return uv - motion; }

// How much a history texel at the reprojected position can be trusted (0..1): depths relative to each
// other (5% plus a bit for far, grazing surfaces), normals within ~25 degrees.
float meScreenHistoryWeight(float depthNow, float depthPrev, float3 normalNow, float3 normalPrev)
{
    float dz = abs(depthNow - depthPrev) / max(depthNow, 1e-3);
    float wz = saturate(1.0 - dz * 20.0);
    float wn = saturate((dot(normalNow, normalPrev) - 0.9) * 10.0);
    return wz * wn;
}

// The 4 texels around a uv of an image of `size` texels (bilinear footprint): the top-left texel and
// the weights of (0,0), (1,0), (0,1), (1,1).
void meScreenBilinear(float2 uv, float2 size, out int2 texel, out float4 weights)
{
    float2 p = uv * size - 0.5;
    float2 f = frac(p);
    texel = int2(floor(p));
    weights = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
}
static const int2 ME_SCREEN_TAP[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };

// The same on a low-resolution image whose texel t holds full-resolution pixel t x divisor (the top-left of its
// block: what the screen-space GI traces), not the block's center: uv in the full resolution's [0, 1]. (With the
// center assumed, every reprojection moved the history by a quarter texel: it crept, smeared and swirled.)
void meScreenBilinearLow(float2 uv, float2 fullSize, float divisor, out int2 texel, out float4 weights)
{
    float2 p = (uv * fullSize - 0.5) / divisor;
    float2 f = frac(p);
    texel = int2(floor(p));
    weights = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
}

// ------------------------------------------------------------------------------ bilateral upsampling
// The weight of one low-resolution texel for a full-resolution point: bilinear x depth (relative) x
// normal. depthSharpness: how fast the weight falls with the relative depth difference.
float meScreenBilateralWeight(float bilinear, float depthFull, float depthLow, float3 normalFull, float3 normalLow, float depthSharpness)
{
    float dz = abs(depthFull - depthLow) / max(depthFull, 1e-3);
    float wn = pow(saturate(dot(normalFull, normalLow)), 8.0);
    return bilinear * exp(-dz * depthSharpness) * max(wn, 1e-3);
}

// ------------------------------------------------------------------------------ normals
// Octahedral encoding of a unit vector into 0..1 (two channels of an RGBA8 texture).
float2 meOctEncode(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}
float3 meOctDecode(float2 e)
{
    e = e * 2.0 - 1.0;
    float3 n = float3(e, 1.0 - abs(e.x) - abs(e.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0.0 ? -t : t, n.y >= 0.0 ? -t : t);
    return normalize(n);
}

// A normal rebuilt from view-space positions of a pixel and its neighbors (pixels the prepass left
// without a normal: alpha-clipped surfaces). Of each pair of neighbors the nearer one in depth, so the
// normal does not bend over an edge. Returns a view-space normal facing the camera.
float3 meScreenNormalFromPositions(float3 p, float3 left, float3 right, float3 up, float3 down)
{
    // (at the edge of the picture a neighbor is the pixel itself: no direction to take from it)
    const float4 way = float4(right.z, left.z, down.z, up.z) - p.z;
    const bool4 none = bool4(all(right == p), all(left == p), all(down == p), all(up == p));
    const float4 far = select(none, 1e30, abs(way));
    float3 dx = far.x < far.y ? right - p : p - left;
    float3 dy = far.z < far.w ? down - p : p - up;
    float3 n = cross(dy, dx);
    if (!(dot(n, n) > 1e-30))
        return normalize(-p);
    n = normalize(n);
    return dot(n, -p) < 0.0 ? -n : n;
}

// ------------------------------------------------------------------------------ YCoCg
float3 meRgbToYCoCg(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 meYCoCgToRgb(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
