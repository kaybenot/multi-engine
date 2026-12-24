// Screen-space passes for the main light's shadows (src/ScreenEffects.cpp), on PostProcess's
// descriptor layout (docs/design/shadows-gi.md §3):
//   csDepthRange       the nearest and farthest depth the camera sees (the background excluded),
//                      reduced into two uints of a buffer the CPU reads a couple of frames later:
//                      the shadow cascades then cover only that range (ShadowSettings::fitToDepth)
//   csContactShadows   a short ray from every pixel towards the sun, marched through the depth
//                      buffer: the small, sharp shadows the cascades are too coarse for. Materials
//                      read the result (frame set binding 20) and take min(cascades, contact).
#include "me_tier.slang"
#include "me_depth.slang"

struct ShadowFxParams
{
    float4 invViewProj[4];  // this frame (jittered: what drew the depth)
    float4 viewProj[4];
    float4 view[4];         // world -> view (camera space: -z forward)
    float4 camera;          // xyz = position
    float4 target;          // xy = depth size, zw = 1 / size
    float4 sun;             // xyz = towards the sun (world, unit), w = frame (noise turns; -1: a fixed pattern)
    float4 params;          // x = ray length (m), y = thickness (m), z = max distance (m), w = steps
    float4 depthToEye;      // eye depth of a raw depth d: -(x d + y) / (z d + w)
};

[[vk::binding(0, 0)]] ConstantBuffer<ShadowFxParams> fx;
[[vk::binding(1, 0)]] Sampler2D tex0;  // depth
[[vk::binding(2, 0)]] Sampler2D tex1;
[[vk::binding(3, 0)]] Sampler2D tex2;
[[vk::binding(4, 0)]] Sampler2D tex3;
[[vk::binding(5, 0)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
#if ME_BACKEND_WEBGPU  // WGSL: atomics need an atomic element type
[[vk::binding(6, 0)]] RWStructuredBuffer<Atomic<uint>> rangeBuffer;
#define ME_RANGE_MIN(i, v) rangeBuffer[i].min(v)
#else
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> rangeBuffer;
#define ME_RANGE_MIN(i, v) InterlockedMin(rangeBuffer[i], v)
#endif

float4x4 sfxColumns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}

float sfxRawDepth(int2 pixel)
{
    int2 size = int2(fx.target.xy);
    return ME_LOAD(tex0, int3(clamp(pixel, int2(0, 0), size - 1), 0)).r;
}

float sfxEyeDepth(float raw) { return -(fx.depthToEye.x * raw + fx.depthToEye.y) / (fx.depthToEye.z * raw + fx.depthToEye.w); }

// ------------------------------------------------------------------------------ depth range
// Each group covers 32 x 32 pixels (2 x 2 per thread), reduces them in shared memory and adds its
// result with two atomics: [0] = min(depth bits), [1] = min(~depth bits) = ~max. Raw depths are
// positive floats, whose bits compare like the values; the CPU clears both to 0xFFFFFFFF.
// [2 .. 2 + 64): how many pixels (one of each 2 x 2) fall in each of 64 bins of log eye depth between
// params.x (near) and params.y (the shadow distance): the CPU places the cascade splits where the
// pixels are (ShadowPlanner::planCascades).
static const uint kDepthBins = 64;
groupshared uint sMin[256];
groupshared uint sMaxInv[256];
#if !ME_BACKEND_WEBGPU
groupshared uint sBins[kDepthBins];  // WebGPU adds straight into the buffer (FXC: no atomics on shared arrays from WGSL)
#endif

[shader("compute")]
[numthreads(16, 16, 1)]
void csDepthRange(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
#if !ME_BACKEND_WEBGPU
    if (index < kDepthBins)
        sBins[index] = 0;
    GroupMemoryBarrierWithGroupSync();
#endif
    uint lo = 0xFFFFFFFF, hiInv = 0xFFFFFFFF;
    int2 size = int2(fx.target.xy);
    float logNear = log(max(fx.params.x, 1e-4));
    float binScale = float(kDepthBins) / max(log(max(fx.params.y, 1e-3)) - logNear, 1e-4);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
        {
            int2 p = int2(id.xy) * 2 + int2(x, y);
            if (any(p >= size))
                continue;
            float d = ME_LOAD(tex0, int3(p, 0)).r;
            if (meDepthIsFar(d) || d >= ME_DEPTH_NEAR)
                continue;  // the background (nothing drawn), or the near plane
            uint bits = asuint(d);
            lo = min(lo, bits);
            hiInv = min(hiInv, ~bits);
            if (x == 0 && y == 0)
            {
                float eye = sfxEyeDepth(d);
                if (eye < fx.params.y)
                {
                    uint bin = uint(clamp((log(max(eye, 1e-4)) - logNear) * binScale, 0.0, float(kDepthBins - 1)));
#if ME_BACKEND_WEBGPU
                    rangeBuffer[2 + bin].add(1u);
#else
                    InterlockedAdd(sBins[bin], 1u);
#endif
                }
            }
        }
    sMin[index] = lo;
    sMaxInv[index] = hiInv;
    GroupMemoryBarrierWithGroupSync();
#if !ME_BACKEND_WEBGPU
    if (index < kDepthBins && sBins[index] != 0)
        InterlockedAdd(rangeBuffer[2 + index], sBins[index]);
#endif
    for (uint s = 128; s > 0; s >>= 1)
    {
        if (index < s)
        {
            sMin[index] = min(sMin[index], sMin[index + s]);
            sMaxInv[index] = min(sMaxInv[index], sMaxInv[index + s]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0)
    {
        if (sMin[0] != 0xFFFFFFFF)
            ME_RANGE_MIN(0, sMin[0]);
        if (sMaxInv[0] != 0xFFFFFFFF)
            ME_RANGE_MIN(1, sMaxInv[0]);
    }
}

// ------------------------------------------------------------------------------ contact shadows
float sfxNoise(float2 p)  // interleaved gradient noise
{
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// 1 = lit, 0 = in shadow. Thickness heuristic (docs/design/shadows-gi.md §3.3): the depth buffer
// does not know how thick things are, so an occluder is assumed `thickness` thick (more farther away,
// where a pixel covers more of the world); a ray passing farther behind it than that is not blocked.
// The shadow also fades over the last quarter of the ray, so even a misjudged thin object (a leaf
// card) casts a short soft shadow, not a long band.
//
// With the prepass normals (tex1, camera.w = 1): the ray starts a little off the surface along its normal, and
// only depth-buffer points above the surface's tangent plane can block it (a ray toward the sun leaves the plane
// upward, nothing below it can be in the way). (Without that, a curved surface lit at a grazing angle, e.g. a
// character's back, shadowed itself where its own neighboring pixels were nearer to the camera than the ray:
// shadows flickering with the animation.) A hit is where the ray goes from in front of the depth to behind it,
// refined by bisection and accepted within the thickness there. (A step that merely landed within the thickness
// behind an object depended on the step's jitter: neighboring pixels hit and missed, grainy shadows at the
// bases of objects that changed with the camera.)

// The ray's depth behind the depth buffer at a point (m, > 0: behind), and the world position the depth buffer
// shows there. valid = false: off screen or behind the camera.
float sfxBehind(float3 q, float4x4 viewProj, float4x4 view, out float3 sceneWS, out bool valid)
{
    sceneWS = q;
    valid = false;
    float4 clip = mul(viewProj, float4(q, 1.0));
    if (clip.w <= 1e-4)
        return 0.0;
    float2 quv = clip.xy / clip.w * 0.5 + 0.5;
    if (any(quv < 0.0) || any(quv > 1.0))
        return 0.0;
    int2 pixel = int2(quv * fx.target.xy);
    float raw = sfxRawDepth(pixel);
    if (meDepthIsFar(raw))  // the sky: nothing in the way
        return -1e9;
    valid = true;
    float2 puv = (float2(clamp(pixel, int2(0, 0), int2(fx.target.xy) - 1)) + 0.5) * fx.target.zw;
    float4 w = mul(sfxColumns(fx.invViewProj), float4(puv * 2.0 - 1.0, raw, 1.0));
    sceneWS = w.xyz / w.w;
    return -mul(view, float4(q, 1.0)).z - sfxEyeDepth(raw);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csContactShadows(uint3 id : SV_DispatchThreadID)
{
    int2 size = int2(fx.target.xy);
    if (any(int2(id.xy) >= size))
        return;
    float raw = sfxRawDepth(int2(id.xy));
    float shadow = 1.0;
    float eye = sfxEyeDepth(raw);
    float maxDistance = fx.params.z;
    if (!meDepthIsFar(raw) && eye < maxDistance)
    {
        float2 uv = (float2(id.xy) + 0.5) * fx.target.zw;
        float4 w = mul(sfxColumns(fx.invViewProj), float4(uv * 2.0 - 1.0, raw, 1.0));
        float3 surface = w.xyz / w.w;
        float3 l = fx.sun.xyz;
        float3 n = float3(0, 0, 0);
        bool hasNormal = false;
        if (fx.camera.w > 0.5)
        {
            float3 nn = ME_LOAD(tex1, int3(int2(id.xy), 0)).xyz * 2.0 - 1.0;
            hasNormal = dot(nn, nn) > 0.25;
            n = hasNormal ? normalize(nn) : n;
        }
        bool facing = !hasNormal || dot(n, l) > 0.0;  // facing away: N.L and the cascades shade it, nothing to add
        if (facing)
        {
            float3 p = hasNormal ? surface + n * (0.005 + 0.002 * eye) : surface;
            uint steps = max(uint(fx.params.w), 1u);
            float rayLength = fx.params.x;
            float thickness = fx.params.y * (1.0 + eye / 20.0);
            float noise = fx.sun.w >= 0.0 ? sfxNoise(float2(id.xy) + fx.sun.w * 5.588238) : sfxNoise(float2(id.xy & 3u));
            float4x4 viewProj = sfxColumns(fx.viewProj);
            float4x4 view = sfxColumns(fx.view);
            // the surface's own depth changes from pixel to pixel: no hit closer than about a texel's depth
            float bias = 0.002 * eye + 0.004;
            float planeBias = 0.01 + 0.002 * eye;
            float occlusion = 0.0;
            float prevBehind = 0.0, prevT = 0.0;
            for (uint i = 0; i < steps; ++i)
            {
                float t = (float(i) + noise) / float(steps);
                float3 sceneWS;
                bool valid;
                float behind = sfxBehind(p + l * (t * rayLength), viewProj, view, sceneWS, valid);
                if (!valid && behind == 0.0)
                    break;  // off screen
                if (behind > bias && prevBehind <= bias)
                {
                    float lo = prevT, hi = t;
                    for (int k = 0; k < 4; ++k)
                    {
                        float m = (lo + hi) * 0.5;
                        float3 sm;
                        bool vm;
                        if (sfxBehind(p + l * (m * rayLength), viewProj, view, sm, vm) > bias)
                            hi = m;
                        else
                            lo = m;
                    }
                    float3 sh;
                    bool vh;
                    float behindHit = sfxBehind(p + l * (hi * rayLength), viewProj, view, sh, vh);
                    bool above = !hasNormal || dot(sh - surface, n) > planeBias;
                    if (vh && behindHit < thickness && above)
                    {
                        occlusion = 1.0 - smoothstep(0.75, 1.0, hi);
                        break;
                    }
                }
                prevBehind = behind;
                prevT = t;
            }
            float fade = saturate((maxDistance - eye) / (0.2 * maxDistance));
            shadow = 1.0 - occlusion * fade;
        }
    }
    outImage.Store(id.xy, float4(shadow, shadow, shadow, 1.0));
}
