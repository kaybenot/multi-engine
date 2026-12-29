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

// ------------------------------------------------------------------------------ reflections
// How much of the cone a surface of this roughness (GGX alpha) reflects is covered by rays into its parts (screenfx.slang csSSR), which
// reflections.slang averages: all of a rough surface's. The cone of a smooth one is narrow and its reflection has to follow at once what
// moves in it, so there is little to average with: glass showed single rays, red grains in place of a red car. It gets the mirror's ray, and
// the picture is blurred by its cone instead.
float meReflectionSpread(float alpha) { return smoothstep(0.015, 0.08, alpha); }

// How much a history texel at the reprojected position can be trusted (0..1): depths relative to each
// other (5% plus a bit for far, grazing surfaces), and normals: fully within ~25 degrees, not at all from 60 on. (With less
// tolerance the folds of a curtain, which a low resolution samples elsewhere every frame, lost their history in motion.)
float meScreenHistoryWeight(float depthNow, float depthPrev, float3 normalNow, float3 normalPrev)
{
    float dz = abs(depthNow - depthPrev) / max(depthNow, 1e-3);
    float wz = saturate(1.0 - dz * 20.0);
    float wn = saturate((dot(normalNow, normalPrev) - 0.5) * 2.5);
    return wz * wn;
}

// The light of one place (luminance harmonics) taken over by another that faces a little elsewhere: a texel further around a column, on the
// other side of an edge. Light that comes from in front of the one can come from behind the other. Taken as it is, the brightness counts
// there and the light does not: the shaded sides of columns went black, a little more with every frame the camera turned. As far as it
// would come from too low, it turns with the surface. Not between leaves, which face all ways and share the light around them.
float4 meScreenCarryLight(float4 sh, float3 from, float3 to)
{
    const float least = min(dot(sh.yzw, from), 0.4 * sh.x), is = dot(sh.yzw, to), alike = dot(from, to);
    if (least <= 0.0 || is >= least || alike <= 0.2)
        return sh;
    const float3 both = from + to;
    const float3 turned = sh.yzw - both * (dot(both, sh.yzw) / (1.0 + alike)) + to * (2.0 * dot(from, sh.yzw));
    return float4(sh.x, lerp(sh.yzw, turned, saturate(1.0 - is / least) * smoothstep(0.2, 0.6, alike)));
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

// The difference to the neighbor nearer in depth. At the edge of the picture a neighbor is the pixel itself (callers clamp it to the
// picture): its difference of zero would always win and leave no normal at all.
float3 meScreenNearerStep(float3 p, float3 before, float3 after)
{
    float3 a = after - p, b = p - before;
    if (dot(a, a) == 0.0)
        return b;
    return dot(b, b) == 0.0 || abs(a.z) < abs(b.z) ? a : b;
}

// A normal rebuilt from view-space positions of a pixel and its neighbors (pixels the prepass left
// without a normal). Of each pair of neighbors the nearer one in depth, so the
// normal does not bend over an edge. Returns a view-space normal facing the camera.
float3 meScreenNormalFromPositions(float3 p, float3 left, float3 right, float3 up, float3 down)
{
    float3 n = cross(meScreenNearerStep(p, up, down), meScreenNearerStep(p, left, right));
    float size = length(n);
    if (!(size > 0.0))
        return normalize(-p);
    n /= size;
    return dot(n, -p) < 0.0 ? -n : n;
}

// The same from the depth pyramid (mip 0) at a full-resolution pixel whose view-space position is p. full: xy = the picture's size, zw = 1 / it.
float3 meScreenDepthNormal(Texture2D<float4> pyramid, int2 pixel, float3 p, float4 uvToView, float4 full)
{
    float3 around[4];
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    for (int i = 0; i < 4; ++i)
    {
        int2 q = clamp(pixel + offsets[i], int2(0, 0), int2(full.xy) - 1);
        around[i] = meScreenViewPosition((float2(q) + 0.5) * full.zw, pyramid.Load(int3(q, 0)).r, uvToView);
    }
    return meScreenNormalFromPositions(p, around[0], around[1], around[2], around[3]);
}

// The same where the normals are drawn too, kept on the pixel's own side of an edge: of two neighbors the nearer one in depth can be the one
// around the corner (a floor seen at a grazing angle goes away faster than the wall below it), and with one of each side the plane lay
// halfway between the two. A neighbor that faces quite another way only counts when both do. And the plane of three pixels side by side is off
// by as much as their depths are rounded: it is taken halfway to the normal drawn there, which has only its bumps wrong. World space.
float3 meScreenDrawnPlane(Texture2D<float4> pyramid, Texture2D<float4> normals, int2 pixel, float3 p, float4 uvToView, float4 full, float4x4 invView)
{
    const float4 own = normals.Load(int3(pixel, 0));
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float3 around[4];
    bool same[4];
    for (int i = 0; i < 4; ++i)
    {
        const int2 q = clamp(pixel + offsets[i], int2(0, 0), int2(full.xy) - 1);
        around[i] = meScreenViewPosition((float2(q) + 0.5) * full.zw, pyramid.Load(int3(q, 0)).r, uvToView);
        const float4 its = normals.Load(int3(q, 0));
        same[i] = any(q != pixel) && (own.a < 0.5 || (its.a > 0.5 && dot(normalize(own.xyz * 2.0 - 1.0), normalize(its.xyz * 2.0 - 1.0)) > 0.7));
    }
    for (int k = 0; k < 4; k += 2)
        if (same[k] != same[k + 1])
            around[same[k] ? k + 1 : k] = p;  // (left out: meScreenNearerStep)
    const float3 plane = normalize(mul(invView, float4(meScreenNormalFromPositions(p, around[0], around[1], around[2], around[3]), 0.0)).xyz);
    if (own.a < 0.5)
        return plane;
    const float3 its = normalize(own.xyz * 2.0 - 1.0);
    return normalize(its + plane * smoothstep(0.0, 0.5, dot(plane, its)));
}

// The world normal of the surface a low-resolution texel stands for: the mean of 4 x 4 pixels of the normal texture (a: 0 = none),
// `spacing` pixels apart, on the plane the depth describes at `pixel`. After a deferred base pass that texture holds the normals *after* the
// normal map: one pixel is one thread of a woven cloth, neighboring texels looked like different surfaces, and neither filters nor
// histories nor upsampling mixed them (squares that flickered).
float3 meScreenSurfaceNormal(Texture2D<float4> pyramid, Texture2D<float4> normals, int2 pixel, float depth, float spacing, float4 uvToView, float4 full,
                             float4x4 invView)
{
    float3 p0 = meScreenViewPosition((float2(pixel) + 0.5) * full.zw, depth, uvToView);
    const float3 planeWS = meScreenDrawnPlane(pyramid, normals, pixel, p0, uvToView, full, invView);
    const float3 plane = mul(planeWS, (float3x3)invView);  // (view space)
    float3 sum = 0, near = 0, beside = 0;
    float onPlane = 0.0, count = 0.0, others = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        int2 q = pixel + int2(round((float2(i & 3, i >> 2) - 1.5) * spacing));
        if (any(q < 0) || any(q >= int2(full.xy)))
            continue;
        float4 n = normals.Load(int3(q, 0));
        if (n.a < 0.5)
            continue;
        float3 pq = meScreenViewPosition((float2(q) + 0.5) * full.zw, pyramid.Load(int3(q, 0)).r, uvToView);
        float3 facing = normalize(n.xyz * 2.0 - 1.0);
        // (Not from around a corner: a pixel or two past the edge is still close to the plane, and the normal of a place beside it came
        // out halfway between the two sides. Light then went around the edge from the side in the sun, a texel further with every frame)
        float w = exp(-abs(dot(plane, pq - p0)) / max(depth, 1e-3) * 200.0) * smoothstep(0.1, 0.6, dot(planeWS, facing));
        sum += facing * w;
        float close = saturate(1.0 - abs(pq.z - p0.z) / max(depth, 1e-3) * 10.0);
        near += facing * close;
        const float other = close * (1.0 - w) * (1.0 - smoothstep(0.8, 0.95, dot(planeWS, facing)));  // (the road below a kerb faces as its top does)
        beside += facing * other;
        others += other;
        onPlane += w * close;
        count += close;
    }
    float3 own = dot(sum, sum) > 1e-4 ? normalize(sum) : planeWS;
    // Leaves: hardly anything around the pixel lies in one plane. The mean of all of them then stands for the texel, whichever leaf it
    // meets: the next frame it is another one, and the light was collected anew for that one's normal (a tree that glittered).
    // (What is beside the plane faces one way at the edge of a wall, and all ways among leaves. Taken for leaves, every edge had a row of texels
    // that faced halfway between its two sides: dark dots, which a moving camera drew out into streaks.)
    float ragged = 1.0 - smoothstep(0.3, 0.6, onPlane / max(count, 1.0));
    ragged *= 1.0 - smoothstep(0.92, 0.99, length(beside) / max(others, 1e-3));
    if (ragged <= 0.0 || dot(near, near) < 1e-4)
        return own;
    return normalize(lerp(own, normalize(near), ragged) + own * 1e-3);
}

// ------------------------------------------------------------------------------ YCoCg
float3 meRgbToYCoCg(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 meYCoCgToRgb(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// Two numbers per pixel and frame that spread evenly over neighbors and frames together: Roberts' R2 sequence along a
// Hilbert curve (as in XeGTAO).
float2 meScreenSequence(uint2 pixel, uint frame)
{
    uint x = pixel.x & 63u, y = pixel.y & 63u, along = 0;
    for (uint side = 32u; side > 0u; side >>= 1u)
    {
        const uint right = (x & side) != 0 ? 1u : 0u, up = (y & side) != 0 ? 1u : 0u;
        along += side * side * ((3u * right) ^ up);
        if (up == 0)
        {
            if (right == 1)
            {
                x = 63u - x;
                y = 63u - y;
            }
            const uint t = x;
            x = y;
            y = t;
        }
    }
    const uint n = along + 288u * (frame & 1023u);
    // in whole numbers: a float has too few digits left for the fraction of a large one
    return float2(uint2(3242174889u, 2447445414u) * n) * (1.0 / 4294967296.0);
}
