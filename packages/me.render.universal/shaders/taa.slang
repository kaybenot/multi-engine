// Temporal anti-aliasing (src/PostProcess.cpp, recordTemporal): camera motion vectors from the
// depth buffer, then the resolve that blends this frame (jittered by a sub-pixel offset every
// frame) with the reprojected history: 3x3 neighborhood variance clipping in YCoCg, Catmull-Rom
// history fetch, depth-dilated motion, luminance weighting against flicker, optional sharpening.
// The output may be larger than the input (render scale < 1): temporal upscaling. What stands still keeps its history whole
// (docs/design/taa.md): the offsets repeat every 8 frames, so there the picture before the resolve does too.
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_bloomdown.slang"
struct TaaParams
{
    float4 invViewProj[4];  // this frame, jittered (what drew the depth)
    float4 viewProj[4];     // this frame, without jitter
    float4 prevViewProj[4]; // last frame, without jitter
    float4 input;           // render width, height, 1 / width, 1 / height
    float4 output;          // output (history) width, height, 1 / width, 1 / height
    float4 jitter;          // xy = this frame's jitter in uv units, z = 1: history valid, w = history scale (pre-exposure change)
    float4 settings;        // x = feedback (weight of the new frame), y = sharpness, z = variance gamma, w = the least feedback where nothing changes
    float4 cycle;           // x = which of the 8 offsets this is, y = pre-exposure now over the one 8 frames ago
};
[[vk::binding(0, 0)]] ConstantBuffer<TaaParams> taa;
[[vk::binding(1, 0)]] Sampler2D tex0;  // current color (HDR, pre-exposed)
[[vk::binding(2, 0)]] Sampler2D tex1;  // history
[[vk::binding(3, 0)]] Sampler2D tex2;  // motion vectors (RG16F)
[[vk::binding(4, 0)]] Sampler2D tex3;  // depth
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint2> cycleBuffer;  // per output pixel: its last 8 frames (framesUnchanged)

float4x4 columns(float4 c0, float4 c1, float4 c2, float4 c3)
{
    return float4x4(c0.x, c1.x, c2.x, c3.x, c0.y, c1.y, c2.y, c3.y, c0.z, c1.z, c2.z, c3.z, c0.w, c1.w, c2.w, c3.w);
}

// ------------------------------------------------------------------------------ camera motion
// Every pixel: its world position from the depth, projected with last frame's camera.
[shader("compute")]
[numthreads(8, 8, 1)]
void csCameraMotion(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(taa.input.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * taa.input.zw;
    float depth = ME_LOAD(tex3, int3(id.xy, 0)).r;
    float4 clip = float4(uv * 2.0 - 1.0, depth, 1.0);
    float4 world = mul(columns(taa.invViewProj[0], taa.invViewProj[1], taa.invViewProj[2], taa.invViewProj[3]), clip);
    world /= world.w;
    float4 cur = mul(columns(taa.viewProj[0], taa.viewProj[1], taa.viewProj[2], taa.viewProj[3]), world);
    float4 prev = mul(columns(taa.prevViewProj[0], taa.prevViewProj[1], taa.prevViewProj[2], taa.prevViewProj[3]), world);
    float2 v = (cur.xy / cur.w - prev.xy / max(prev.w, 1e-6)) * 0.5;
    outImage.Store(id.xy, float4(v, 0, 0));
}

// ------------------------------------------------------------------------------ resolve
float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
// tonemapped (bounded) values blend without the brightest pixels winning
float3 compress(float3 c) { return c / (1.0 + luma(c)); }
float3 uncompress(float3 c) { return c / max(1.0 - luma(c), 1e-4); }
float3 toYCoCg(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 fromYCoCg(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// 5 taps of a Catmull-Rom filter (bilinear taps at the right places).
float3 historyCatmullRom(float2 uv)
{
    float2 size = taa.output.xy;
    float2 pos = uv * size;
    float2 center = floor(pos - 0.5) + 0.5;
    float2 f = pos - center;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 tc12 = (center + w2 / w12) * taa.output.zw;
    float2 tc0 = (center - 1.0) * taa.output.zw;
    float2 tc3 = (center + 2.0) * taa.output.zw;
    float3 r = tex1.SampleLevel(float2(tc12.x, tc0.y), 0).rgb * (w12.x * w0.y) +
               tex1.SampleLevel(float2(tc0.x, tc12.y), 0).rgb * (w0.x * w12.y) +
               tex1.SampleLevel(tc12, 0).rgb * (w12.x * w12.y) +
               tex1.SampleLevel(float2(tc3.x, tc12.y), 0).rgb * (w3.x * w12.y) +
               tex1.SampleLevel(float2(tc12.x, tc3.y), 0).rgb * (w12.x * w3.y);
    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(r / weight, 0);
}

float3 clipToBox(float3 boxMin, float3 boxMax, float3 history)
{
    float3 center = 0.5 * (boxMax + boxMin);
    float3 extent = 0.5 * (boxMax - boxMin) + 1e-5;
    float3 offset = history - center;
    float3 units = abs(offset / extent);
    float m = max(units.x, max(units.y, units.z));
    return m > 1.0 ? center + offset / m : history;
}

// For how many frames has the picture around this pixel been the one of 8 frames before? From 8 on nothing changes here, and
// what differs between the frames is only which details the offsets hit. `brightness`: the mean of the 3x3 pixels (compressed),
// `spread`: how much they differ. The buffer has 7 bits of brightness for each of the 8 frames (its root: finer in the dark),
// and in the top 4 bits of both words this count.
uint framesUnchanged(uint pixel, float brightness, float spread, bool known)
{
    uint2 cycle = known ? cycleBuffer[pixel] : uint2(0, 0);
    uint slot = uint(taa.cycle.x), shift = (slot & 3) * 7;
    float last = float(((slot < 4 ? cycle.x : cycle.y) >> shift) & 0x7F) / 127.0;
    last = min(last * last, 0.99);
    last = last / (1.0 - last) * taa.cycle.y;  // in this frame's exposure
    last = last / (1.0 + last);
    float root = sqrt(saturate(brightness));
    bool same = known && abs(brightness - last) < max(0.02 * root, 0.25 * spread);
    uint count = same ? min((cycle.x >> 28 | (cycle.y >> 28) << 4) + 1, 255) : 0;
    uint now = uint(root * 127.0 + 0.5) << shift, keep = 0x0FFFFFFF & ~(0x7Fu << shift);
    cycleBuffer[pixel] = uint2((cycle.x & (slot < 4 ? keep : 0x0FFFFFFF)) | (slot < 4 ? now : 0) | (count & 15) << 28,
                               (cycle.y & (slot < 4 ? 0x0FFFFFFF : keep)) | (slot < 4 ? 0 : now) | (count >> 4) << 28);
    return count;
}

// What the 3x3 pixels around one show: the sums that say how alike they are, and which of them is nearest.
struct TaaAround
{
    float3 m1, m2, blur, center;
    float closest;
    int2 at;
    __init()
    {
        m1 = m2 = blur = center = 0;
        closest = ME_DEPTH_FAR;
        at = 0;
    }
    // c: compressed
    [mutating]
    void add(int x, int y, float3 c, float d)
    {
        const float3 ycocg = toYCoCg(c);
        m1 += ycocg;
        m2 += ycocg * ycocg;
        blur += c * ((x == 0 ? 2.0 : 1.0) * (y == 0 ? 2.0 : 1.0));
        if (x == 0 && y == 0)
            center = c;
        if (meDepthInFront(d, closest))  // nearest surface in the neighborhood: its motion (sharp edges of moving objects)
        {
            closest = d;
            at = int2(x, y);
        }
    }
};
float3 taaColor(float2 uv) { return compress(max(tex0.SampleLevel(uv + taa.jitter.xy, 0).rgb, 0)); }

void resolvePixel(uint3 id, TaaAround around)
{
    const float2 uv = (float2(id.xy) + 0.5) * taa.output.zw;
    const float3 m1 = around.m1, m2 = around.m2, center = around.center;
    const float2 closestUv = uv + float2(around.at) * taa.input.zw;
    const float3 blur = around.blur / 16.0;
    float2 motion = tex2.SampleLevel(closestUv, 0).xy;
    float2 prevUv = uv - motion;

    // sharpen this frame a little (TAA softens)
    float sharp = taa.settings.y;
    float3 current = max(center + (center - blur) * sharp * 1.5, 0);

    float3 mean = m1 / 9.0;
    float3 sigma = sqrt(abs(m2 / 9.0 - mean * mean));
    float speed = length(motion * taa.output.xy);
    bool valid = taa.jitter.z > 0.5;
    uint unchanged = framesUnchanged(id.y * uint(taa.output.x) + id.x, mean.x, sigma.x, valid && speed < 0.05);
    bool still = unchanged >= 8;

    float3 result;
    bool offscreen = any(prevUv < 0) || any(prevUv > 1);
    if (!valid || offscreen)
    {
        result = current;
    }
    else
    {
        float gamma = taa.settings.z;
        float3 history = compress(historyCatmullRom(prevUv) * taa.jitter.w);
        // history unlike this frame's surroundings is out of date, except where nothing changes: there it knows details that this
        // frame's offset misses, and cutting them off every time makes them flash once a cycle
        if (!still)
            history = fromYCoCg(clipToBox(mean - gamma * sigma, mean + gamma * sigma, toYCoCg(history)));
        // feedback: less history when moving fast (fewer valid samples), ever less of the new frame where nothing changes (up
        // to a limit: what changes too slowly to be noticed must not lag), luminance-weighted against flicker
        float alpha = still ? clamp(2.0 / float(unchanged), taa.settings.w, 0.125) : lerp(taa.settings.x, 0.4, saturate(speed / 32.0));
        float wc = alpha / (1.0 + luma(current));
        float wh = (1.0 - alpha) / (1.0 + luma(history));
        result = (current * wc + history * wh) / (wc + wh);
    }
    outImage.Store(id.xy, float4(uncompress(min(result, 0.999)), 1));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csTaa(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(taa.output.xy)))
        return;
    // this frame without the jitter: the content of uv is where the jitter moved it (taaColor)
    const float2 uv = (float2(id.xy) + 0.5) * taa.output.zw;
    TaaAround around;
    [unroll]
    for (int y = -1; y <= 1; ++y)
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const float2 at = uv + float2(x, y) * taa.input.zw;
            around.add(x, y, taaColor(at), tex3.SampleLevel(at, 0).r);
        }
    resolvePixel(id, around);
}

// The same for a frame as large as the output (no upscaling): there the places that neighbors read are the same ones, so a group reads the
// 10 x 10 that its pixels need once: 3 reads a pixel, not 18.
#define ME_TAA_SIDE 10
groupshared float4 taaNear[ME_TAA_SIDE * ME_TAA_SIDE];  // rgb = the color (compressed), a = the depth

[shader("compute")]
[numthreads(8, 8, 1)]
void csTaaShared(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 own : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    for (int i = int(index); i < ME_TAA_SIDE * ME_TAA_SIDE; i += 64)
    {
        const float2 at = (float2(int2(group.xy) * 8 + int2(i % ME_TAA_SIDE, i / ME_TAA_SIDE) - 1) + 0.5) * taa.output.zw;
        taaNear[i] = float4(taaColor(at), tex3.SampleLevel(at, 0).r);
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= uint2(taa.output.xy)))
        return;
    TaaAround around;
    [unroll]
    for (int y = -1; y <= 1; ++y)
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const float4 near = taaNear[(int(own.y) + 1 + y) * ME_TAA_SIDE + int(own.x) + 1 + x];
            around.add(x, y, near.rgb, near.a);
        }
    resolvePixel(id, around);
}

// ------------------------------------------------------------------------------ what bloom gets of thin bright things
// The resolve averages bounded values, sharpens them, and cuts the history to its surroundings while anything moves: a mark thinner
// than a pixel and many times brighter than white loses most of its light then, and gets it back, or more than it had, once nothing
// moves. In the picture that hardly shows (it is white either way), but bloom would pulse with every movement. So bloom has an average
// of its own, in linear light and at the size it starts with. rgb = that average, a = how much of it the resolved picture lacks
// (below 0: has too much): csBloomDown adds it.
// tex0 = the color before the resolve, tex1 = last frame's average, tex2 = motion, tex3 = the resolved color.
// output = the size of the average; settings: xy = a texel of the resolved picture, z, w = weight of the new frame where nothing moves
// and in motion; cycle: x = 1: bloom starts with the 13-tap filter. Both pictures go through the filter that bloom uses, so
// that what it adds to its own first step takes away exactly what the resolved picture put there.
//
// Neighbors read the same places: each lies two texels from the next. So a group reads each of them once: 6 to 10 reads a pixel, not over 40.
#define ME_GLOW_NOW 400   // a quarter of the size: 20 x 20 places. Half of it: 11 x 11 at the corners of texels, 10 x 10 between those
#define ME_GLOW_SHOWN 256 // the same without the ring that only the brightest place around needs: 16 x 16, or 9 x 9 and 10 x 10
groupshared float3 glowNow[ME_GLOW_NOW];
groupshared float3 glowShown[ME_GLOW_SHOWN];

// downsample13 (me_bloomdown.slang) of places that were read already: the four around the middle, and the 3 x 3 further out.
float3 glowWide(float3 inner[4], float3 outer[9])
{
    return (inner[0] + inner[1] + inner[2] + inner[3]) * 0.125 + (outer[0] + outer[1] + outer[3] + outer[4]) * 0.03125 +
           (outer[1] + outer[2] + outer[4] + outer[5]) * 0.03125 + (outer[3] + outer[4] + outer[6] + outer[7]) * 0.03125 +
           (outer[4] + outer[5] + outer[7] + outer[8]) * 0.03125;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csTaaGlow(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 own : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const float2 texel = taa.settings.xy;
    const bool wide = taa.cycle.x > 0.5;
    const int size = wide ? 2 : 4;  // texels a pixel
    // the group's first pixel. (From its middle: a picture of an odd size has a little more than `size` texels for each)
    const float2 first = (float2(group.xy) * 8.0 + 4.0) * taa.output.zw - 3.5 * float(size) * texel;
    for (int i = int(index); i < ME_GLOW_NOW; i += 64)
    {
        float2 at;
        if (!wide)
            at = float2(i % 20, i / 20) * 2.0 - 5.0;
        else if (i < 121)
            at = float2(i % 11, i / 11) * 2.0 - 3.0;
        else if (i < 221)
            at = float2((i - 121) % 10, (i - 121) / 10) * 2.0 - 2.0;
        else
            break;
        glowNow[i] = tex0.SampleLevel(first + at * texel + taa.jitter.xy, 0).rgb;
    }
    for (int j = int(index); j < ME_GLOW_SHOWN; j += 64)
    {
        float2 at;
        if (!wide)
            at = float2(j % 16, j / 16) * 2.0 - 1.0;
        else if (j < 81)
            at = float2(j % 9, j / 9) * 2.0 - 1.0;
        else if (j < 181)
            at = float2((j - 81) % 10, (j - 81) / 10) * 2.0 - 2.0;
        else
            break;
        glowShown[j] = tex3.SampleLevel(first + at * texel, 0).rgb;
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= uint2(taa.output.xy)))
        return;
    const float2 uv = (float2(id.xy) + 0.5) * taa.output.zw;
    const int2 p = int2(own.xy);
    const int reach = wide ? 2 : 3, row = wide ? 11 : 20;
    const int2 corner = p * (size / 2);  // of this pixel's places, the first
    float3 current, resolved;
    {
        const int a = (corner.y + reach - 1) * row + corner.x + reach - 1;
        const float3 now[4] = { glowNow[a], glowNow[a + 1], glowNow[a + row], glowNow[a + row + 1] };
        const int side = wide ? 9 : 16, b = corner.y * side + corner.x;
        const float3 shown4[4] = { glowShown[b], glowShown[b + 1], glowShown[b + side], glowShown[b + side + 1] };
        if (wide)
        {
            float3 around[9], shown9[9];
            for (int k = 0; k < 9; ++k)
            {
                const int at = (p.y + k / 3) * 10 + p.x + k % 3;
                around[k] = glowNow[121 + at];
                shown9[k] = glowShown[81 + at];
            }
            current = glowWide(now, around);
            resolved = glowWide(shown4, shown9);
        }
        else
        {
            current = (now[0] + now[1] + now[2] + now[3]) * 0.25;
            resolved = (shown4[0] + shown4[1] + shown4[2] + shown4[3]) * 0.25;
        }
    }
    current = clamp(current, 0.0, 60000.0);
    resolved = clamp(resolved, 0.0, 60000.0);
    // the brightest place around: what shines is what must stay together, and the history may not be brighter
    float2 motionAt = 0;
    float brightest = -1, nearby = 0;
    for (int y = 0; y < 2 * reach; ++y)
        for (int x = 0; x < 2 * reach; ++x)
        {
            const float light = luma(glowNow[(corner.y + y) * row + corner.x + x]);
            nearby = max(nearby, light);
            const int2 off = int2(x, y) - reach;
            if (all(off >= -1) && all(off <= 0) && light > brightest)
            {
                brightest = light;
                motionAt = float2(off) * 2.0 + 1.0;
            }
        }
    const float2 motion = tex2.SampleLevel(uv + motionAt * texel, 0).xy;
    float shown = luma(resolved);
    float3 average = current;
    float2 before = uv - motion;
    if (taa.jitter.z > 0.5 && all(before >= 0) && all(before <= 1))
    {
        float3 history = historyCatmullRom(before) * taa.jitter.w;  // (a bilinear one spreads what moves until it is too dim to bloom)
        // light that is nowhere around in this frame is gone, or was never here (the way back leads to what stood in front)
        float known = max(luma(history), 1e-6);
        history *= min(1.0, nearby / known);
        known = min(known, max(nearby, 1e-6));
        // moving things meet the pixels at ever new places, and what is behind them changes: less history
        float weight = lerp(taa.settings.z, taa.settings.w, saturate(4.0 * length(motion * taa.output.xy)));
        // light many times that of the average, in this frame and in the resolved picture, is new: a flash does not wait
        float there = min(luma(current), shown);
        float fresh = smoothstep(4.0, 8.0, there / known);
        average = lerp(lerp(history, current, weight), current * (there / max(luma(current), 1e-6)), fresh);
    }
    float light = max(luma(average), 1e-6);
    outImage.Store(id.xy, float4(average, clamp((light - shown) / light, -1000.0, 1.0)));
}
