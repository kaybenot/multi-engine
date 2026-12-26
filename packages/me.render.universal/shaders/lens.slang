// Light shafts and lens flares (src/LensLight.cpp, docs/design/lens-flares.md). Colors are linear and pre-exposed, like the
// camera image they are added to, and nothing is cut at 1.
//
// Light shafts, in the picture alone: csShaftMask marks what shows the sky (small), csShaftBlur (three passes) averages it
// from every pixel towards the sun, psShafts adds the light the air in front of a pixel scatters.
// Lens flares: csFlareVisibility finds how much of every light is seen, vsFlare / psFlare draw the elements of the looks into
// a texture of half the size, psFlareApply adds it to the picture.
#include "me_tier.slang"
#include "me_depth.slang"

struct LensParams
{
    float4 invViewProj[4];
    float4 camera;        // xyz: position
    float4 target;        // width, height, 1 / width, 1 / height of what is written
    float4 source;        // the same of the depth (or of the picture read)
    float4 sun;           // xy: uv of the sun, z: step of the blur (part of the way to the sun), w: clouds are in tex1
    float4 sunDirection;  // xyz: towards the sun, w: anisotropy
    float4 sunLight;      // rgb: its light, times the effect's intensity; w: 1 / haze distance
    float4 shafts;        // x: range (m)
    float4 flares;        // x: lights, y: width / height of the picture
};
[[vk::binding(0, 0)]] ConstantBuffer<LensParams> lens;
[[vk::binding(1, 0)]] Sampler2D tex0;
[[vk::binding(2, 0)]] Sampler2D tex1;
[[vk::binding(3, 0)]] Sampler2D tex2;
[[vk::binding(4, 0)]] Sampler2D tex3;
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
// lights: 2 float4 each, then elements: 7 float4 each (LensLight.cpp)
[[vk::binding(6, 0)]] StructuredBuffer<float4> records;
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> visibility;       // written
[[vk::binding(7, 0)]] StructuredBuffer<float4> visibilityRead;     // read (one buffer, two views of it: vertex shaders may not write in WebGPU)

struct LensPush
{
    float4 a;  // x: the first element of the draw
    float4 b;
};
[[vk::push_constant]] ConstantBuffer<LensPush> push;

static const float PI = 3.14159265358979;

// ================================================================================== light shafts

[shader("compute")]
[numthreads(8, 8, 1)]
void csShaftMask(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(lens.target.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * lens.target.zw;
    int2 last = int2(lens.source.xy) - 1;
    float open = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        float2 at = uv + (float2(i & 1, i >> 1) - 0.5) * 0.5 * lens.target.zw;
        int2 px = clamp(int2(at * lens.source.xy), int2(0, 0), last);
        open += meDepthIsFar(ME_LOAD(tex0, int3(px, 0)).r) ? 0.25 : 0.0;
    }
    if (lens.sun.w > 0.5)
        open *= tex1.SampleLevel(uv, 0).a;
    outImage.Store(id.xy, float4(open, 0, 0, 1));
}

// Eight taps on the way to the sun; three passes with steps eight times as long make 512.
[shader("compute")]
[numthreads(8, 8, 1)]
void csShaftBlur(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(lens.target.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * lens.target.zw;
    float2 way = (lens.sun.xy - uv) * lens.sun.z;
    float sum = 0.0, count = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float2 at = uv + way * float(i);
        if (any(at < 0.0) || any(at > 1.0))  // (the sun is outside: what is in the picture stands for the rest)
            break;
        sum += tex0.SampleLevel(at, 0).r;
        count += 1.0;
    }
    outImage.Store(id.xy, float4(sum / max(count, 1.0), 0, 0, 1));
}

struct PostVaryings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

float4x4 columns(float4 c0, float4 c1, float4 c2, float4 c3)
{
    return float4x4(c0.x, c1.x, c2.x, c3.x, c0.y, c1.y, c2.y, c3.y, c0.z, c1.z, c2.z, c3.z, c0.w, c1.w, c2.w, c3.w);
}

[shader("fragment")]
float4 psShafts(PostVaryings v) : SV_Target
{
    float depth = ME_LOAD(tex0, int3(int2(v.position.xy), 0)).r;
    float open = tex1.SampleLevel(v.uv, 0).r;
    bool far = meDepthIsFar(depth);
    float4 world = mul(columns(lens.invViewProj[0], lens.invViewProj[1], lens.invViewProj[2], lens.invViewProj[3]),
                       float4(v.uv * 2.0 - 1.0, far ? 0.001 : depth, 1.0));
    float3 ray = world.xyz / world.w - lens.camera.xyz;
    float distance = length(ray);
    float g = lens.sunDirection.w;
    float cosine = dot(ray / max(distance, 1e-5), lens.sunDirection.xyz);
    float phase = (1.0 - g * g) / (4.0 * PI * pow(max(1.0 + g * g - 2.0 * g * cosine, 1e-4), 1.5));
    float air = far ? lens.shafts.x : min(distance, lens.shafts.x);
    float scattered = 1.0 - exp(-air * lens.sunLight.w);
    return float4(lens.sunLight.rgb * (phase * scattered * open), 0.0);
}

// ================================================================================== lens flares

// lights[i]: xy: uv, z: the raw depth in front of which something covers it, w: radius of its disk in heights of the picture;
//            x: strength, y: clouds cover it
[shader("compute")]
[numthreads(16, 1, 1)]
void csFlareVisibility(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= uint(lens.flares.x))
        return;
    float4 place = records[id.x * 2];
    float4 more = records[id.x * 2 + 1];
    float seen = 0.0;
    static const int kTaps = 48;
    for (int i = 0; i < kTaps; ++i)
    {
        // a spiral that fills the disk evenly
        float radius = sqrt((float(i) + 0.5) / float(kTaps)) * place.w;
        float angle = float(i) * 2.39996323;
        float2 at = saturate(place.xy + float2(cos(angle) / lens.flares.y, sin(angle)) * radius);
        int2 px = min(int2(at * lens.source.xy), int2(lens.source.xy) - 1);
        if (!meDepthInFront(ME_LOAD(tex0, int3(px, 0)).r, place.z))
            seen += 1.0;
    }
    seen /= float(kTaps);
    if (more.y > 0.5 && lens.sun.w > 0.5)
        seen *= tex1.SampleLevel(saturate(place.xy), 0).a;
    visibility[id.x] = float4(seen * more.x, 0, 0, 0);
}

struct FlareVaryings
{
    float4 position : SV_Position;
    float2 local : TEXCOORD0;                       // -1..1 across the element
    nointerpolation float4 shape : TEXCOORD1;       // x: LensFlareShape, y: softness, z: hollow, w: size of red against blue
    nointerpolation float4 blades : TEXCOORD2;      // x: count, y: roundness, z: rotation, w: mip of the texture
    nointerpolation float4 clip : TEXCOORD3;        // xy: middle of the circle that cuts it, z: its radius (0: none)
    nointerpolation float4 color : TEXCOORD4;
    nointerpolation float2 shift : TEXCOORD5;       // of red against blue
    nointerpolation float2 stretch : TEXCOORD6;     // half the size in heights of the picture: circles that cut stay circles
};

[shader("vertex")]
FlareVaryings vsFlare(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    static const float2 corners[6] = { float2(-1, -1), float2(1, -1), float2(-1, 1), float2(-1, 1), float2(1, -1), float2(1, 1) };
    uint at = uint(lens.flares.x) * 2 + (uint(push.a.x) + instance) * 7;
    float4 place = records[at];         // xy: middle (uv), zw: half the size (heights)
    float4 turn = records[at + 1];      // cos, sin, shape, light
    float4 color = records[at + 2];     // rgb, softness
    float4 blades = records[at + 3];    // hollow, count, roundness, rotation
    float4 spread = records[at + 4];    // red against blue: xy shift, z size; w: radius of the circle that cuts it
    float4 cut = records[at + 5];       // its middle, how far the quad reaches in x and y
    float4 last = records[at + 6];      // mip
    float seen = visibilityRead[uint(turn.w)].x;

    FlareVaryings v;
    v.local = corners[vertex] * cut.zw;
    float2 p = v.local * place.zw;
    p = float2(p.x * turn.x - p.y * turn.y, p.x * turn.y + p.y * turn.x);
    float2 uv = place.xy + float2(p.x / lens.flares.y, p.y);
    v.position = seen > 0.0 ? float4(uv * 2.0 - 1.0, 0.5, 1.0) : float4(2, 2, 0.5, 1);  // (covered: nothing to draw)
    v.shape = float4(turn.z, color.w, blades.x, spread.z);
    v.blades = float4(blades.yzw, last.x);
    v.clip = float4(cut.xy, spread.w, 0);
    v.color = float4(color.rgb * seen, 1);
    v.shift = spread.xy;
    v.stretch = place.zw;
    return v;
}

// The opening of the aperture: 0 in the middle, 1 on its edge.
float aperture(float2 p, float4 blades)
{
    float r = length(p);
    if (blades.x < 3.0)
        return r;
    float part = 2.0 * PI / blades.x;
    float a = atan2(p.y, p.x) - blades.z;
    a = a - part * floor(a / part) - 0.5 * part;
    return lerp(r * cos(a) / cos(0.5 * part), r, blades.y);
}

float ghost(float2 p, FlareVaryings v)
{
    float d = aperture(p, v.blades);
    float edge = 1.0 - smoothstep(1.0 - max(v.shape.y, 1e-3), 1.0, d);
    float d2 = min(d * d, 1.0);
    return edge * lerp(1.0, d2 * d2, v.shape.z);
}

float ring(float2 p, FlareVaryings v)
{
    float width = max(v.shape.y, 1e-3);
    float t = (length(p) - (1.0 - width)) / width;
    return exp(-4.0 * t * t);
}

float glow(float2 p, FlareVaryings v)
{
    float r2 = dot(p, p), core = max(v.shape.y * v.shape.y, 1e-6);
    float window = saturate(1.0 - r2);
    return window * window / (1.0 + r2 / core);
}

// Light bent at the straight edges of the blades: a ray across each of them.
float starburst(float2 p, FlareVaryings v)
{
    if (v.blades.x < 3.0)
        return glow(p, v);
    int count = int(v.blades.x);
    int rays = (count & 1) != 0 ? count : count / 2;  // (opposite blades make the same one)
    float width = max(v.shape.y, 1e-4), sum = 0.0;
    float window = saturate(1.0 - dot(p, p));
    for (int i = 0; i < rays; ++i)
    {
        float a = v.blades.z + (float(i) + 0.5) * 2.0 * PI / v.blades.x;
        float2 d = float2(cos(a), sin(a));
        float across = (p.x * d.y - p.y * d.x) / width, along = dot(p, d) / (8.0 * width);
        sum += exp(-across * across) / (1.0 + along * along);
    }
    return sum * window * window;
}

float streak(float2 p, FlareVaryings v)
{
    float across = p.y / max(v.shape.y, 1e-4), along = saturate(1.0 - abs(p.x));
    return exp(-across * across) * along * along;
}

float element(float2 p, FlareVaryings v)
{
    int shape = int(v.shape.x + 0.5);
    if (shape == 0) return ghost(p, v);
    if (shape == 1) return ring(p, v);
    if (shape == 2) return glow(p, v);
    if (shape == 3) return starburst(p, v);
    return streak(p, v);
}

[shader("fragment")]
float4 psFlare(FlareVaryings v) : SV_Target
{
    // red, green and blue lie a little apart and are not of the same size
    float2 red = (v.local - v.shift * 0.5) / max(1.0 + 0.5 * v.shape.w, 0.05);
    float2 blue = (v.local + v.shift * 0.5) / max(1.0 - 0.5 * v.shape.w, 0.05);
    float3 light;
    if (v.shape.x > 4.5)
    {
        float2 r = red * 0.5 + 0.5, g = v.local * 0.5 + 0.5, b = blue * 0.5 + 0.5;
        float4 tr = tex0.SampleLevel(r, v.blades.w), tg = tex0.SampleLevel(g, v.blades.w), tb = tex0.SampleLevel(b, v.blades.w);
        light = float3(all(abs(red) <= 1.0) ? tr.r * tr.a : 0.0, all(abs(v.local) <= 1.0) ? tg.g * tg.a : 0.0, all(abs(blue) <= 1.0) ? tb.b * tb.a : 0.0);
    }
    else
        light = float3(element(red, v), element(v.local, v), element(blue, v));
    if (v.clip.z > 0.0)
    {
        float edge = length((v.local - v.clip.xy) * v.stretch) / v.clip.z;
        light *= 1.0 - smoothstep(0.94, 1.0, edge);
    }
    return float4(light * v.color.rgb, 0.0);
}

[shader("fragment")]
float4 psFlareApply(PostVaryings v) : SV_Target
{
    float4 color = ME_LOAD(tex0, int3(int2(v.position.xy), 0));
    return float4(color.rgb + tex1.SampleLevel(v.uv, 0).rgb, color.a);
}
