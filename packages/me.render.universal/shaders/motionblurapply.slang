// The picture as a shutter that stays open for a while sees it (src/MotionBlur.cpp, docs/design/motion-blur.md). On PostProcess's
// descriptor layout.
#include "me_tier.slang"
#include "me_motionblur.slang"

[[vk::binding(0, 0)]] ConstantBuffer<MotionBlurParams> blur;
[[vk::binding(1, 0)]] Sampler2D picture;
[[vk::binding(2, 0)]] Sampler2D velocities;  // xy = pixels while the shutter is open, z = distance (m), w = where its color comes from
[[vk::binding(3, 0)]] Sampler2D tiles;       // the longest way that reaches here

struct Varyings
{
    float4 position : SV_Position;
    float2 uv;
};

float4 velocityAt(float2 position) { return ME_LOAD(velocities, int3(clamp(int2(position), int2(0, 0), int2(blur.output.xy) - 1), 0)); }

// The color at a place: beside a twig that moves another way that of the wall further on, see colorFrom() in motionblur.slang.
float3 colorAt(float2 position, float4 velocity)
{
    int from = int(velocity.w + 0.5);
    return picture.SampleLevel((position + float2(from / 64 - 16, from % 64 - 16)) * blur.output.zw, 0).rgb;
}

static const int ME_BLUR_PAIRS = 32;  // samples to each side at most

// How much nearer (positive) or further (negative) a sample is than the pixel: from 0 where it is the same surface to 1 from a
// few percent of the distance on.
float nearerBy(float sample, float pixel) { return clamp((pixel - sample) / max(min(sample, pixel) * 0.04, 0.005), -1.0, 1.0); }

// Along a way through the pixel, half of it to each side. `own`: how far the pixel itself moves along it (half its way).
// wantNear, wantRest: whether what is nearer than the pixel counts (it passes over the pixel) and everything else does (what
// the pixel's surface passes over, and the surface itself). a = how much of the time that covers.
float4 along(float2 position, float2 way, float own, float depth, bool wantNear, bool wantRest, float noise)
{
    float reach = length(way) * 0.5;
    float2 direction = way / max(reach * 2.0, 1.0e-3);
    int pairs = clamp(int(ceil(reach)), 2, ME_BLUR_PAIRS);
    float spacing = reach / float(pairs), margin = max(spacing, 1.0);
    float4 sum = 0;
    for (int i = 0; i < pairs; ++i)
    {
        float distance = (float(i) + noise) * spacing;
        float2 to = direction * distance;
        float2 weight, speed, sampleDepth;
        float3 color[2];
        for (int side = 0; side < 2; ++side)
        {
            float2 p = position + (side == 0 ? to : -to);
            float4 v = velocityAt(p);
            color[side] = colorAt(p, v);
            float near = nearerBy(v.z, depth);
            speed[side] = abs(dot(v.xy, direction)) * 0.5;
            sampleDepth[side] = v.z;
            // something nearer passes over the pixel as far as it moves; over what is further the pixel's own surface moves
            float2 reaches = saturate((float2(speed[side], own) - distance) / margin + 1.0);
            float rest = near <= 0.0 ? reaches.y : (1.0 - near) * min(reaches.x, reaches.y);
            weight[side] = (wantNear ? saturate(near) * reaches.x : 0.0) + (wantRest ? rest : 0.0);
        }
        // At the edge of something that moves one side shows what is behind it, the other does not: what is hidden there is taken
        // to be like what is seen on the other side (Jimenez 2014). (Without what is nearer both sides would count for nothing
        // where one shows only that. What is seen on the other side then stands for both, see psMotionBlur().)
        if (wantRest && wantNear)
        {
            bool2 mirrored = bool2(sampleDepth.x > sampleDepth.y, speed.y > speed.x);
            float2 w = weight;
            weight.x = all(mirrored) ? w.y : w.x;
            weight.y = any(mirrored) ? w.y : w.x;
        }
        sum += float4(color[0], 1.0) * weight.x + float4(color[1], 1.0) * weight.y;
    }
    return sum / float(pairs * 2);
}

float interleavedNoise(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

[shader("fragment")]
float4 psMotionBlur(Varyings v) : SV_Target
{
    float2 position = v.position.xy;
    float4 sharp = ME_LOAD(picture, int3(int2(position), 0));
    float noise = interleavedNoise(position);
    // (the tile is looked up a little beside the pixel, another way for each: no lines where tiles meet)
    float2 beside = (float2(noise, interleavedNoise(position + 47.0)) - 0.5) * float(ME_BLUR_TILE) * 0.5;
    int2 tileCount = (int2(blur.output.xy) + ME_BLUR_TILE - 1) / ME_BLUR_TILE;
    float2 longest = ME_LOAD(tiles, int3(clamp(int2(floor((position + beside) / float(ME_BLUR_TILE))), int2(0, 0), tileCount - 1), 0)).xy;
    float longestLength = length(longest);
    if (longestLength < 1.0)
        return sharp;
    float4 self = velocityAt(position);
    float own = length(self.xy);
    float3 color = colorAt(position, self);
    // moves with everything around it (the camera turns): one way for all
    bool together = length(self.xy - longest) < 0.1 * longestLength + 1.0;
    if (own >= 1.0)
    {
        float4 c = along(position, self.xy, own * 0.5, self.z, together, true, noise);
        // (its way is partly hidden by what is nearer: what is seen of it stands for the rest, not the sharp pixel)
        float itself = 0.5 / float(ME_BLUR_PAIRS);
        color = (c.rgb + itself * color) / (c.a + itself);
    }
    if (!together)  // something else passes over it
    {
        float4 c = along(position, longest, 0.0, self.z, true, false, noise);
        color = c.rgb + (1.0 - min(c.a, 1.0)) * color;
    }
    return float4(color, sharp.a);
}
