// Post-processing of the HDR camera image (src/PostProcess.cpp): automatic exposure (histogram),
// bloom (a chain of downsampled textures), the color grading LUT (white balance, contrast,
// lift / gamma / gain, ..., tonemapping baked into a 2D strip of a 3D table) and the uber pass
// that applies all of it in one full-screen draw and writes the camera's output.
//
// Colors in the HDR image are linear and pre-exposed: the renderer multiplied every light by the
// pre-exposure P (meFrame.exposure.x), the exposure it expected. The exposure buffer holds the
// real exposure E of this frame; the uber pass scales by E / P.
// (no me_core.slang: its frame data would take binding 0 of set 0)
#include "me_tier.slang"
#include "me_bloomdown.slang"

float3 meLinearToSRGB(float3 c)
{
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055;
    return select(c <= 0.0031308, lo, hi);
}
float3 meSRGBToLinear(float3 c)  // (of c >= 0)
{
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, float3(2.4, 2.4, 2.4));
    return select(c <= 0.04045, lo, hi);
}

// ------------------------------------------------------------------------------ bindings
struct PostParams
{
    float4 screen;      // source width, height, 1 / width, 1 / height
    float4 exposureA;   // x = mode (0 fixed, 1 automatic), y = exposure of the fixed modes, z = pre-exposure P, w = delta time
    float4 exposureB;   // x = min EV100, y = max EV100, z = speed up (EV/s, darker scene), w = speed down
    float4 exposureC;   // x = histogram low (0..1), y = high, z = compensation (EV), w = metering (0 average, 1 center)
    float4 histogram;   // x = EV100 of bin 0, y = bins per EV, z = bins, w = pixel stride
    float4 bloomA;      // x = threshold, y = knee, z = clamp, w = scatter
    float4 bloomB;      // rgb = tint * intensity, w = 1 when bloom is on
    float4 dirt;        // x = dirt intensity, y = has dirt texture
    float4 grade0;      // white balance LMS coefficients (xyz)
    float4 grade1;      // color filter (rgb)
    float4 grade2;      // x = hue shift (turns), y = saturation (0..2), z = contrast (0..2)
    float4 lift;        // rgb (applied additively), w unused
    float4 gamma;       // rgb (1 / gamma)
    float4 gain;        // rgb
    float4 smhShadows;  // rgb multipliers
    float4 smhMidtones;
    float4 smhHighlights;
    float4 smhRanges;   // shadows start, end, highlights start, end
    float4 splitShadows;    // rgb, w = balance (-1..1)
    float4 splitHighlights; // rgb
    float4 tonemap;     // x = mode, y = AgX look, z = LUT size, w = 1 / (LUT size - 1)
    float4 lutParams;   // uber: 1 / LUT width, 1 / LUT height, LUT size - 1, post exposure multiplier
    float4 vignette0;   // rgb color, w intensity
    float4 vignette1;   // xy center, z smoothness, w rounded (1) or aspect
    float4 lens;        // x = chromatic aberration, y = distortion intensity, z = distortion scale, w = encode sRGB (1)
    float4 grain;       // x = intensity, y = response, z = size (pixels), w = random seed
    float4 output;      // output width, height, 1 / width, 1 / height
    float4 hdr;         // HDR displays: x = the brightest the picture may get (1 = paper white; 0: an SDR picture), y = its scale (paper white / UI white)
};
[[vk::binding(0, 0)]] ConstantBuffer<PostParams> post;
[[vk::binding(1, 0)]] Sampler2D tex0;
[[vk::binding(2, 0)]] Sampler2D tex1;
[[vk::binding(3, 0)]] Sampler2D tex2;
[[vk::binding(4, 0)]] Sampler2D tex3;
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
#if ME_BACKEND_WEBGPU  // WGSL: atomics need an atomic element type
[[vk::binding(6, 0)]] RWStructuredBuffer<Atomic<uint>> histogramBuffer;
#define ME_HISTOGRAM_ADD(i, v) histogramBuffer[i].add(v)
#define ME_HISTOGRAM_GET(i) histogramBuffer[i].load()
#else
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> histogramBuffer;
#define ME_HISTOGRAM_ADD(i, v) InterlockedAdd(histogramBuffer[i], v)
#define ME_HISTOGRAM_GET(i) histogramBuffer[i]
#endif
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> exposureBuffer;  // [0]: x = exposure, y = EV100, w = valid
// The same buffer, read-only: what fragment shaders read (writes there would need fragmentStoresAndAtomics).
[[vk::binding(7, 0)]] StructuredBuffer<float4> exposureRead;

struct PostPush
{
    float4 a;  // per pass: texel size of the source (xy), ...
    float4 b;
};
[[vk::push_constant]] ConstantBuffer<PostPush> pass;

float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// The exposure of this frame relative to the pre-exposure the scene was drawn with.
float exposureRatio()
{
    float4 e = exposureRead[0];
    float p = max(post.exposureA.z, 1e-30);
    return e.w > 0.5 ? e.x / p : 1.0;
}

// ------------------------------------------------------------------------------ automatic exposure
static const uint kBins = 128;
// WebGPU adds straight into the histogram: FXC (Direct3D) refuses atomics on a groupshared array
// coming from WGSL ("used without having been completely initialized"). SPIR-V: a group histogram first.
#if !ME_BACKEND_WEBGPU
groupshared uint sBins[kBins];
#endif

// One sample every `stride` pixels; luminance -> EV100 -> bin; center-weighted metering weighs
// pixels near the middle of the screen more.
[shader("compute")]
[numthreads(16, 16, 1)]
void csHistogram(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
#if !ME_BACKEND_WEBGPU
    if (index < kBins)
        sBins[index] = 0;
    GroupMemoryBarrierWithGroupSync();
#endif
    uint stride = uint(post.histogram.w);
    uint2 pixel = id.xy * stride;
    if (all(pixel < uint2(post.screen.xy)))
    {
        float3 c = ME_LOAD(tex0, int3(pixel, 0)).rgb;
        float lum = luminance(c) / max(post.exposureA.z, 1e-30);  // nits
        float ev = log2(max(lum, 1e-6) * 100.0 / 12.5);
        float bin = clamp((ev - post.histogram.x) * post.histogram.y, 0.0, post.histogram.z - 1.0);
        uint weight = 256;
        if (post.exposureC.w > 0.5)
        {
            float2 uv = (float2(pixel) + 0.5) * post.screen.zw - 0.5;
            uv.x *= post.screen.x * post.screen.w;
            weight = uint(256.0 * exp(-dot(uv, uv) * 5.0)) + 1;
        }
#if ME_BACKEND_WEBGPU
        ME_HISTOGRAM_ADD(uint(bin), weight);
#else
        InterlockedAdd(sBins[uint(bin)], weight);
#endif
    }
#if !ME_BACKEND_WEBGPU
    GroupMemoryBarrierWithGroupSync();
    if (index < kBins && sBins[index] > 0)
        ME_HISTOGRAM_ADD(index, sBins[index]);
#endif
}

groupshared float sCount[kBins];

// One group: the histogram's average EV100 between the low and high percentiles, eased towards
// from the last frame's (adaptation), turned into this frame's exposure.
[shader("compute")]
[numthreads(kBins, 1, 1)]
void csExposure(uint index : SV_GroupIndex)
{
    sCount[index] = float(ME_HISTOGRAM_GET(index));
    GroupMemoryBarrierWithGroupSync();
    if (index != 0)
        return;
    float4 previous = exposureBuffer[0];
    float ev;
    if (post.exposureA.x < 0.5)
    {
        ev = -log2(max(post.exposureA.y, 1e-30) * 1.2);  // fixed modes: as given
    }
    else
    {
        float total = 0;
        for (uint i = 0; i < kBins; ++i)
            total += sCount[i];
        float lo = total * post.exposureC.x, hi = total * post.exposureC.y;
        float sum = 0, weight = 0, running = 0;
        for (uint i = 0; i < kBins; ++i)
        {
            float n = sCount[i];
            // the part of this bin between the percentiles
            float a = clamp(lo - running, 0.0, n);
            float b = clamp(hi - running, 0.0, n);
            float inside = max(b - a, 0.0);
            float binEV = post.histogram.x + (float(i) + 0.5) / post.histogram.y;
            sum += binEV * inside;
            weight += inside;
            running += n;
        }
        float target = weight > 0 ? sum / weight : previous.y;
        target = clamp(target, post.exposureB.x, post.exposureB.y) - post.exposureC.z;
        if (previous.w < 0.5)
        {
            ev = target;  // first frame: no adaptation from garbage
        }
        else
        {
            float dt = post.exposureA.w;
            float speed = target > previous.y ? post.exposureB.w : post.exposureB.z;
            ev = previous.y + (target - previous.y) * (1.0 - exp2(-dt * speed));
        }
    }
    exposureBuffer[0] = float4(1.0 / (1.2 * exp2(ev)), ev, 0, 1);
}

// ------------------------------------------------------------------------------ bloom
// Soft threshold (quadratic knee) and the clamp against fireflies, on exposed colors.
float3 prefilter(float3 c)
{
    c = min(c, post.bloomA.z);
    float brightness = max(c.r, max(c.g, c.b));
    float threshold = post.bloomA.x;
    float knee = threshold * post.bloomA.y + 1e-5;
    float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-5);
    float contribution = max(soft, brightness - threshold) / max(brightness, 1e-5);
    return c * contribution;
}

// What shines gives its glow to a good part of the picture, and only while it is in the picture. A sign that leaves would take that with it
// within the few frames it needs to cross the edge, so walking past neon signs at night made the whole street flicker. On the way to the
// edge its glow goes down to that of a bright sky or a lit wall, which glow the same everywhere: else bright pictures had a dark frame.
float3 easeOut(float3 c, float2 uv, float aspect)
{
    static const float kEdge = 0.2;  // how far from the edge, of the picture's height
    static const float kKept = 1.0;  // (what `prefilter` leaves of something as bright as white and the threshold together)
    float2 inside = saturate(min(uv, 1.0 - uv) * float2(aspect, 1.0) / kEdge);
    inside = inside * inside * (3.0 - 2.0 * inside);
    float kept = min(kKept / max(max(c.r, max(c.g, c.b)), 1e-6), 1.0);
    return c * lerp(kept, 1.0, inside.x * inside.y);
}

// pass.a: xy = texel size of the source, z = 1: 13-tap filter (else 4 taps), w = 1: first (prefilter)
// pass.b: x = 1: tex1 holds the light that thin bright things lost (or won) in temporal anti-aliasing (taa.slang, csTaaGlow); 2: the source is
// the picture that average was made for, so what comes out has the average's brightness anyway: the average itself, one read instead of 14
[shader("compute")]
[numthreads(8, 8, 1)]
void csBloomDown(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    outImage.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    float2 uv = (float2(id.xy) + 0.5) / float2(w, h);
    float2 texel = pass.a.xy;
    float3 c;
    [branch]
    if (pass.b.x > 1.5)
        c = max(tex1.SampleLevel(uv, 0).rgb, 0.0);
    else
        c = pass.a.z > 0.5 ? downsample13(tex0, uv, texel) : downsample4(tex0, uv, texel);
    if (pass.b.x > 0.5 && pass.b.x < 1.5)
    {
        float4 glow = tex1.SampleLevel(uv, 0);
        c = max(c + glow.rgb * glow.a, 0.0);
    }
    if (pass.a.w > 0.5)
        c = easeOut(prefilter(c * exposureRatio()), uv, float(w) / float(h));
    outImage.Store(id.xy, float4(c, 1));
}

// tex0 = this level of the down chain, tex1 = the smaller level already upsampled.
// pass.a: xy = texel size of tex1
[shader("compute")]
[numthreads(8, 8, 1)]
void csBloomUp(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    outImage.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    float2 uv = (float2(id.xy) + 0.5) / float2(w, h);
    float2 t = pass.a.xy;
    // 3x3 tent
    float3 low = tex1.SampleLevel(uv, 0).rgb * 4.0;
    low += (tex1.SampleLevel(uv + float2(-t.x, 0), 0).rgb + tex1.SampleLevel(uv + float2(t.x, 0), 0).rgb +
            tex1.SampleLevel(uv + float2(0, -t.y), 0).rgb + tex1.SampleLevel(uv + float2(0, t.y), 0).rgb) * 2.0;
    low += tex1.SampleLevel(uv + float2(-t.x, -t.y), 0).rgb + tex1.SampleLevel(uv + float2(t.x, -t.y), 0).rgb +
           tex1.SampleLevel(uv + float2(-t.x, t.y), 0).rgb + tex1.SampleLevel(uv + float2(t.x, t.y), 0).rgb;
    low /= 16.0;
    float3 high = tex0.SampleLevel(uv, 0).rgb;
    outImage.Store(id.xy, float4(lerp(high, low, post.bloomA.w), 1));
}

// ------------------------------------------------------------------------------ color grading
// The LUT's input is ARRI LogC: it covers linear 0 .. ~59 with good precision in the darks.
static const float kLogCCut = 0.011361, kLogCA = 5.555556, kLogCB = 0.047996, kLogCC = 0.244161, kLogCD = 0.386036,
                   kLogCE = 5.301883, kLogCF = 0.092819;
float3 linearToLogC(float3 x)
{
    return select(x > kLogCCut, kLogCC * log10(max(kLogCA * x + kLogCB, 1e-10)) + kLogCD, kLogCE * x + kLogCF);
}
float3 logCToLinear(float3 x)
{
    return select(x > kLogCE * kLogCCut + kLogCF, (pow(10.0, (x - kLogCD) / kLogCC) - kLogCB) / kLogCA, (x - kLogCF) / kLogCE);
}

float3 rgbToHsv(float3 c)
{
    float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g));
    float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-10;
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}
float3 hsvToRgb(float3 c)
{
    float4 K = float4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
    float3 p = abs(frac(c.xxx + K.xyz) * 6.0 - K.www);
    return c.z * lerp(K.xxx, saturate(p - K.xxx), c.y);
}

float3 softLight(float3 base, float3 blend)
{
    float3 r1 = 2.0 * base * blend + base * base * (1.0 - 2.0 * blend);
    float3 r2 = sqrt(max(base, 0)) * (2.0 * blend - 1.0) + 2.0 * base * (1.0 - blend);
    return select(blend <= 0.5, r1, r2);
}

// ---- tonemappers (input: exposed linear Rec.709; output: display-linear 0..1, on an HDR display 0..post.hdr.x)

// How bright the picture may get: 1, or what an HDR display has above paper white.
float displayPeak() { return max(post.hdr.x, 1.0); }

// The brightest value that comes out of the LUT's axis (LogC, see linearToLogC): the curves for HDR reach the peak there.
static const float kBrightestInput = 58.8;

// A tone curve for a display with a peak above 1. Up to `pivot` (middle gray) it is the SDR curve, so shadows and midtones
// look the same on both; above, it goes straight on from there and bends towards the peak late.
// sdr: the SDR curve at x; atPivot, slope: its value and derivative at the pivot; top: the largest x there is.
float3 extendCurve(float3 sdr, float3 x, float pivot, float atPivot, float slope, float top, float peak)
{
    float room = peak - atPivot;
    float reach = slope * (top - pivot);
    float3 t = min(slope * max(x - pivot, 0.0), reach);
    float3 y = t;
    if (reach > room)  // (extended Reinhard: the brightest input lands on the peak)
        y = t * (1.0 + t * room / (reach * reach)) / (1.0 + t / room);
    // a display with next to nothing above white: the SDR curve again
    return select(x <= pivot, sdr, lerp(sdr, atPivot + y, saturate(2.0 * (displayPeak() - 1.0))));
}

float3 tonemapNeutral(float3 color)  // Khronos PBR Neutral
{
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return color;
    const float d = displayPeak() - startCompression;
    float newPeak = displayPeak() - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return lerp(color, float3(newPeak, newPeak, newPeak), g);
}

float3 tonemapACES(float3 c)  // ACES RRT + ODT fit (S. Hill)
{
    float3 v = float3(dot(float3(0.59719, 0.35458, 0.04823), c), dot(float3(0.07600, 0.90834, 0.01566), c),
                      dot(float3(0.02840, 0.13383, 0.83777), c));
    float3 a = v * (v + 0.0245786) - 0.000090537;
    float3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    float3 x = v;
    v = a / b;
    if (post.hdr.x > 1.0)
        v = extendCurve(v, x, 0.18, 0.1055912, 0.8665749, kBrightestInput, post.hdr.x);
    return clamp(float3(dot(float3(1.60475, -0.53108, -0.07367), v), dot(float3(-0.10208, 1.10813, -0.00605), v),
                        dot(float3(-0.00327, -0.07276, 1.07602), v)), 0.0, displayPeak());
}

float3 agxContrast(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}
float3 tonemapAgX(float3 c, float look)  // AgX (Troy Sobotka; minimal fit by B. Wrensch)
{
    c = max(c, 0);
    float3 v = float3(0.842479062253094, 0.0423282422610123, 0.0423756549057051) * c.x +
               float3(0.0784335999999992, 0.878468636469772, 0.0784336) * c.y +
               float3(0.0792237451477643, 0.0791661274605434, 0.879142973793104) * c.z;
    const float minEv = -12.47393, maxEv = 4.026069;
    float3 stops = (log2(max(v, 1e-10)) - minEv) / (maxEv - minEv);
    v = agxContrast(saturate(stops));
    if (post.hdr.x > 1.0)
    {
        // AgX's curve is one over stops: straight on in a picture of stops of both, which is a power of the light
        const float pivot = (log2(0.18) - minEv) / (maxEv - minEv);
        const float encoding = look > 0.5 ? 2.2 * 1.35 : 2.2;  // (what the steps below raise it to)
        float p2 = pivot * pivot, p4 = p2 * p2;
        float slope = 93.0 * p4 * pivot - 200.7 * p4 + 127.84 * p2 * pivot - 20.604 * p2 + 0.8596 * pivot + 0.1191;
        float atPivot = agxContrast(float3(pivot, pivot, pivot)).x;
        float light = pow(atPivot, encoding);
        float contrast = encoding * slope / (atPivot * (maxEv - minEv) * 0.6931472);
        float3 straight = light * exp2((stops - pivot) * (maxEv - minEv) * contrast);
        float top = light * exp2((log2(kBrightestInput / 0.18)) * contrast);
        v = pow(extendCurve(pow(max(v, 0.0), encoding), straight, light, light, 1.0, top, post.hdr.x), 1.0 / encoding);
    }
    if (look > 0.5)  // punchy
    {
        v = pow(max(v, 0), 1.35);
        float l = dot(v, float3(0.2126, 0.7152, 0.0722));
        v = l + 1.4 * (v - l);
    }
    float3 o = float3(1.19687900512017, -0.0528968517574562, -0.0529716355144438) * v.x +
               float3(-0.0980208811401368, 1.15190312990417, -0.0980434501171241) * v.y +
               float3(-0.0990297440797205, -0.0989611768448433, 1.15107367264116) * v.z;
    return clamp(pow(max(o, 0), 2.2), 0.0, displayPeak());
}

float3 tonemap(float3 c)
{
    uint mode = uint(post.tonemap.x);
    if (mode == 1)
        return tonemapNeutral(max(c, 0));
    if (mode == 2)
        return tonemapACES(max(c, 0));
    if (mode == 3)
        return tonemapAgX(c, post.tonemap.y);
    if (mode == 4)
    {
        float l = luminance(max(c, 0));
        float3 o = c / (1.0 + l);
        if (post.hdr.x > 1.0)
        {
            const float p = 0.18;
            float mapped = l / (1.0 + l);
            float extended = extendCurve(float3(mapped, mapped, mapped), float3(l, l, l), p, p / (1.0 + p), 1.0 / ((1.0 + p) * (1.0 + p)), kBrightestInput, post.hdr.x).x;
            o *= extended / max(mapped, 1e-10);
        }
        return clamp(o, 0.0, displayPeak());
    }
    return clamp(c, 0.0, displayPeak());
}

static const float3x3 kLinToLms = float3x3(3.90405e-1, 5.49941e-1, 8.92632e-3, 7.08416e-2, 9.63172e-1, 1.35775e-3,
                                           2.31082e-2, 1.28021e-1, 9.36245e-1);
static const float3x3 kLmsToLin = float3x3(2.85847e+0, -1.62879e+0, -2.48910e-2, -2.10182e-1, 1.15820e+0, 3.24281e-4,
                                           -4.18120e-2, -1.18169e-1, 1.06867e+0);

// Everything color grading does to one exposed linear color, ending with the tonemapper.
float3 grade(float3 c)
{
    // white balance (in LMS), color filter
    c = mul(kLmsToLin, mul(kLinToLms, c) * post.grade0.xyz);
    c *= post.grade1.rgb;
    // contrast around middle gray, in a log space
    float3 lc = linearToLogC(max(c, 0));
    float mid = 0.391;  // LogC of 0.18
    c = logCToLinear((lc - mid) * post.grade2.z + mid);
    c = max(c, 0);
    // shadows / midtones / highlights
    float l = luminance(c);
    float s = 1.0 - smoothstep(post.smhRanges.x, post.smhRanges.y, l);
    float h = smoothstep(post.smhRanges.z, post.smhRanges.w, l);
    float m = saturate(1.0 - s - h);
    c = c * post.smhShadows.rgb * s + c * post.smhMidtones.rgb * m + c * post.smhHighlights.rgb * h;
    // lift / gamma / gain
    c = c * post.gain.rgb + post.lift.rgb * (1.0 - saturate(c));
    c = pow(max(c, 0), post.gamma.rgb);
    // split toning (in a gamma space)
    float3 g = pow(max(c, 0), 1.0 / 2.2);
    float t = saturate(luminance(saturate(g)) + post.splitShadows.w);
    g = softLight(g, lerp(float3(0.5, 0.5, 0.5), post.splitShadows.rgb, 1.0 - t));
    g = softLight(g, lerp(float3(0.5, 0.5, 0.5), post.splitHighlights.rgb, t));
    c = pow(max(g, 0), 2.2);
    // hue shift, saturation
    if (post.grade2.x != 0)
    {
        float3 hsv = rgbToHsv(c);
        hsv.x = frac(hsv.x + post.grade2.x);
        c = hsvToRgb(hsv);
    }
    l = luminance(c);
    c = l + (c - l) * post.grade2.y;
    return tonemap(max(c, 0));
}

// The LUT: a strip of N slices of N x N (red across a slice, green down, blue = slice), in LogC.
[shader("compute")]
[numthreads(8, 8, 1)]
void csLut(uint3 id : SV_DispatchThreadID)
{
    uint n = uint(post.tonemap.z);
    if (id.x >= n * n || id.y >= n)
        return;
    float3 lc = float3(id.x % n, id.y, id.x / n) * post.tonemap.w;
    float3 c = grade(logCToLinear(lc));
    outImage.Store(id.xy, float4(c, 1));
}

float3 lutTexel(float3 i)
{
    return tex2.SampleLevel((float2(i.x + i.z * (post.lutParams.z + 1.0), i.y) + 0.5) * post.lutParams.xy, 0).rgb;
}

float3 applyLut(float3 c)
{
    float3 uvw = saturate(linearToLogC(max(c, 0)));
    float3 so = float3(post.lutParams.xy, post.lutParams.z);  // 1 / width, 1 / height, size - 1
    if (post.hdr.x > 0)
    {
        // Between the four corners of a tetrahedron: grays only from grays. Between all eight of a cell a gray also gets
        // some of the colors around it, waves in a bright sky that are far taller where white is not the end.
        float3 p = uvw * so.z;
        float3 i = min(floor(p), so.z - 1.0), f = p - i;
        float most = max(f.x, max(f.y, f.z)), least = min(f.x, min(f.y, f.z)), middle = f.x + f.y + f.z - most - least;
        float3 largest = step(f.yzx, f) * step(f.zxy, f), others = 1.0 - step(f, f.yzx) * step(f, f.zxy);
        return lutTexel(i) * (1.0 - most) + lutTexel(i + largest) * (most - middle) + lutTexel(i + others) * (middle - least) + lutTexel(i + 1.0) * least;
    }
    uvw.z *= so.z;
    float shift = floor(uvw.z);
    float2 uv = uvw.xy * so.z * so.xy + so.xy * 0.5;
    uv.x += shift * so.y;
    float3 a = tex2.SampleLevel(uv, 0).rgb;
    float3 b = tex2.SampleLevel(uv + float2(so.y, 0), 0).rgb;
    return lerp(a, b, uvw.z - shift);
}

// ------------------------------------------------------------------------------ the uber pass
struct PostVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
PostVaryings vsPost(uint vertexId : SV_VulkanVertexID)
{
    PostVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

float hash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float2 distort(float2 uv)
{
    float k = post.lens.y;
    if (abs(k) < 1e-4)
        return uv;
    float2 d = (uv - 0.5) / post.lens.z;
    float r2 = dot(d, d);
    return d * (1.0 + k * 0.4 * r2) + 0.5;  // barrel (k > 0) or pincushion
}

// tex0 = HDR image, tex1 = bloom, tex2 = LUT, tex3 = lens dirt
[shader("fragment")]
float4 psUber(PostVaryings v) : SV_Target
{
    float2 uv = distort(v.uv);
    float3 c;
    if (post.lens.x > 0)
    {
        float2 dir = (uv - 0.5) * post.lens.x * 0.02;
        c = float3(tex0.SampleLevel(uv - dir, 0).r, tex0.SampleLevel(uv, 0).g, tex0.SampleLevel(uv + dir, 0).b);
    }
    else
    {
        c = tex0.SampleLevel(uv, 0).rgb;
    }
    c *= exposureRatio() * post.lutParams.w;  // this frame's exposure, then post exposure
    if (post.bloomB.w > 0.5)
    {
        float3 bloom = tex1.SampleLevel(uv, 0).rgb * post.bloomB.rgb;
        c += bloom;
        if (post.dirt.y > 0.5)
            c += bloom * tex3.SampleLevel(v.uv, 0).rgb * post.dirt.x;
    }
    // vignette (before grading, like a lens)
    if (post.vignette0.w > 0)
    {
        float2 d = abs(v.uv - post.vignette1.xy) * post.vignette0.w;
        d.x *= post.vignette1.w;
        float f = pow(saturate(1.0 - dot(d, d)), post.vignette1.z * 5.0 + 1e-3);
        c *= lerp(post.vignette0.rgb, float3(1, 1, 1), f);
    }
    c = applyLut(c);
    // Film grain, added to the picture as it is stored (sRGB), where a step looks the same on dark and on bright surfaces. Added to linear
    // light it was seven times stronger on a dark window than on a grey wall.
    if (post.grain.x > 0)
    {
        float2 cell = floor(v.position.xy / max(post.grain.z, 0.5));
        float n = hash12(cell + post.grain.w * 61.7) - 0.5;
        float l = luminance(c);
        float amount = post.grain.x * lerp(1.0, 1.0 - sqrt(saturate(l)), post.grain.y);
        c = meSRGBToLinear(max(meLinearToSRGB(c) + n * amount * 0.5, 0.0));
    }
    if (post.lens.w > 0.5)
    {
        if (post.hdr.x > 0)  // half floats, dithered when they become the display's signal (display.slang)
            return float4(meLinearToSRGB(c * post.hdr.y), 1);
        c = meLinearToSRGB(c);
        // triangular dither of +-1 LSB of 8-bit output: no banding in skies and fog
        float r = hash12(v.position.xy + post.grain.w * 13.1) + hash12(v.position.xy * 1.37 + 7.0 + post.grain.w) - 1.0;
        c += r / 255.0;
    }
    return float4(c, 1);
}

// The image is linear (post-processing done, features after it ran): to the stored encoding.
[shader("fragment")]
float4 psEncode(PostVaryings v) : SV_Target
{
    float4 c = tex0.SampleLevel(v.uv, 0);
    if (post.hdr.x > 0)
        return float4(meLinearToSRGB(min(c.rgb, displayPeak()) * post.hdr.y), c.a);
    float r = hash12(v.position.xy) + hash12(v.position.xy * 1.37 + 7.0) - 1.0;
    return float4(meLinearToSRGB(c.rgb) + r / 255.0, c.a);
}

// ------------------------------------------------------------------------------ FXAA / SMAA
// Post-process anti-aliasing of the final (sRGB-encoded) image. pass.a.xy = texel size.
float lumaOf(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

// FXAA (T. Lottes): an edge direction from the 2x2 corners, blurred along it.
[shader("fragment")]
float4 psFxaa(PostVaryings v) : SV_Target
{
    float2 rcp = pass.a.xy;
    float2 uv = v.uv;
    float3 nw = tex0.SampleLevel(uv + float2(-1, -1) * rcp, 0).rgb;
    float3 ne = tex0.SampleLevel(uv + float2(1, -1) * rcp, 0).rgb;
    float3 sw = tex0.SampleLevel(uv + float2(-1, 1) * rcp, 0).rgb;
    float3 se = tex0.SampleLevel(uv + float2(1, 1) * rcp, 0).rgb;
    float4 m = tex0.SampleLevel(uv, 0);
    float lNW = lumaOf(nw), lNE = lumaOf(ne), lSW = lumaOf(sw), lSE = lumaOf(se), lM = lumaOf(m.rgb);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125))
        return m;  // no edge
    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.25 * (1.0 / 8.0), 1.0 / 128.0);
    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcpMin, -8.0, 8.0) * rcp;
    float3 a = 0.5 * (tex0.SampleLevel(uv + dir * (1.0 / 3.0 - 0.5), 0).rgb + tex0.SampleLevel(uv + dir * (2.0 / 3.0 - 0.5), 0).rgb);
    float3 b = a * 0.5 + 0.25 * (tex0.SampleLevel(uv - dir * 0.5, 0).rgb + tex0.SampleLevel(uv + dir * 0.5, 0).rgb);
    float lB = lumaOf(b);
    return float4(lB < lMin || lB > lMax ? a : b, m.a);
}

// SMAA-style morphological AA (orthogonal patterns, no lookup textures): luma edges, then for
// every edge the distance to its two ends and the shape there (does the edge turn up or down),
// the area under the line that rebuilds the original edge (MLAA), and finally a blend of each
// pixel with its neighbors by those areas.
static const float kEdgeThreshold = 0.08;

// tex0 = image. Output: r = an edge on the left of the pixel, g = an edge on its top.
[shader("fragment")]
float4 psSmaaEdges(PostVaryings v) : SV_Target
{
    float2 t = pass.a.xy;
    float l = lumaOf(tex0.SampleLevel(v.uv, 0).rgb);
    float left = lumaOf(tex0.SampleLevel(v.uv + float2(-t.x, 0), 0).rgb);
    float top = lumaOf(tex0.SampleLevel(v.uv + float2(0, -t.y), 0).rgb);
    float right = lumaOf(tex0.SampleLevel(v.uv + float2(t.x, 0), 0).rgb);
    float bottom = lumaOf(tex0.SampleLevel(v.uv + float2(0, t.y), 0).rgb);
    float left2 = lumaOf(tex0.SampleLevel(v.uv + float2(-2 * t.x, 0), 0).rgb);
    float top2 = lumaOf(tex0.SampleLevel(v.uv + float2(0, -2 * t.y), 0).rgb);
    float2 delta = abs(l - float2(left, top));
    float2 edges = step(kEdgeThreshold, delta);
    if (dot(edges, 1) == 0)
        discard;
    // local contrast adaptation: drop edges much weaker than their neighbors
    float maxDelta = max(max(delta.x, delta.y), max(abs(l - right), abs(l - bottom)));
    maxDelta = max(maxDelta, max(abs(left - left2), abs(top - top2)));
    edges *= step(0.5 * maxDelta, delta);
    return float4(edges, 0, 1);
}

// Signed area between the edge (height 0) and the line from (x0, h0) to (x1, h1), over [a, b].
float lineArea(float x0, float h0, float x1, float h1, float a, float b)
{
    float k = (h1 - h0) / max(x1 - x0, 1e-4);
    float ha = h0 + k * (a - x0), hb = h0 + k * (b - x0);
    return 0.5 * (ha + hb) * (b - a);
}

// Height of the line at an end of an edge: +0.5 (it turns towards the other side), -0.5 (towards
// this side), 0 (a straight end).
float endHeight(float crossOther, float crossThis)
{
    return crossOther > 0.5 && crossThis < 0.5 ? 0.5 : (crossThis > 0.5 && crossOther < 0.5 ? -0.5 : 0.0);
}

// tex1 = edges. Output: r = how much this pixel takes from the one above, g = how much the pixel
// above takes from this one, b / a = the same for the left neighbor.
[shader("fragment")]
float4 psSmaaWeights(PostVaryings v) : SV_Target
{
    float2 t = pass.a.xy;
    float2 e = tex1.SampleLevel(v.uv, 0).rg;
    float4 w = 0;
    const int kSteps = 16;
    if (e.g > 0.5)  // an edge on top: search left and right along it
    {
        int dl = 0, dr = 0;
        for (int i = 1; i <= kSteps; ++i)
        {
            if (tex1.SampleLevel(v.uv + float2(-i * t.x, 0), 0).g < 0.5)
                break;
            dl = i;
        }
        for (int i = 1; i <= kSteps; ++i)
        {
            if (tex1.SampleLevel(v.uv + float2(i * t.x, 0), 0).g < 0.5)
                break;
            dr = i;
        }
        // crossing (vertical) edges at both ends: in the row above (other side) or this row
        float2 lEnd = v.uv + float2(-dl * t.x, 0), rEnd = v.uv + float2((dr + 1) * t.x, 0);
        float hl = endHeight(tex1.SampleLevel(lEnd + float2(0, -t.y), 0).r, tex1.SampleLevel(lEnd, 0).r);
        float hr = endHeight(tex1.SampleLevel(rEnd + float2(0, -t.y), 0).r, tex1.SampleLevel(rEnd, 0).r);
        float len = float(dl + dr + 1);
        float a;
        if (hl != 0 && hr != 0 && sign(hl) == sign(hr))  // U shape: two lines meeting in the middle
        {
            float mid = len * 0.5;
            float x = float(dl);
            a = x + 1 <= mid ? lineArea(0, hl, mid, 0, x, x + 1) : (x >= mid ? lineArea(mid, 0, len, hr, x, x + 1)
                                                                         : lineArea(0, hl, mid, 0, x, mid) + lineArea(mid, 0, len, hr, mid, x + 1));
        }
        else
        {
            a = lineArea(0, hl, len, hr, float(dl), float(dl) + 1);
        }
        w.r = saturate(-a);  // the line dips into this pixel's side: this pixel takes from above
        w.g = saturate(a);   // into the pixel above: it takes from this one
    }
    if (e.r > 0.5)  // an edge on the left: search up and down
    {
        int du = 0, dd = 0;
        for (int i = 1; i <= kSteps; ++i)
        {
            if (tex1.SampleLevel(v.uv + float2(0, -i * t.y), 0).r < 0.5)
                break;
            du = i;
        }
        for (int i = 1; i <= kSteps; ++i)
        {
            if (tex1.SampleLevel(v.uv + float2(0, i * t.y), 0).r < 0.5)
                break;
            dd = i;
        }
        float2 tEnd = v.uv + float2(0, -du * t.y), bEnd = v.uv + float2(0, (dd + 1) * t.y);
        float ht = endHeight(tex1.SampleLevel(tEnd + float2(-t.x, 0), 0).g, tex1.SampleLevel(tEnd, 0).g);
        float hb = endHeight(tex1.SampleLevel(bEnd + float2(-t.x, 0), 0).g, tex1.SampleLevel(bEnd, 0).g);
        float len = float(du + dd + 1);
        float a;
        if (ht != 0 && hb != 0 && sign(ht) == sign(hb))
        {
            float mid = len * 0.5;
            float x = float(du);
            a = x + 1 <= mid ? lineArea(0, ht, mid, 0, x, x + 1) : (x >= mid ? lineArea(mid, 0, len, hb, x, x + 1)
                                                                         : lineArea(0, ht, mid, 0, x, mid) + lineArea(mid, 0, len, hb, mid, x + 1));
        }
        else
        {
            a = lineArea(0, ht, len, hb, float(du), float(du) + 1);
        }
        w.b = saturate(-a);
        w.a = saturate(a);
    }
    return w;
}

// tex0 = image, tex1 = weights.
[shader("fragment")]
float4 psSmaaBlend(PostVaryings v) : SV_Target
{
    float2 t = pass.a.xy;
    float4 own = tex1.SampleLevel(v.uv, 0);
    float wTop = own.r, wLeft = own.b;
    float wBottom = tex1.SampleLevel(v.uv + float2(0, t.y), 0).g;  // the pixel below owns that edge
    float wRight = tex1.SampleLevel(v.uv + float2(t.x, 0), 0).a;
    float4 c = tex0.SampleLevel(v.uv, 0);
    float sum = wTop + wBottom + wLeft + wRight;
    if (sum <= 0)
        return c;
    float scale = sum > 0.5 ? 0.5 / sum : 1.0;  // never more than half from the neighbors
    float3 r = c.rgb * (1.0 - sum * scale);
    r += tex0.SampleLevel(v.uv + float2(0, -t.y), 0).rgb * (wTop * scale);
    r += tex0.SampleLevel(v.uv + float2(0, t.y), 0).rgb * (wBottom * scale);
    r += tex0.SampleLevel(v.uv + float2(-t.x, 0), 0).rgb * (wLeft * scale);
    r += tex0.SampleLevel(v.uv + float2(t.x, 0), 0).rgb * (wRight * scale);
    return float4(r, c.a);
}
