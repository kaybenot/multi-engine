// Reflections of surfaces whose roughness the G-buffer knows (src/ScreenEffects.cpp: recordReflections, docs/design/reflections.md):
// what the rays of csSSR (and of an extension that traces them) found becomes the light a surface reflects.
//
// A rough surface reflects light from a wide cone. csSSR sends one ray per texel and frame somewhere into it, so each texel knows
// one place of what it reflects, or none. Here the rays of the surface around it and those of the frames before are averaged: the light and
// how much of the cone the screen knows, both together, so a bright place that few rays find counts for as much as it is.
//
//   outLight  rgb = the light, w = -(2 + confidence) (me_lighting.slang: meReflectionsResolve), or a ray's texel as it is, for what the
//             prepass drew (its roughness is not known)
//   outState  x = how many frames are in it, y = view depth: whether the next frame may go on with it, z = the confidence once more:
//             next to 2 a half float has steps of 0.002, more than a frame changes, and a few rays' light would never fade again,
//             w = the footprint of what is reflected (screenfx.slang csSSR), 0 = no ray found anything yet
//
// csReflectionsFilter averages the result once more around each texel, for the materials (section 8 of the design).
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"

struct ReflectionParams
{
    float4 invViewProj[4];
    float4 viewProj[4];
    float4 prevViewProj[4];  // last frame, without jitter
    float4 camera;           // xyz = position, w = focal length in pixels (full resolution)
    float4 target;           // xy = this pass's size, zw = 1 / size
    float4 source;           // xy = full resolution, zw = 1 / size
    float4 params;           // x = frame, y = 1 there are motion vectors, z = this frame's pre-exposure over the last one's (0: no history), w = last mip of the picture
    float4 params1;          // x = this frame's pre-exposure over the picture's, y = how many texels around each one are averaged, z = pixels per texel, w = as y, for csReflectionsFilter
    float4 params2;          // x = 1: `normals` has one for each texel (smoothness.slang csKnownNormals), not for each pixel
};
[[vk::binding(0, 0)]] ConstantBuffer<ReflectionParams> rp;
[[vk::binding(1, 0)]] Texture2D<float4> depthTexture;
[[vk::binding(2, 0)]] Texture2D<float4> normals;
[[vk::binding(3, 0)]] Texture2D<float4> rays;       // csSSR's, or an extension's; csReflectionsFilter: the light of csReflections
[[vk::binding(4, 0)]] Texture2D<float4> picture;    // last frame's image with mips
[[vk::binding(5, 0)]] Texture2D<float4> lastLight;
[[vk::binding(6, 0)]] Texture2D<float4> lastState;
[[vk::binding(7, 0)]] Texture2D<float4> motion;     // csReflectionsFilter: the state of csReflections
[[vk::binding(9, 0)]] SamplerState linearSampler;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outLight;
[[vk::binding(12, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outState;

float4x4 rpColumns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}
int2 rpPixel(int2 texel) { return int2(clamp((float2(texel) + 0.5) * rp.target.zw, 0.0, 0.9999) * rp.source.xy); }  // (the pixel csSSR started from)
float4 rpNormal(int2 texel) { return normals.Load(int3(rp.params2.x > 0.5 ? texel : rpPixel(texel), 0)); }
float3 rpWorld(int2 pixel, float depth)
{
    float4 p = mul(rpColumns(rp.invViewProj), float4((float2(pixel) + 0.5) * rp.source.zw * 2.0 - 1.0, depth, 1.0));
    return p.xyz / p.w;
}
// How far the points of other pixels lie off the plane through a point: the matrix and the plane in one, so that each of them costs two dots.
struct RpPlane
{
    float4 off, w;  // of a point of the depth buffer (x, y, depth, 1): off / w = its distance from the plane, 1 / w = its view depth
    float4 seen;    // the same from a view depth instead: view depth * dot(xyz, (x, y, 1)) + w
};
RpPlane rpPlane(float3 p, float3 n)
{
    const float4x4 m = rpColumns(rp.invViewProj);
    RpPlane plane;
    plane.off = mul(float4(n, -dot(n, p)), m);
    plane.w = m[3];
    plane.seen.w = abs(plane.w.z) > 1e-12 ? plane.off.z / plane.w.z : 0.0;
    plane.seen.xyz = plane.off.xyw - plane.seen.w * plane.w.xyw;
    return plane;
}
float2 rpClip(int2 pixel) { return (float2(pixel) + 0.5) * rp.source.zw * 2.0 - 1.0; }
float rpOff(RpPlane plane, int2 pixel, float depth)
{
    const float4 at = float4(rpClip(pixel), depth, 1.0);
    return dot(plane.off, at) / dot(plane.w, at);
}
float rpOffSeen(RpPlane plane, int2 pixel, float viewDepth) { return viewDepth * dot(plane.seen.xyz, float3(rpClip(pixel), 1.0)) + plane.seen.w; }
float rpLuminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// How much a ray counts: what is many times brighter than white (a sunny wall seen from a dark room) counts for less, or the few rays that find
// it would flicker. Everything else counts in full, so that a wall is as bright in the floor as it should be.
float rpWeight(float4 found) { return 1.0 / (1.0 + max(rpLuminance(found.rgb) - 4.0, 0.0) * 0.25); }

// The picture where a ray hit, blurred by the cone of a smooth surface. Beside the thing it hit the picture shows others, nearer or farther: a
// neon tube in front of the road. Blurred over the edge between them the road beside the tube took its light, a red line through every
// window that mirrored the road. The picture's alpha is its view depth: where the blurred depth is not the hit's, the blur took something else.
float3 rpBlurred(float2 uv, float mip)
{
    const float depth = picture.Load(int3(int2(clamp(uv, 0.0, 0.9999) * rp.source.xy), 0)).a, tolerance = 0.02 + 0.01 * depth;
    float4 found = picture.SampleLevel(linearSampler, uv, mip);
    for (int i = 0; i < 6 && mip > 0.0 && abs(found.a - depth) > tolerance; ++i)
    {
        mip = max(mip - 1.0, 0.0);
        found = picture.SampleLevel(linearSampler, uv, mip);
    }
    return found.rgb;
}

// What one ray found: rgb = its light times its confidence, a = the confidence.
float4 rpRay(float4 hit, float alpha)
{
    if (hit.w < 0.0)  // the light itself: a mirror's ray, so only where the surface is one
    {
        const float w = saturate(-hit.w) * (1.0 - saturate((alpha - 0.1) / 0.15));
        return float4(hit.rgb * w, w);
    }
    if (hit.w <= 0.0)
        return 0.0;
    // (as far as the rays are spread over the cone themselves the picture is blurred only by what lies between them, else by the cone)
    const float spread = meReflectionSpread(alpha);
    const float mip = clamp(log2(max(hit.z * alpha * lerp(1.0, 0.25, spread), 1.0)), 0.0, rp.params.w);
    const float3 light = spread < 1.0 ? rpBlurred(hit.xy, mip) : picture.SampleLevel(linearSampler, hit.xy, mip).rgb;
    return float4(min(light * rp.params1.x, 60000.0) * hit.w, hit.w);
}

// How rough a surface looks at the size of a texel: a smooth one whose normals differ from texel to texel (rings of rain in a puddle, the grain of
// a lacquer) reflects the cone of a rougher one there. Single rays that found a neon tube in it were dots beside the tube's
// picture. A still puddle stays a mirror. (Normals much farther apart are an edge, not the grain of one surface.)
float rpRoughness(int2 texel, float4 normal, float3 n, float alpha)
{
    if (alpha > 0.1)
        return alpha;
    float apart = 0.0, count = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        const int2 t = clamp(texel + int2(i < 2 ? i * 2 - 1 : 0, i < 2 ? 0 : i * 2 - 5), int2(0, 0), int2(rp.target.xy) - 1);
        const float4 m = rpNormal(t);
        const float3 off = normalize(m.xyz * 2.0 - 1.0) - n;
        const float d = dot(off, off);
        if (abs(m.a - normal.a) > 0.15 || d > 0.2)
            continue;
        apart += d;
        count += 1.0;
    }
    return sqrt(alpha * alpha + min(0.3 * apart / max(count, 1.0), 0.04));  // (a part of it: the rays' own normals are averaged, screenfx.slang fxTexelNormal)
}

// Where around a texel other rays of the same surface say something about its reflection: an ellipse, as long as a share of the cone is wide in the
// picture. A mirror's picture is drawn out by roughness along the surface's normal on the screen, and seen at a shallow angle far less across it
// (a lamp in a wet road: a streak). So a wide reflection is averaged over many rays, and one that touches the surface stays sharp.
struct RpKernel
{
    float2 along, across;  // texels
    float reach;           // the length of the longer one
};
RpKernel rpKernel(int2 pixel, float3 p, float3 n, float viewDepth, float alpha, float footprint, float share, float least, float most)
{
    // (where no ray found anything yet: as if it were as far as the surface itself is from the camera)
    const float wide = footprint > 0.0 ? footprint : 0.5 * rp.camera.w;
    RpKernel k;
    k.reach = clamp(share * wide * alpha / rp.params1.z, least, most);
    const float4 c = mul(rpColumns(rp.viewProj), float4(p + n * (0.05 * viewDepth), 1.0));
    const float2 up = (c.xy / max(c.w, 1e-5) * 0.5 + 0.5) * rp.source.xy - (float2(pixel) + 0.5);
    const float size = length(up), facing = saturate(dot(n, normalize(rp.camera.xyz - p)));
    const float2 way = size > 1e-3 ? up / size : float2(0.0, 1.0);
    k.along = way * k.reach;
    k.across = float2(-way.y, way.x) * min(max(k.reach * clamp(2.5 * facing, 0.35, 1.0), least), k.reach);
    return k;
}
// The i-th of `count` places in it, turned by an angle.
int2 rpPlace(int2 texel, RpKernel k, int i, int count, float turn)
{
    const float angle = turn + float(i) * 2.3999632, r = sqrt((float(i) + 0.7) / float(count));
    return texel + int2(round(k.along * (cos(angle) * r) + k.across * (sin(angle) * r)));
}
float rpTurn(int2 texel, float frame) { return 6.2831853 * frac(52.9829189 * frac(dot(float2(texel) + frame * 5.588238, float2(0.06711056, 0.00583715)))); }

[shader("compute")]
[numthreads(8, 8, 1)]
void csReflections(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(rp.target.xy)))
        return;
    const int2 texel = int2(id.xy), pixel = rpPixel(texel), size = int2(rp.target.xy);
    const float depth = depthTexture.Load(int3(pixel, 0)).r;
    const float4 normal = rpNormal(texel), own = rays.Load(int3(texel, 0));
    // the sky, a surface of unknown roughness, or one too rough for reflections (csSSR sent no ray)
    if (meDepthIsFar(depth) || normal.a <= 1.0 || (own.w == 0.0 && own.z < 0.0))
    {
        outLight.Store(id.xy, own);
        outState.Store(id.xy, 0);
        return;
    }
    const float perceptual = saturate(2.0 - normal.a), alpha = perceptual * perceptual;
    const float3 n = normalize(normal.xyz * 2.0 - 1.0), p = rpWorld(pixel, depth);
    const float viewDepth = mul(rpColumns(rp.viewProj), float4(p, 1.0)).w;

    const float seenAlpha = rpRoughness(texel, normal, n, alpha);

    // the rays of the surface around this place: it reflects nearly the same cone there
    const float4 center = rpRay(own, alpha);
    float weights = rpWeight(center);
    float4 sum = center * weights;
    float footprint = own.w > 0.0 ? own.z * own.w : 0.0, footprints = max(own.w, 0.0);
    if (seenAlpha > 0.026)
    {
        // how far away what it reflects is: as the last frame saw it, or this texel's ray
        float seen = own.w > 0.0 ? own.z : 0.0;
        if (rp.params.z > 0.0)
        {
            float unused;
            const float2 uv = (float2(pixel) + 0.5) * rp.source.zw;
            const float2 last = rp.params.y > 0.5 ? uv - motion.Load(int3(pixel, 0)).xy : meScreenPrevUv(p, rpColumns(rp.prevViewProj), unused);
            const float kept = all(last >= 0.0) && all(last < 1.0) ? lastState.Load(int3(int2(last * rp.target.xy), 0)).w : 0.0;
            seen = kept > 0.0 ? kept : seen;
        }
        const RpKernel k = rpKernel(pixel, p, n, viewDepth, seenAlpha, seen, 0.35, 1.5, 12.0);
        const float turn = rpTurn(texel, rp.params.x), tolerance = 0.006 * viewDepth + 0.01;
        const RpPlane plane = rpPlane(p, n);
        const int count = int(rp.params1.y);
        for (int i = 0; i < count; ++i)
        {
            const int2 t = rpPlace(texel, k, i, count, turn);
            if (any(t < 0) || any(t >= size) || all(t == texel))
                continue;
            const int2 q = rpPixel(t);
            const float4 m = rpNormal(t);
            if (m.a <= 1.0)
                continue;
            const float off = rpOff(plane, q, depthTexture.Load(int3(q, 0)).r) / tolerance;
            const float4 hit = rays.Load(int3(t, 0)), found = rpRay(hit, alpha);
            const float w = exp(-off * off) * saturate(dot(normalize(m.xyz * 2.0 - 1.0), n) * 2.0 - 0.6) * rpWeight(found);
            sum += found * w;
            weights += w;
            if (hit.w > 0.0)
            {
                footprint += hit.z * hit.w * w;
                footprints += hit.w * w;
            }
        }
    }
    float4 now = sum / max(weights, 1e-4);

    // the frames before: a smooth surface's picture stands behind it like a mirror's, a rough one's light stays on it
    float frames = 0.0, far = footprints > 0.0 ? footprint / footprints : 0.0;
    const float most = 1.0 + 15.0 * saturate((seenAlpha - 0.01) / 0.12);
    if (rp.params.z > 0.0 && most > 1.0)
    {
        const float2 uv = (float2(pixel) + 0.5) * rp.source.zw;
        float before;
        float2 last = meScreenPrevUv(p, rpColumns(rp.prevViewProj), before);
        // A surface that moved by itself (more than the jitter, up to a pixel) takes its reflections along: how the world would have moved
        // behind a mirror that stands still says nothing about them, and it was at another depth. In a car the camera sits in, it was at the
        // same one.
        float moves = 0.0, beforeMoved = before;
        if (rp.params.y > 0.5)
        {
            const float2 moved = uv - motion.Load(int3(pixel, 0)).xy;
            moves = saturate(length((moved - last) * rp.source.xy) - 1.0);
            beforeMoved = moves > 0.0 ? viewDepth : before;
            last = moved;
        }
        if (footprints > 0.0)
        {
            const float f = footprint / footprints, away = f * viewDepth / max(rp.camera.w - f, 0.02 * rp.camera.w);
            float unused;
            const float2 still = meScreenPrevUv(p, rpColumns(rp.prevViewProj), unused);
            const float2 mirrored = meScreenPrevUv(p + normalize(p - rp.camera.xyz) * min(away, 500.0), rpColumns(rp.prevViewProj), unused);
            last += (mirrored - still) * ((1.0 - smoothstep(0.02, 0.2, seenAlpha)) * (1.0 - moves));
        }
        int2 from;
        float4 bilinear;
        last += (float2(texel) + 0.5) * rp.target.zw - uv;  // (from the middle of the texel, not of its pixel: at rest it is the same texel)
        meScreenBilinear(last, rp.target.xy, from, bilinear);
        float4 kept = 0.0;
        float known = 0.0, keptFar = 0.0, farKnown = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            const int2 t = from + ME_SCREEN_TAP[i];
            if (any(t < 0) || any(t >= size))
                continue;
            const float4 light = lastLight.Load(int3(t, 0)), state = lastState.Load(int3(t, 0));
            if (state.x <= 0.0 || (abs(state.y - before) > 0.05 * before + 0.02 && abs(state.y - beforeMoved) > 0.05 * beforeMoved + 0.02))
                continue;
            const float w = bilinear[i], confidence = state.z;
            kept += float4(light.rgb * (rp.params.z * confidence), confidence) * w;
            frames += state.x * w;
            known += w;
            keptFar += state.w * w;
            farKnown += state.w > 0.0 ? w : 0.0;
        }
        if (known > 0.05)
        {
            kept /= known;
            frames = min(frames / known, most - 1.0);
            now = lerp(kept, now, 1.0 / (frames + 1.0));
            if (farKnown > 0.0)
                far = far > 0.0 ? lerp(keptFar / farKnown, far, 1.0 / (frames + 1.0)) : keptFar / farKnown;
        }
        else
            frames = 0.0;
    }
    const float3 light = now.a > 1e-4 ? now.rgb / now.a : float3(0, 0, 0);
    outLight.Store(id.xy, float4(min(light, 60000.0), -(2.0 + saturate(now.a))));
    outState.Store(id.xy, float4(frames + 1.0, viewDepth, saturate(now.a), far));
}

// The light of csReflections around each texel, over a part of the cone it reflects as wide as the first average's or a little wider. Few rays
// find a neon sign at the edge of its reflection: over 16 frames they were still single dots that came and went.
[shader("compute")]
[numthreads(8, 8, 1)]
void csReflectionsFilter(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(rp.target.xy)))
        return;
    const int2 texel = int2(id.xy), pixel = rpPixel(texel), size = int2(rp.target.xy);
    const float4 own = rays.Load(int3(texel, 0)), state = motion.Load(int3(texel, 0));
    const float4 normal = rpNormal(texel);
    const float perceptual = saturate(2.0 - normal.a), alpha = perceptual * perceptual;
    const float3 n = normalize(normal.xyz * 2.0 - 1.0);
    const float seenAlpha = own.w > -1.5 ? 0.0 : rpRoughness(texel, normal, n, alpha);
    if (seenAlpha <= 0.026)
    {
        outLight.Store(id.xy, own);
        return;
    }
    const float3 p = rpWorld(pixel, depthTexture.Load(int3(pixel, 0)).r);
    const RpKernel k = rpKernel(pixel, p, n, state.y, seenAlpha, state.w, 0.5, 1.0, 20.0);
    const float turn = rpTurn(texel, 0.0), tolerance = 0.006 * state.y + 0.01;
    const RpPlane plane = rpPlane(p, n);
    float weights = 1.0;
    float4 sum = float4(own.rgb * state.z, state.z);
    const int count = int(rp.params1.w);
    for (int i = 0; i < count; ++i)
    {
        const int2 t = rpPlace(texel, k, i, count, turn);
        if (any(t < 0) || any(t >= size) || all(t == texel))
            continue;
        const float4 light = rays.Load(int3(t, 0));
        const int2 q = rpPixel(t);
        const float4 m = rpNormal(t);
        if (light.w > -1.5 || abs(m.a - normal.a) > 0.15)
            continue;
        const float4 other = motion.Load(int3(t, 0));  // (its view depth is kept there: the depth buffer need not be read again)
        const float confidence = other.z, off = rpOffSeen(plane, q, other.y) / tolerance;
        const float w = exp(-off * off) * saturate(dot(normalize(m.xyz * 2.0 - 1.0), n) * 2.0 - 0.6) * (1.0 - 0.6 * (float(i) + 0.7) / float(count));
        sum += float4(light.rgb * confidence, confidence) * w;
        weights += w;
    }
    sum /= weights;
    outLight.Store(id.xy, float4(sum.a > 1e-4 ? sum.rgb / sum.a : float3(0, 0, 0), -(2.0 + saturate(sum.a))));
}
