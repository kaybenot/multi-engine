// Motion blur, the passes before the picture (src/MotionBlur.cpp, docs/design/motion-blur.md), on the screen pass layout of
// ScreenEffects. motionblurapply.slang blurs.
//   csBlurVelocity   how far every pixel moves while the shutter is open, its distance, where its color comes from, and the
//                    longest way per tile
//   csBlurSpread     the longest way that reaches into each tile: what moves is smeared over its surroundings
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"
#include "me_motionblur.slang"

[[vk::binding(0, 0)]] ConstantBuffer<MotionBlurParams> blur;
[[vk::binding(1, 0)]] Texture2D<float4> motion;   // uv units, this frame - last | the tiles
[[vk::binding(2, 0)]] Texture2D<float4> depths;
[[vk::binding(3, 0)]] Texture2D<float4> picture;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out0;
[[vk::binding(12, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out1;

float4x4 columns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}

// Pixels of the picture, all the way from where the shutter opens to where it closes.
float4 velocityAt(int2 pixel)
{
    int2 texel = min(int2((float2(pixel) + 0.5) * blur.output.zw * blur.depthSize.xy), int2(blur.depthSize.xy) - 1);
    float raw = depths.Load(int3(texel, 0)).r;
    float2 half = 0.5 * blur.output.xy;
    float2 last = motion.Load(int3(texel, 0)).xy * blur.output.xy;
    // The camera's share: where the point was when the shutter opened, some frames ago. One frame's movement made longer would
    // jump with every uneven step of the mouse.
    float4 world = mul(columns(blur.invViewProj), float4((float2(texel) + 0.5) * blur.depthSize.zw * 2.0 - 1.0, raw, 1.0));
    world /= world.w;
    float4 now = mul(columns(blur.viewProj), world), before = mul(columns(blur.prevViewProj), world), opened = mul(columns(blur.pastViewProj), world);
    float2 way = last * blur.shutter.x;
    if (before.w > 0.01 && opened.w > 0.01 && now.w > 0.0)
    {
        float2 camera = (now.xy / now.w - before.xy / before.w) * half;
        // what moves by itself is where the motion vectors are not the camera's: its own last step
        float moves = smoothstep(0.15, 0.5, length(last - camera));
        way = lerp((now.xy / now.w - opened.xy / opened.w) * half * blur.shutter.y, way, moves);
    }
    float len = length(way);
    way = len < 1.0e6 ? way * min(1.0, blur.shutter.z / max(len, 1.0e-3)) : float2(0, 0);  // (false for a NaN too)
    float eye = meDepthIsFar(raw) ? 60000.0 : min(meScreenEyeDepth(raw, blur.depthToEye), 60000.0);
    return float4(way, eye, 0);
}

float3 pictureAt(int2 p) { return min(max(picture.Load(int3(clamp(p, int2(0, 0), int2(blur.output.xy) - 1), 0)).rgb, 0.0), 60000.0); }

// The picture has smooth edges, the depth buffer has not: a pixel of a wall beside a twig has some of the twig's color. Where
// the twig moves another way, that share would stay behind as a sharp outline. Such a pixel takes its color from further away
// from the twig: how many pixels, and to which side, as one number (colorAt() in motionblurapply.slang).
float colorFrom(int2 pixel, float4 self)
{
    int2 last = int2(blur.output.xy) - 1, away = 0;
    float ratio = max(blur.output.x * blur.depthSize.z, 1.0);  // (pixels to a texel of the depth buffer, with an upscaler more than one)
    int wide = int(blur.shutter.w);                            // how many texels an edge is smooth over
    for (int far = 1; far <= wide; ++far)
    {
        int step = int(ceil(float(far) * ratio - 0.01));
        int2 nearer = 0;
        for (int i = 0; i < 4; ++i)
        {
            int2 o = i < 2 ? int2(i * 2 - 1, 0) : int2(0, i * 2 - 5);
            float4 v = velocityAt(clamp(pixel + o * step, int2(0, 0), last));
            if (v.z < self.z * 0.96 && abs(dot(v.xy - self.xy, float2(o))) > 1.0)  // (along its own edge it stays where it is)
                nearer += o;
        }
        if (all(nearer == 0))
            continue;
        // only where the color is between those of the twig and of the wall: a joint between bricks is the wall's own
        int2 further = -nearer * (int(ceil(float(wide) * ratio - 0.01)) + 1 - step);
        float3 c = pictureAt(pixel), wall = pictureAt(pixel + further), between = pictureAt(pixel + nearer * step) - wall;
        float apart = max(dot(between, between), 1.0e-8), part = dot(c - wall, between) / apart;
        float3 off = c - wall - between * part;
        if (part > 0.05 && dot(off, off) < 0.06 * apart)
            away = further;
        break;
    }
    return float((away.x + 16) * 64 + away.y + 16);
}

groupshared float2 gsLongest[64];

[shader("compute")]
[numthreads(8, 8, 1)]
void csBlurVelocity(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    int2 size = int2(blur.output.xy);
    float2 longest = 0;
    for (int i = 0; i < 4; ++i)
    {
        int2 p = int2(group.xy) * ME_BLUR_TILE + int2(thread.xy) * 2 + int2(i & 1, i >> 1);
        if (any(p >= size))
            continue;
        float4 v = velocityAt(p);
        v.w = colorFrom(p, v);
        out0.Store(uint2(p), v);
        longest = dot(v.xy, v.xy) > dot(longest, longest) ? v.xy : longest;
    }
    gsLongest[index] = longest;
    GroupMemoryBarrierWithGroupSync();
    if (index == 0)
    {
        for (int k = 1; k < 64; ++k)
            longest = dot(gsLongest[k], gsLongest[k]) > dot(longest, longest) ? gsLongest[k] : longest;
        out1.Store(group.xy, float4(longest, 0, 0));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csBlurSpread(uint3 id : SV_DispatchThreadID)
{
    int2 tiles = (int2(blur.output.xy) + ME_BLUR_TILE - 1) / ME_BLUR_TILE;
    if (any(int2(id.xy) >= tiles))
        return;
    int reach = int(ceil(blur.shutter.z * 0.5 / float(ME_BLUR_TILE)));
    float2 longest = motion.Load(int3(int2(id.xy), 0)).xy;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x)
        {
            int2 p = int2(id.xy) + int2(x, y);
            if (any(p < 0) || any(p >= tiles))
                continue;
            float2 v = motion.Load(int3(p, 0)).xy;
            float len = length(v);
            if (len < 1.0 || len <= length(longest))
                continue;
            // the tile there, moved half its way to both sides, touches this one
            float2 along = v / len, between = float2(x, y) * float(ME_BLUR_TILE);
            float box = float(ME_BLUR_TILE) * (abs(along.x) + abs(along.y));
            if (abs(dot(between, along)) <= len * 0.5 + box && abs(between.x * along.y - between.y * along.x) < box)
                longest = v;
        }
    out0.Store(id.xy, float4(longest, 0, 0));
}
