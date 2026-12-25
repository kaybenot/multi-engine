// Texture preview of debugging tools (the Frame Debugger, src/TexturePreview.cpp): any snapshot (any
// format, array layer, cube face, 3D slice, mip, MSAA sample) into an RGBA8 image to show, with a
// view mode chosen by the texture's visualization hint (rhi::VisualizeHint), a value range, exposure,
// channel selection. It also writes the raw value of one texel (the pixel under the cursor) to a
// buffer, so tools show exact values whatever the format.
//
// One entry point per kind of source: csViewArray (2D, 2D array, cube as 6 layers; color and depth),
// csViewArrayUint (integer formats), csView3D (3D textures), csViewMS (multisampled), csDiffArray (the
// absolute difference of two 2D textures of the same size: two moments of a texture, or two textures).
#include "me_tier.slang"

struct ViewParams
{
    float4 range;      // x min, y max (values mapped to 0..1), z exposure (stops), w motion vector scale
    float4 channels;   // r g b a: shown (1) or not (0)
    uint4 select;      // x mip, y layer / slice, z sample (0xFFFF: the average of all), w mode (rhi::VisualizeHint)
    uint4 flags;       // xy output size, z bits: 1 = encode sRGB for display, 2 = depth (one channel), w MSAA samples
    int4 probe;        // xy texel of the source to read back (in the mip's coordinates), z = 1: read it
    float4 grid;       // x tile size in texels (TileAtlas; 0 = none), y opacity of the grid
};
[[vk::push_constant]] ConstantBuffer<ViewParams> view;

[[vk::binding(0, 0)]] Texture2DArray<float4> sourceArray;
[[vk::binding(1, 0)]] [[vk::image_format("unknown")]] Texture2DArray<uint4> sourceUint;
[[vk::binding(2, 0)]] Texture3D<float4> source3D;
[[vk::binding(3, 0)]] Texture2DMS<float4> sourceMS;
[[vk::binding(4, 0)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture2D)<float4> output;
[[vk::binding(5, 0)]] RWStructuredBuffer<float4> probeOut;
[[vk::binding(6, 0)]] Texture2DArray<float4> otherArray;

static const uint kModeNone = 0;
static const uint kModeHdr = 1;
static const uint kModeDepth = 2;
static const uint kModeDepthReversed = 3;
static const uint kModeNormalsView = 4;
static const uint kModeNormalsWorld = 5;
static const uint kModeMotion = 6;
static const uint kModeShYCoCg = 7;
static const uint kModeTileAtlas = 8;
static const uint kModeMask = 9;
static const uint kModeInteger = 10;

float3 linearToSrgb(float3 c)
{
    c = saturate(c);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float3 hsvToRgb(float h, float s, float v)
{
    float3 k = float3(1.0, 2.0 / 3.0, 1.0 / 3.0);
    float3 p = abs(frac(float3(h, h, h) + k) * 6.0 - 3.0);
    return v * lerp(float3(1.0, 1.0, 1.0), saturate(p - 1.0), s);
}

// Fitted ACES: HDR color -> 0..1
float3 aces(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

float mapRange(float v)
{
    float span = view.range.y - view.range.x;
    return (v - view.range.x) / (abs(span) > 1e-20 ? span : 1e-20);
}

float4 shade(float4 v, uint2 texel)
{
    uint mode = view.select.w;
    float4 m = view.channels;
    uint shown = uint(m.r > 0.5) + uint(m.g > 0.5) + uint(m.b > 0.5) + uint(m.a > 0.5);
    bool encode = (view.flags.z & 1u) != 0;
    float3 rgb;
    if (mode == kModeDepth || mode == kModeDepthReversed || mode == kModeMask || (view.flags.z & 2u) != 0)
    {
        float d = v.r;
        float g = saturate(mapRange(d));
        if (mode == kModeDepthReversed) g = 1.0 - g;
        rgb = float3(g, g, g);
        encode = false;
    }
    else if (mode == kModeTileAtlas)
    {
        float g = saturate(mapRange(v.r));
        rgb = float3(g, g, g);
        if (view.grid.x > 0.0)
        {
            uint tile = uint(view.grid.x);
            uint2 t = texel % tile;
            if (t.x == 0 || t.y == 0) rgb = lerp(rgb, float3(1.0, 0.8, 0.1), view.grid.y);
        }
        encode = false;
    }
    else if (mode == kModeNormalsView || mode == kModeNormalsWorld)
    {
        rgb = saturate(v.xyz * 0.5 + 0.5);
        encode = false;
    }
    else if (mode == kModeMotion)
    {
        float2 mv = v.xy;
        float len = length(mv) * max(view.range.w, 1e-6);
        float hue = atan2(mv.y, mv.x) / 6.2831853 + 0.5;
        rgb = hsvToRgb(hue, 1.0, saturate(len));
        encode = false;
    }
    else if (mode == kModeShYCoCg)
    {
        // L0 of the luminance (Y) with exposure, the chroma (Co, Cg) back to RGB
        float y = v.x * exp2(view.range.z);
        float co = v.y, cg = v.z;
        float tmp = y - cg;
        float3 c = float3(tmp + co, y + cg, tmp - co);
        rgb = aces(max(c, 0.0));
    }
    else if (mode == kModeInteger)
    {
        uint h = asuint(v.r) * 2654435761u;
        rgb = float3(float((h >> 0) & 255u), float((h >> 8) & 255u), float((h >> 16) & 255u)) / 255.0;
        if (v.r == 0.0) rgb = float3(0.0, 0.0, 0.0);
        encode = false;
    }
    else if (mode == kModeHdr)
    {
        rgb = aces(max(v.rgb, 0.0) * exp2(view.range.z));
    }
    else
    {
        float4 r = float4(mapRange(v.r), mapRange(v.g), mapRange(v.b), mapRange(v.a)) * exp2(view.range.z);
        rgb = r.rgb;
        if (shown == 1)  // one channel: gray
        {
            float g = m.r > 0.5 ? r.r : m.g > 0.5 ? r.g : m.b > 0.5 ? r.b : r.a;
            rgb = float3(g, g, g);
        }
    }
    if (shown > 1 && mode != kModeInteger)
        rgb *= m.rgb;
    if (encode) rgb = linearToSrgb(rgb);
    return float4(saturate(rgb), 1.0);
}

void probeAt(uint2 texel, float4 v)
{
    if (view.probe.z != 0 && all(int2(texel) == view.probe.xy))
        probeOut[0] = v;
}

[numthreads(8, 8, 1)]
void csViewArray(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= view.flags.xy)) return;
    uint w, h, layers, mips;
    sourceArray.GetDimensions(view.select.x, w, h, layers, mips);
    uint2 texel = min(uint2(float2(id.xy) * float2(w, h) / float2(view.flags.xy)), uint2(w - 1, h - 1));
    float4 v = sourceArray.Load(int4(int2(texel), int(view.select.y), int(view.select.x)));
    probeAt(texel, v);
    output.Store(id.xy, shade(v, texel));
}

[numthreads(8, 8, 1)]
void csDiffArray(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= view.flags.xy)) return;
    uint w, h, layers, mips;
    sourceArray.GetDimensions(view.select.x, w, h, layers, mips);
    uint2 texel = min(uint2(float2(id.xy) * float2(w, h) / float2(view.flags.xy)), uint2(w - 1, h - 1));
    int4 at = int4(int2(texel), int(view.select.y), int(view.select.x));
    float4 v = abs(sourceArray.Load(at) - otherArray.Load(at));
    probeAt(texel, v);
    // differences: plain values (no color encoding), black = the same, red = different
    float4 m = view.channels;
    float d = max(max(v.r * m.r, v.g * m.g), max(v.b * m.b, v.a * m.a));
    float g = saturate(mapRange(d) * exp2(view.range.z));
    float tint = d > 0.0 ? 0.35 : 1.0;
    output.Store(id.xy, float4(g, g * tint, g * tint, 1.0));
}

[numthreads(8, 8, 1)]
void csViewArrayUint(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= view.flags.xy)) return;
    uint w, h, layers, mips;
    sourceUint.GetDimensions(view.select.x, w, h, layers, mips);
    uint2 texel = min(uint2(float2(id.xy) * float2(w, h) / float2(view.flags.xy)), uint2(w - 1, h - 1));
    uint4 u = sourceUint.Load(int4(int2(texel), int(view.select.y), int(view.select.x)));
    float4 v = float4(u);
    probeAt(texel, v);
    output.Store(id.xy, shade(view.select.w == kModeInteger ? float4(asfloat(u.x), 0, 0, 0) : v, texel));
}

[numthreads(8, 8, 1)]
void csView3D(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= view.flags.xy)) return;
    uint w, h, d, mips;
    source3D.GetDimensions(view.select.x, w, h, d, mips);
    uint2 texel = min(uint2(float2(id.xy) * float2(w, h) / float2(view.flags.xy)), uint2(w - 1, h - 1));
    float4 v = source3D.Load(int4(int2(texel), int(min(view.select.y, d - 1)), int(view.select.x)));
    probeAt(texel, v);
    output.Store(id.xy, shade(v, texel));
}

[numthreads(8, 8, 1)]
void csViewMS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= view.flags.xy)) return;
    uint w, h, samples;
    sourceMS.GetDimensions(w, h, samples);
    uint2 texel = min(uint2(float2(id.xy) * float2(w, h) / float2(view.flags.xy)), uint2(w - 1, h - 1));
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (view.select.z == 0xFFFFu)
    {
        for (uint s = 0; s < view.flags.w; ++s) v += sourceMS.Load(int2(texel), int(s));
        v /= float(max(view.flags.w, 1u));
    }
    else
    {
        v = sourceMS.Load(int2(texel), int(view.select.z));
    }
    probeAt(texel, v);
    output.Store(id.xy, shade(v, texel));
}
