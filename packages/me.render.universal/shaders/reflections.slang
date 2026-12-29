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
//             next to 2 a half float has steps of 0.002, more than a frame changes, and a few rays' light would never fade again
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
    float4 params1;          // x = this frame's pre-exposure over the picture's
};
[[vk::binding(0, 0)]] ConstantBuffer<ReflectionParams> rp;
[[vk::binding(1, 0)]] Texture2D<float4> depthTexture;
[[vk::binding(2, 0)]] Texture2D<float4> normals;
[[vk::binding(3, 0)]] Texture2D<float4> rays;       // csSSR's, or an extension's
[[vk::binding(4, 0)]] Texture2D<float4> picture;    // last frame's image with mips
[[vk::binding(5, 0)]] Texture2D<float4> lastLight;
[[vk::binding(6, 0)]] Texture2D<float4> lastState;
[[vk::binding(7, 0)]] Texture2D<float4> motion;
[[vk::binding(9, 0)]] SamplerState linearSampler;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outLight;
[[vk::binding(12, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outState;

float4x4 rpColumns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}
int2 rpPixel(int2 texel) { return int2(clamp((float2(texel) + 0.5) * rp.target.zw, 0.0, 0.9999) * rp.source.xy); }  // (the pixel csSSR started from)
float3 rpWorld(int2 pixel, float depth)
{
    float4 p = mul(rpColumns(rp.invViewProj), float4((float2(pixel) + 0.5) * rp.source.zw * 2.0 - 1.0, depth, 1.0));
    return p.xyz / p.w;
}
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
    const float mip = clamp(log2(max(hit.z * alpha * lerp(1.0, 0.12, spread), 1.0)), 0.0, rp.params.w);
    const float3 light = spread < 1.0 ? rpBlurred(hit.xy, mip) : picture.SampleLevel(linearSampler, hit.xy, mip).rgb;
    return float4(min(light * rp.params1.x, 60000.0) * hit.w, hit.w);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csReflections(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(rp.target.xy)))
        return;
    const int2 texel = int2(id.xy), pixel = rpPixel(texel), size = int2(rp.target.xy);
    const float depth = depthTexture.Load(int3(pixel, 0)).r;
    const float4 normal = normals.Load(int3(pixel, 0)), own = rays.Load(int3(texel, 0));
    if (meDepthIsFar(depth) || normal.a <= 1.0)  // the sky, or a surface of unknown roughness
    {
        outLight.Store(id.xy, own);
        outState.Store(id.xy, 0);
        return;
    }
    const float perceptual = saturate(2.0 - normal.a), alpha = perceptual * perceptual;
    const float3 n = normalize(normal.xyz * 2.0 - 1.0), p = rpWorld(pixel, depth);
    const float viewDepth = mul(rpColumns(rp.viewProj), float4(p, 1.0)).w;

    // the rays of the surface around this place: it reflects nearly the same cone there
    const float4 center = rpRay(own, alpha);
    float weights = rpWeight(center);
    float4 sum = center * weights;
    float footprint = own.w > 0.0 ? own.z * own.w : 0.0, footprints = max(own.w, 0.0);
    const float radius = 8.0 * saturate((alpha - 0.01) / 0.25);
    if (radius > 0.5)
    {
        const float turn = 6.2831853 * frac(52.9829189 * frac(dot(float2(texel) + rp.params.x * 5.588238, float2(0.06711056, 0.00583715))));
        const float tolerance = 0.006 * viewDepth + 0.01;
        for (int i = 0; i < 8; ++i)
        {
            const float angle = turn + float(i) * 2.3999632, r = radius * sqrt((float(i) + 0.7) / 8.0);
            const int2 t = texel + int2(round(float2(cos(angle), sin(angle)) * r));
            if (any(t < 0) || any(t >= size) || all(t == texel))
                continue;
            const int2 q = rpPixel(t);
            const float4 m = normals.Load(int3(q, 0));
            if (m.a <= 1.0)
                continue;
            const float off = dot(rpWorld(q, depthTexture.Load(int3(q, 0)).r) - p, n) / tolerance;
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
    float frames = 0.0;
    const float most = 1.0 + 15.0 * saturate((alpha - 0.01) / 0.12);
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
            last += (mirrored - still) * ((1.0 - smoothstep(0.02, 0.2, alpha)) * (1.0 - moves));
        }
        int2 from;
        float4 bilinear;
        last += (float2(texel) + 0.5) * rp.target.zw - uv;  // (from the middle of the texel, not of its pixel: at rest it is the same texel)
        meScreenBilinear(last, rp.target.xy, from, bilinear);
        float4 kept = 0.0;
        float known = 0.0;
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
        }
        if (known > 0.05)
        {
            kept /= known;
            frames = min(frames / known, most - 1.0);
            now = lerp(kept, now, 1.0 / (frames + 1.0));
        }
        else
            frames = 0.0;
    }
    const float3 light = now.a > 1e-4 ? now.rgb / now.a : float3(0, 0, 0);
    outLight.Store(id.xy, float4(min(light, 60000.0), -(2.0 + saturate(now.a))));
    outState.Store(id.xy, float4(frames + 1.0, viewDepth, saturate(now.a), 0));
}
