// Screen-space global illumination (src/ScreenSpaceGI.cpp, docs/design/ssgi.md §4-5, §16): diffuse light
// bounced off what is on screen, at a low resolution, as spherical harmonics (luminance L1 + chroma
// L0, YCoCg) that materials evaluate for their own normal (me_lighting.slang: meIndirectDiffuse).
//
//   csSsgiSurfaces  what the trace asks about the surface of a sample, once per 2 x 2 pixels instead of once per sample: its
//                   normal, where it was last frame and whether the color history still knows it, whether it moves
//   csSsgiTrace     horizons with a visibility bitmask (Therrien, Levesque, Gilet 2023): per slice 32
//                   sectors of the normal's hemisphere; a sample covers the sectors between its front
//                   and back (a constant thickness), or, when it lies on one surface with the previous
//                   sample, everything between the two; newly covered sectors take last frame's color
//                   history at the sample; sectors nothing covers take the pixel's base light (meBaseRadiance, me_baselight.slang)
//                   where the sky is behind them, else the light of what was found. A
//                   pixel whose base light is complete (a lightmap) only looks for objects that are not in it
//   csSsgiTemporal  accumulation over frames: motion vectors, rejection by depth and normal, history
//                   length per pixel, the luminance's second moment (its variance); the history is counted
//                   shorter when it is further from this frame's samples around the pixel than their noise,
//                   and kept short for a few frames after the trace saw a moving object
//   csSsgiFilter    joint bilateral a-trous 3 x 3 (plane distance, normal, luminance against its variance)
//   csSsgiStabilize the filter's result averaged with last frame's, within the noise: no flicker without temporal anti-aliasing
//   csSsgiLedges    the light of what is narrower than a texel, where the texels around it face elsewhere (Full tier)
//
// Set 0 is the frame set (meFrame, the sky's harmonics, light records: the base light), set 1 the screen pass layout
// (ScreenEffects::screenSet): 0 parameters, 1-8 textures, 9-10 samplers, 11-14 storage images.
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"
#include "me_ssgisurface.slang"
#include "me_lightmemory.slang"

struct SsgiParams
{
    float4 uvToView;  // meScreenViewRay of the (jittered) projection the depth was drawn with
    float4 low;       // xy = this pass's (low) resolution, zw = 1 / it
    float4 full;      // xy = render resolution, zw = 1 / it
    float4 trace;     // x = radius (m), y = thickness (m), z = max radius (full-resolution pixels), w = samples per side
    float4 trace2;    // x = slices, y = frame (noise), z = history exposure ratio (0: no color history), w = history mips
    float4 light;     // x = bounce (screen light multiplier), y = fallback multiplier, z = full / low pixels (2, 4), w = depth pyramid mips
    float4 temporal;  // x = max history (frames), y = 1: no history (reset), z = anti-lag (times the noise), w = debug (2: raw)
    float4 filter;    // accumulation: x = how much a history grows per frame after its 4th, y = how many times its mean a sample may
                      // exceed it by; filter passes: x = a-trous step (low-res pixels), y = luminance tolerance (times its noise),
                      // z = debug (1, 2: no filter);
                      // trace / temporal: w = this frame's pre-exposure over the history's
    MELightMemory memory;  // trace
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiParams> sp;
[[vk::binding(1, 1)]] Texture2D<float4> tex0;
[[vk::binding(2, 1)]] Texture2D<float4> tex1;
[[vk::binding(3, 1)]] Texture2D<float4> tex2;
[[vk::binding(4, 1)]] Texture2D<float4> tex3;
[[vk::binding(4, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> surfaceLights;  // trace: the objects' light records (full resolution; meDecodeBaseLight)
[[vk::binding(5, 1)]] Texture2D<float4> tex4;
[[vk::binding(5, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> surfaces;  // trace: SsgiSurface, half resolution, SSGI_SURFACE_MIPS mips
[[vk::binding(6, 1)]] Texture2D<float4> tex5;
[[vk::binding(7, 1)]] Texture2D<float4> tex6;
#if !ME_TIER_COMPAT
[[vk::binding(7, 1)]] Texture3D<float4> memoryProbes;  // trace: the light around the camera (me_lightmemory.slang)
[[vk::binding(8, 1)]] Texture3D<float4> memoryDistances;
#endif
[[vk::binding(8, 1)]] Texture2D<float4> tex7;  // motion vectors (full resolution, uv units, this frame - last)
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outA;  // luminance SH
[[vk::binding(12, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outB;  // Co, Cg, visibility, depth (trace: negative = saw a moving object)
[[vk::binding(13, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outC;   // oct normal, history (meSsgiHistoryFrames), luminance second moment
[[vk::binding(11, 1)]] [[vk::image_format("rgba16ui")]] ME_WRITE_TEXTURE(Texture2D)<uint4> outSurface0;  // csSsgiSurfaces: its mips
[[vk::binding(12, 1)]] [[vk::image_format("rgba16ui")]] ME_WRITE_TEXTURE(Texture2D)<uint4> outSurface1;
[[vk::binding(13, 1)]] [[vk::image_format("rgba16ui")]] ME_WRITE_TEXTURE(Texture2D)<uint4> outSurface2;
[[vk::binding(14, 1)]] [[vk::image_format("rgba16ui")]] ME_WRITE_TEXTURE(Texture2D)<uint4> outSurface3;

static const float SSGI_PI = 3.14159265358979;
static const float SSGI_Y0 = 0.282095;
static const float SSGI_Y1 = 0.488603;
// After the trace saw a moving object (a character passing by: it occludes and lights what is around it), the
// pixel's history is at most SSGI_DYNAMIC_HISTORY frames, growing back to the full length over SSGI_DYNAMIC_FRAMES
// frames. (A long history kept the occlusion of where the character was for a third of a second: a dark trail on the
// ground behind it. Nothing else rejects that history: the ground does not move.)
static const float SSGI_DYNAMIC_FRAMES = 8.0;
static const float SSGI_DYNAMIC_HISTORY = 4.0;
// csSsgiStabilize: the frames it averages at most, and how far the light may be from the last frames' besides its noise.
// csSsgiTemporal: the frames of the short average that notices changes of the light.
static const float SSGI_WATCH_FRAMES = 6.0;
static const float SSGI_STEADY_FRAMES = 32.0;
static const float SSGI_STEADY = 0.02;

// The full-resolution pixel a low-resolution one stands for (the top-left of its block).
int2 ssgiFullPixel(uint2 id) { return int2(id) * int(sp.light.z); }

// The normal of the surface a low-resolution texel stands for (tex0 = depth pyramid, tex1 = the prepass normals).
float3 ssgiSurfaceNormal(int2 p, float depth)
{
    return meScreenSurfaceNormal(tex0, tex1, p, depth, sp.light.z * 0.5, sp.uvToView, sp.full, meInvViewMatrix());
}

// ------------------------------------------------------------------------------ SH (luminance L1, chroma L0)
struct SsgiSH
{
    float4 y;    // L0, L1 (x, y, z) of the luminance
    float2 cocg; // L0 of the chroma
};
void ssgiAdd(inout SsgiSH sh, float3 rgb, float3 dirWS, float weight)
{
    float3 ycc = meRgbToYCoCg(rgb) * weight;
    sh.y += ycc.x * float4(SSGI_Y0, SSGI_Y1 * dirWS.x, SSGI_Y1 * dirWS.y, SSGI_Y1 * dirWS.z);
    sh.cocg += ycc.yz * SSGI_Y0;
}

// A slice angle (from the view direction, signed toward the slice's + side) relative to the projected normal's
// angle -> 0..1 over the normal's hemisphere in the slice (0: the - side's horizon, 1: the + side's).
float ssgiSector(float relativeAngle) { return (clamp(relativeAngle, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI; }

// A mask of the sectors between a and b (0..1 over the hemisphere), 32 sectors.
uint ssgiSectors(float a, float b)
{
    a = saturate(a);
    b = saturate(b);
    if (b <= a)
        return 0u;
    uint start = min(uint(a * 32.0), 31u);
    uint count = min(uint(ceil((b - a) * 32.0)), 32u - start);
    return (count >= 32u ? 0xFFFFFFFFu : ((1u << count) - 1u)) << start;
}

// acos to ~1e-4 rad without the library call (Abramowitz & Stegun 4.4.45).
float ssgiAcos(float x)
{
    x = clamp(x, -1.0, 1.0);
    float a = abs(x);
    float r = ((-0.0187293 * a + 0.0742610) * a - 0.2121144) * a + 1.5707288;
    r *= sqrt(max(1.0 - a, 0.0));
    return x < 0.0 ? SSGI_PI - r : r;
}

// ------------------------------------------------------------------------------ the samples' surfaces
// tex0 = depth pyramid, tex1 = prepass normals, tex2 = last frame's color history, tex7 = motion vectors.
//
// Each sample of the trace needs its surface's normal, its place in last frame's image, the depth there and its motion: four
// reads of full-resolution images, far apart for the far samples (nothing of them is in the caches). They depend on the surface
// alone, not on the pixel that asks, so they are worked out here once for each texel of the depth pyramid's mip 1 and packed
// into 8 bytes. Mip k holds the same pixels as the pyramid's mip k + 1: far samples read few, neighboring texels.
[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiSurfaces(uint3 id : SV_DispatchThreadID)
{
    const int2 size = max(int2(sp.full.xy) >> 1, int2(1, 1));
    if (any(int2(id.xy) >= size))
        return;
    const int2 pixel = int2(id.xy) << 1;
    const float2 uv = (float2(pixel) + 0.5) * sp.full.zw;
    const float depth = tex0.Load(int3(pixel, 0)).r;
    SsgiSurface s;
    s.normal = 0;
    s.moved = 0;
    s.valid = 0.0;
    s.moving = false;
    s.complete = false;
    if (!meScreenIsSky(depth))
    {
        const float4 n = tex1.Load(int3(pixel, 0));
        if (n.a > 0.5)
            s.normal = normalize(mul(meViewMatrix(), float4(n.xyz * 2.0 - 1.0, 0.0)).xyz);
        if (meSurfaceLightsDrawn())
            s.complete = meBaseComplete(meDecodeBaseLight(surfaceLights.Load(int3(pixel, 0))));
        const float4x4 prevViewProj = meColumns(meFrame.prevViewProj[0], meFrame.prevViewProj[1], meFrame.prevViewProj[2], meFrame.prevViewProj[3]);
        const float3 positionWS = mul(meInvViewMatrix(), float4(meScreenViewPosition(uv, depth, sp.uvToView), 1.0)).xyz;
        float prevDepthW;
        float2 puv = meScreenPrevUv(positionWS, prevViewProj, prevDepthW);
        // a moving object (its motion vector says it was elsewhere than the camera's motion alone would put
        // it): last frame's color where the object was, and the history of the pixels it is seen from must stay short
        const float2 moved = meScreenReproject(uv, tex7.Load(int3(pixel, 0)).xy);
        s.moving = any(abs(moved - puv) * sp.full.xy > 1.0);
        if (s.moving)
            puv = moved;
        s.moved = puv - uv;
        const float2 edge = min(puv, 1.0 - puv);
        const float onScreen = saturate(min(edge.x, edge.y) * 50.0);
        if (sp.trace2.z > 0.0 && onScreen > 0.0)
        {
            // a hole in the history (freshly uncovered): the depth of the pixel it lands on (mip 0: the
            // exact pixel, valid however the camera moved; a coarse mip's depth is one pixel of a block that
            // no longer lines up after the camera moved, and every far sample was a "hole" in motion)
            const int2 hp = clamp(int2(puv * sp.full.xy), int2(0, 0), int2(sp.full.xy) - 1);
            const float histDepth = tex2.Load(int3(hp, 0)).a;
            const float rel = abs(histDepth - prevDepthW) / max(prevDepthW, 1e-3);
            s.valid = (s.moving ? 1.0 : saturate(2.0 - rel * 10.0)) * onScreen;  // (a moving object's last depth is unknown)
        }
    }
    const uint4 packed = ssgiPackSurface(s);
    outSurface0.Store(id.xy, packed);
    if (all((id.xy & 1u) == 0u) && all(int2(id.xy >> 1) < max(size >> 1, int2(1, 1))))
        outSurface1.Store(id.xy >> 1, packed);
    if (all((id.xy & 3u) == 0u) && all(int2(id.xy >> 2) < max(size >> 2, int2(1, 1))))
        outSurface2.Store(id.xy >> 2, packed);
    if (all((id.xy & 7u) == 0u) && all(int2(id.xy >> 3) < max(size >> 3, int2(1, 1))))
        outSurface3.Store(id.xy >> 3, packed);
}

// ------------------------------------------------------------------------------ trace
// tex0 = depth pyramid (linear view depth; a texel of mip k is the full-resolution pixel texel 2^k), tex1 = prepass
// normals (world, full resolution), tex2 = last frame's color history (rgb pre-exposed, a = its view depth; mips), surfaces =
// what csSsgiSurfaces wrote, tex5 = last frame's accumulated B (visibility).
// outA = luminance SH, outB = (Co, Cg, visibility, view depth).
//
// Per slice and side: `steps` samples within the radius (denser near the pixel), then SSGI_FAR ones up to the screen's
// edge (even in the logarithm of the distance). Every distance is jittered per pixel and frame, without gaps between one
// sample's range and the next: the accumulation sees everything in the slice (a range no sample covers is a dark ring
// around every lamp). A sample covers its own thickness; when one surface, or two that meet in a corner, lead from the
// previous sample of its side to it, it covers everything between the two as well.
//
// What no sample covered (docs/design/ssgi.md, section 20). A ray that never ends goes to the point of the screen where
// the camera looks in the same direction. What is there tells what the ray meets:
//   the sky               it gets there: the base light in its direction (the sky, AmbientLight, probes)
//   a surface             it ends behind something first. A sample would have found it with more of them: the average light
//                         of the directions that were found
//   no point on screen    where its side of the slice leaves the screen into the sky, it gets there too. If it runs into the
//                         surface the side ended on, were that surface to go on, it gets its light.
//                         Otherwise the screen cannot say: the base light times the openness of the pixel, from the known
//                         directions, and as far as they are few, how open the view was last frame (closed: a room)
static const int SSGI_FAR = 2;
// From here to there, in steps of the grid around the camera, light goes over from the picture to the grid (ssgi.md, section 30).
static const float2 SSGI_TO_GRID = float2(1.0, 2.5);

struct SsgiSeen  // a surface a sample found
{
    float3 position;  // view space
    float3 normal;    // view space; 0: unknown
    float3 radiance;  // toward the pixel, last frame
    float valid;      // 0..1: how much of it is known
    float2 historyUv; // where it was in last frame's color, and the mip to read there
    float historyMip;
    bool lit;         // radiance was looked up
};

// The light a sample's surface gives off along -front (view space, from the pixel to the sample), from last frame's color. From a
// mip that grows with the distance, filtered (a point load of a coarse mip jumped from block to block as the image moved:
// blotches crawling with the camera). The surface must face the pixel: its back gives no light, it only occludes.
float3 ssgiLight(SsgiSeen seen, float3 front)
{
    float facing = dot(seen.normal, seen.normal) > 0.5 ? saturate(-dot(seen.normal, front) * 4.0 + 0.25) : 1.0;
    return tex2.SampleLevel(linearSampler, seen.historyUv, seen.historyMip).rgb * (sp.trace2.z * sp.light.x * facing);
}

// Is the sky at this place of the screen (a coarse look)?
bool ssgiSkyAt(float2 uv)
{
    int mip = int(min(3.0, sp.light.w - 1.0));
    int2 size = max(int2(sp.full.xy) >> mip, int2(1, 1));
    return meScreenIsSky(tex0.Load(int3(clamp(int2(uv * sp.full.xy) >> mip, int2(0, 0), size - 1), mip)).r);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiTrace(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.low.xy)))
        return;
    int2 fp = min(ssgiFullPixel(id.xy), int2(sp.full.xy) - 1);
    float2 uv = (float2(fp) + 0.5) * sp.full.zw;
    float depth = tex0.Load(int3(fp, 0)).r;
    if (meScreenIsSky(depth))
    {
        outA.Store(id.xy, 0);
        outB.Store(id.xy, float4(0, 0, 1, ME_SCREEN_SKY_DEPTH));
        return;
    }
    float4x4 view = meViewMatrix();
    float4x4 invView = meInvViewMatrix();
    float3 P = meScreenViewPosition(uv, depth, sp.uvToView);
    float3 nWS = ssgiSurfaceNormal(fp, depth);
    float3 N = normalize(mul(view, float4(nWS, 0.0)).xyz);
    float3 V = normalize(-P);
    if (dot(N, V) < 0.0)
        N = normalize(N - V * (dot(N, V) * 1.01));  // a normal facing away (interpolation, two-sided): onto the visible side
    float3 positionWS = mul(invView, float4(P, 1.0)).xyz;
    MEBaseLight base = meNoBaseLight();
    if (meSurfaceLightsDrawn())
        base = meDecodeBaseLight(surfaceLights.Load(int3(fp, 0)));
    bool complete = meBaseComplete(base);
    const MEBasePlace place = meBasePlace(base, positionWS, nWS);

    float radius = sp.trace.x;
    float thickness = sp.trace.y;
    float radiusPx = min(radius / max(depth, 0.05) * sp.full.y / (2.0 * abs(sp.uvToView.y)), sp.trace.z);
    int steps = int(sp.trace.w);
    int slices = int(sp.trace2.x);
    float pyramidMip = sp.light.w - 1.0;
    // over a complete base light only what moving objects change is collected (the light itself is added where the surface is
    // lit, at full resolution): directions nothing moving covers add nothing
    float fallbackScale = complete ? 0.0 : sp.light.y;
    float baked = complete ? 1.0 : place.probes.weight;  // how far the base light knows what is off the screen
    float2 noise = meScreenSequence(id.xy, uint(sp.trace2.y));
    MEMemorySample memory = meMemoryNone();
#if !ME_TIER_COMPAT
    if (sp.memory.shift.w > 0.5 && !complete && baked < 0.99)
    {
        const float4 corners[3] = {float4(sp.memory.corner[0]), float4(sp.memory.corner[1]), float4(sp.memory.corner[2])};
        memory = meMemoryAt(corners, sp.memory.size.x, memoryProbes, memoryDistances, positionWS + sp.memory.shift.xyz, nWS);
    }
#endif
    const float gridKnown = memory.known * (1.0 - baked);
    const float worldCell = sp.memory.size.x * clamp(depth / (sp.memory.size.x * 7.0), 1.0, 4.0);  // from probe to probe about here
    const float memoryCell = lerp(worldCell, meFrame.lightMemoryHome[4].w, meMemoryInHome(meMemoryToHome(positionWS)) * meFrame.lightMemoryHome[3].w);
    // Leaves, folds of cloth, a grille: the texel shows another of them in every frame of a movement, and what the picture has around each is
    // another light every time. The grid has one for the place, whatever the material.
    float ragged = 0.0;
    if (gridKnown > 0.0)
    {
        const int apart = max(int(round(sp.full.x / sp.low.x)), 1);
        for (int i = 0; i < 8; ++i)
        {
            const int k = i + (i > 3 ? 1 : 0);
            const int2 q = clamp(fp + (int2(k % 3, k / 3) - 1) * apart, int2(0, 0), int2(sp.full.xy) - 1);
            const float d = tex0.Load(int3(q, 0)).r;
            if (!meScreenIsSky(d) && abs(d - depth) < 0.15 * depth)
                ragged += step(0.012 * depth, abs(dot(N, meScreenViewPosition((float2(q) + 0.5) * sp.full.zw, d, sp.uvToView) - P)));
        }
        ragged = smoothstep(3.0, 6.0, ragged);  // (3: the texels beyond a straight edge or corner of a wall)
    }
    const float2 toGrid = lerp(SSGI_TO_GRID, float2(0.1, 0.4), ragged);
    const float memorySky = saturate(memory.sky / max(memory.known, 1e-4));  // how much of the sky the place sees

    SsgiSH sh;
    sh.y = 0;
    sh.cocg = 0;
    SsgiSH offSh;  // fallback of the directions the screen cannot show (times the openness at the end)
    offSh.y = 0;
    offSh.cocg = 0;
    float4 offBasis = 0;   // the harmonics basis of those directions, weighted
    float dynamicWeight = 0.0;  // measure of the sectors covered by moving objects
    float3 knownLight = 0;  // light of the covered sectors whose history is valid, and their measure
    float knownWeight = 0.0;
    float4 holeBasis = 0;   // the harmonics basis of directions that end on a surface whose light is not known, weighted
    float visOpen = 0.0, visClosed = 0.0, visOff = 0.0, visOffOpen = 0.0;  // cosine-weighted measures (the visibility)
    float sliceMeasure = SSGI_PI / float(slices);  // dphi of one slice (both sides of it)
    const float sectorAngle = SSGI_PI / 32.0;

    // ([loop]: unrolled, the code does not fit into a GPU's instruction cache and needs more registers)
    [loop] for (int s = 0; s < slices; ++s)
    {
        float phi = (float(s) + noise.x) / float(slices) * SSGI_PI;
        float2 dir = float2(cos(phi), sin(phi));  // in uv units (y down)
        // the slice: its direction in view space (from where the screen direction goes at this depth)
        float3 towards = meScreenViewPosition(uv + dir * sp.full.zw * 4.0, depth, sp.uvToView) - P;
        float3 ortho = towards - V * dot(towards, V);
        if (dot(ortho, ortho) < 1e-12)
            continue;
        ortho = normalize(ortho);  // + side of the slice, orthogonal to V
        float3 axis = cross(ortho, V);
        float3 projN = N - axis * dot(N, axis);
        float projLen = length(projN);
        if (projLen < 1e-4)
            continue;
        projN /= projLen;
        float n = (dot(projN, ortho) >= 0.0 ? 1.0 : -1.0) * ssgiAcos(dot(projN, V));
        // the 8 groups of 4 sectors: |sin| of their angle from the view direction (the solid angle's measure in
        // this parametrization)
        float groupSin[8];
        for (int g = 0; g < 8; ++g)
            groupSin[g] = abs(sin((float(g) + 0.5) / 8.0 * SSGI_PI - SSGI_PI * 0.5 + n));

        uint occluded = 0u;
        SsgiSeen last[2];         // the last thing each side saw
        bool lastIsSurface[2] = { false, false };
        bool endsInSky[2] = { false, false };  // at the screen's edge
        for (int side = 0; side < 2; ++side)
        {
            float2 d = side == 0 ? dir : -dir;
            float sign = side == 0 ? 1.0 : -1.0;
            // the far samples reach the screen's edge in this direction, whatever the pixel's place on the screen
            float2 toEdge = (select(d > 0.0, 1.0 - uv, uv) * sp.full.xy) / max(abs(d), 1e-4);
            float farLog = max(log2(min(toEdge.x, toEdge.y) / max(radiusPx, 1.0)), 0.0);
            SsgiSeen prev;
            prev.position = prev.normal = prev.radiance = 0;
            prev.valid = 0.0;
            prev.historyUv = 0;
            prev.historyMip = 0.0;
            prev.lit = true;
            bool havePrev = false;
            float prevU = 0.0, prevPx = 0.0;
            [loop] for (int i = 0; i < steps + SSGI_FAR; ++i)
            {
                float jitter = frac(noise.y + float(i) * 0.618034);
                float px;
                if (i < steps)
                {
                    float t = (float(i) + jitter) / float(steps);
                    px = max(t * t * radiusPx, float(i) + 1.0);
                }
                else
                    px = radiusPx * exp2(farLog * (float(i - steps) + jitter) / float(SSGI_FAR));
                if (px <= prevPx + 0.5)
                    continue;
                float2 suv = uv + d * px * sp.full.zw;
                if (any(suv < 0.0) || any(suv >= 1.0))
                    break;
                prevPx = px;
                float level = log2(px) - 3.0;
                int mip = int(clamp(floor(level), 0.0, pyramidMip));
                int2 mipSize = max(int2(sp.full.xy) >> mip, int2(1, 1));
                int2 texel = min(int2(suv * sp.full.xy) >> mip, mipSize - 1);
                float2 tuv = (float2(texel << mip) + 0.5) * sp.full.zw;  // the full-resolution pixel the texel holds
                float sd = tex0.Load(int3(texel, mip)).r;
                if (meScreenIsSky(sd))
                {
                    havePrev = false;
                    continue;
                }
                // (near samples: of the 2 x 2 pixels they are in)
                int kept = clamp(mip - 1, 0, SSGI_SURFACE_MIPS - 1);
                SsgiSurface surface = ssgiUnpackSurface(surfaces.Load(int3((texel << mip) >> (kept + 1), kept)));
                // what this pixel's lightmap already holds, light and occlusion of it: seen through
                if (complete && surface.complete)
                {
                    havePrev = false;
                    continue;
                }
                SsgiSeen seen;
                seen.position = meScreenViewPosition(tuv, sd, sp.uvToView);
                float3 delta = seen.position - P;
                float len = length(delta);
                if (len < 1e-4)
                    continue;
                seen.normal = surface.normal;
                seen.radiance = 0;
                seen.valid = surface.valid;
                seen.historyUv = tuv + surface.moved;
                seen.historyMip = clamp(level, 0.0, sp.trace2.w - 1.0);
                seen.lit = false;
                float3 front = delta / len;
                float uFront = ssgiSector(sign * ssgiAcos(dot(front, V)) - n);
                // does a surface lead from the previous sample to this one? They are about as far away, or lie in one plane, or
                // each in front of the other's (the floor and a wall)
                bool joined = false;
                if (havePrev)
                {
                    float3 step = seen.position - prev.position;
                    joined = abs(step.z) < thickness + 0.05 * sd;
                    if (!joined && dot(seen.normal, seen.normal) > 0.5 && dot(prev.normal, prev.normal) > 0.5)
                    {
                        float tolerance = 0.05 * length(step);
                        joined = dot(step, prev.normal) > -tolerance && dot(step, seen.normal) < tolerance;
                    }
                }
                float uPrev = prevU;
                SsgiSeen before = prev;
                bool alone = !joined && dot(delta, N) < 0.01 * len;  // in this pixel's tangent plane (or below), alone: no occluder
                uint fresh = 0u;
                if (!alone)
                {
                    float3 back = normalize(seen.position + normalize(seen.position) * (thickness + 0.05 * len) - P);
                    float uBack = ssgiSector(sign * ssgiAcos(dot(back, V)) - n);
                    float a = min(uFront, uBack), b = max(uFront, uBack);
                    if (joined)
                    {
                        a = min(a, uPrev);
                        b = max(b, uPrev);
                    }
                    uint mask = ssgiSectors(a, b);
                    fresh = mask & ~occluded;
                    occluded |= mask;
                }
                if (fresh != 0u)
                {
                    float weight = 0.0;
                    for (int g = 0; g < 8; ++g)
                        weight += float(countbits((fresh >> uint(g * 4)) & 0xFu)) * groupSin[g];
                    weight *= sectorAngle * sliceMeasure;
                    float3 dirWS = normalize(mul(invView, float4(front, 0.0)).xyz);
                    seen.lit = true;
                    if (seen.valid > 0.0)
                        seen.radiance = ssgiLight(seen, front);
                    if (surface.moving)
                        dynamicWeight += weight;
                    // between two samples of one surface: the light of both
                    float valid = seen.valid;
                    float3 radiance = seen.radiance;
                    if (joined && before.lit && before.valid > 0.0)
                    {
                        radiance = (radiance * valid + before.radiance * before.valid) / (valid + before.valid);
                        valid = max(valid, before.valid);
                    }
                    // Light from farther away than the grid around the camera is fine is taken from the grid, and so is what came into view
                    // with this frame (its light is not known yet). The picture shows another part of the surroundings after every turn:
                    // as long as all of it was asked, the light of a wall was another one each time, and followed late, in steps.
                    const float4 basis = float4(SSGI_Y0, SSGI_Y1 * dirWS);
                    const float far = smoothstep(toGrid.x, toGrid.y, len / memoryCell);
                    const float fromGrid = weight * gridKnown * lerp(1.0, far, valid);
                    if (fromGrid > 0.0)
                    {
                        const float3 m = meMemoryFrom(memory, dirWS) * (meFrame.exposure.x / memory.known);
                        sh.y += m.x * basis * fromGrid;
                        sh.cocg += m.yz * basis.x * fromGrid;
                    }
                    const float own = weight * valid * (1.0 - gridKnown * far);
                    ssgiAdd(sh, radiance, dirWS, own);
                    knownLight += radiance * own;
                    knownWeight += own;
                    holeBasis += (weight * (1.0 - valid) * (1.0 - gridKnown)) * basis;
                }
                havePrev = true;
                prev = seen;
                prevU = uFront;
            }
            lastIsSurface[side] = havePrev;
            endsInSky[side] = ssgiSkyAt(uv + d * (min(toEdge.x, toEdge.y) * 0.99) * sp.full.zw);
            if (havePrev && !prev.lit && prev.valid > 0.0 && !complete)
                prev.radiance = ssgiLight(prev, normalize(prev.position - P));
            last[side] = prev;
        }
        // the sectors nothing covered (8 groups of 4), and the visibility. The base light changes slowly with the direction: one
        // for two groups
        float3 light = 0;
        bool haveLight = false;
        [loop] for (int g = 0; g < 8; ++g)
        {
            haveLight = haveLight && (g & 1) != 0;
            float free = 4.0 - float(countbits((occluded >> uint(g * 4)) & 0xFu));
            float psi = (float(g) + 0.5) / 8.0 * SSGI_PI - SSGI_PI * 0.5;
            float measure = groupSin[g] * cos(psi) * projLen;
            visClosed += (4.0 - free) * measure;
            if (free <= 0.0)
                continue;
            measure *= free;
            float theta = psi + n + (noise.y - 0.5) * (SSGI_PI / 8.0);
            float3 dirView = V * cos(theta) + ortho * sin(theta);
            float3 dirWS = normalize(mul(invView, float4(dirView, 0.0)).xyz);
            float4 basis = float4(SSGI_Y0, SSGI_Y1 * dirWS) * (sectorAngle * groupSin[g] * sliceMeasure * free);
            if (!haveLight && !complete)
            {
                const float middle = theta + ((g & 1) == 0 ? 0.5 : -0.5) * (SSGI_PI / 8.0);
                light = meBaseRadiance(place, normalize(mul(invView, float4(V * cos(middle) + ortho * sin(middle), 0.0)).xyz)) * fallbackScale;
                haveLight = true;
            }
            float3 ycc = meRgbToYCoCg(light);
            bool onScreen = false, sky = false;
            if (dirView.z < -1e-3)
            {
                float2 end = meScreenViewToUv(dirView, sp.uvToView);
                onScreen = all(end > 0.0) && all(end < 1.0);
                sky = onScreen && ssgiSkyAt(end);
            }
            const int side = theta > 0.0 ? 0 : 1;
            // the picture cannot answer: the light around the camera, found with rays
            if (!sky && !complete)
            {
                const float3 m = meMemoryFrom(memory, dirWS) * meFrame.exposure.x;
                const float rest = 1.0 - baked, known = memory.known * rest;
                sh.y += m.x * basis * rest;
                sh.cocg += m.yz * basis.x * rest;
                visOpen += measure * known * memorySky;
                visClosed += measure * known * (1.0 - memorySky);
                measure *= 1.0 - known;
                basis *= 1.0 - known;
            }
            sky = sky || (!onScreen && endsInSky[side]);
            if (sky || complete)
            {
                visOpen += measure;
                sh.y += ycc.x * basis;
                sh.cocg += ycc.yz * basis.x;
                continue;
            }
            // (light measured here, by probes, holds what is off the screen or hidden)
            sh.y += ycc.x * basis * baked;
            sh.cocg += ycc.yz * basis.x * baked;
            basis *= 1.0 - baked;
            const SsgiSeen end = last[side];
            const bool surface = lastIsSurface[side];
            if (!onScreen && surface && dot(dirView, end.normal) < -0.02 && dot(P - end.position, end.normal) > 0.0)
            {
                // (the farther from what was seen, the less sure)
                float3 toEnd = end.position - P;
                float along = dot(toEnd, end.normal) / dot(dirView, end.normal);
                float beyond = length(dirView * along - toEnd) / max(length(toEnd), 1e-3);
                float sure = saturate(2.0 - 0.5 * beyond);
                visOff += measure * (1.0 - sure);
                visOffOpen += measure * (1.0 - sure);
                offSh.y += ycc.x * basis * (1.0 - sure);
                offSh.cocg += ycc.yz * basis.x * (1.0 - sure);
                offBasis += basis * (1.0 - sure);
                measure *= sure;
                basis *= sure;
                visClosed += measure;
                float3 seen = meRgbToYCoCg(end.radiance) * end.valid;
                sh.y += seen.x * basis;
                sh.cocg += seen.yz * basis.x;
                holeBasis += basis * (1.0 - end.valid);
                continue;
            }
            if (onScreen)
            {
                visClosed += measure;
                holeBasis += basis;
                continue;
            }
            visOff += measure;
            visOffOpen += measure * (surface ? 1.0 - smoothstep(0.05, 0.3, dot(normalize(end.position - P), N)) : 1.0);
            offSh.y += ycc.x * basis;
            offSh.cocg += ycc.yz * basis.x;
            offBasis += basis;
        }
    }
    // the openness of the pixel: that of the known directions, and as far as they are few, how open the view is elsewhere
    float total = visOpen + visClosed + visOff;
    float known = visOpen + visClosed;
    float openness = 1.0;
    float3 elsewhere = 0;  // the light of what the picture shows, all of it
    if (total > 1e-4 && !complete)
    {
        openness = visOff > 1e-4 ? visOffOpen / visOff : 1.0;
        if (sp.temporal.y < 0.5)
        {
            // how open the view was last frame, toward its middle, where more is known, and how bright the picture is, all of it
            float around = 0.0, count = 0.0;
            for (int i = 0; i < 4; ++i)
            {
                float2 jitter = frac(noise + float(i) * float2(0.5, 0.25)) - 0.5;
                float2 at = saturate(0.5 + (uv - 0.5) * 0.6 + jitter * 0.3);
                float v = tex5.Load(int3(min(int2(at * sp.low.xy), int2(sp.low.xy) - 1), 0)).z;
                around += 0.25 * saturate(meSsgiIsComplete(v) ? v - ME_SSGI_COMPLETE : v);
                float2 any = frac(noise + float2(0.5 * float(i), 0.25 * float(i) + 0.5 * float(i / 2)));
                if (sp.trace2.z > 0.0 && !ssgiSkyAt(any))
                {
                    elsewhere += tex2.SampleLevel(linearSampler, any, sp.trace2.w - 1.0).rgb;
                    count += 1.0;
                }
            }
            // (less than the mean: the picture's bright places are few, and what is off it is as often in the shade)
            elsewhere *= 0.7 * sp.trace2.z * sp.light.x / max(count, 1.0);
            openness = lerp(openness, around, 0.9);
        }
        openness = lerp(openness, visOpen / max(known, 1e-4), known / total);
        // a view that is nearly closed is closed: the openness is a guess, and the sky is so much brighter than a room or an arcade
        // that a tenth of it, where none can be seen, is more than all their other light (and tints them blue)
        openness *= saturate(3.0 * openness);
    }
    // where the view is closed, directions the screen cannot show end on something: it is taken to be as bright as what the screen
    // shows. (With nothing there, a pillar next to the camera that faces away from everything in the picture was black.)
    float3 closedLight = meRgbToYCoCg(elsewhere * (1.0 - openness));
    sh.y += offSh.y * openness + closedLight.x * offBasis;
    sh.cocg += offSh.cocg * openness + closedLight.yz * offBasis.x;
    // directions that end on a surface without a valid history: the average light of the covered ones with it, or (little known)
    // the fallback toward the normal times the openness
    float3 around = meBaseRadiance(place, nWS) * (complete ? 1.0 : fallbackScale * openness);
    if (memory.known > 0.0)
        around = lerp(around, max(meYCoCgToRgb(float3(memory.light.x, memory.chroma)), 0.0) * (0.282095 / memory.known * meFrame.exposure.x), memory.known * (1.0 - baked));
    float3 holeLight = knownWeight > 1e-6 ? lerp(around, knownLight / knownWeight, saturate(knownWeight / (0.1 * SSGI_PI))) : around;
    float3 ycc = meRgbToYCoCg(holeLight);
    sh.y += ycc.x * holeBasis;
    sh.cocg += ycc.yz * holeBasis.x;
    float visibility = total > 0.0 ? saturate((visOpen + visOff * lerp(openness, 1.0, baked)) / total) : 1.0;
    outA.Store(id.xy, sh.y);
    // a moving object covered more than 1% of the hemisphere (2 pi): the depth's sign tells the accumulation
    if (complete)
        visibility += ME_SSGI_COMPLETE;  // the later passes and the upsampling mix pixels of one kind only
    outB.Store(id.xy, float4(sh.cocg, visibility, dynamicWeight > 0.0628 ? -depth : depth));
}

// ------------------------------------------------------------------------------ temporal accumulation
// tex0 = depth pyramid, tex1 = prepass normals, tex2 = raw A, tex3 = raw B (w: depth, negative = saw a moving object),
// tex4 = history A, tex5 = history B, tex6 = history C, tex7 = motion vectors (full resolution).

// How ragged is what the texels around one show (0: a surface, 1: leaves)? The share of them that is about as far away but on no common
// plane. On a tree every texel is another leaf, and in motion another one every frame: a history is hardly ever found, nor
// neighbors that lie in the same plane, and what was left was the noise of a single frame (a tree that glittered). There the light
// of the leaves around stands in for the leaf's own. depths: a texture with the view depth in w (negative: saw a moving object).
float ssgiRagged(Texture2D<float4> depths, int2 id, float3 p0, float3 normalV, float depth)
{
    float off = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        int2 q = id + int2((i + (i > 3 ? 1 : 0)) % 3, (i + (i > 3 ? 1 : 0)) / 3) - 1;
        if (any(q < 0) || any(q >= int2(sp.low.xy)))
            continue;
        float d = abs(depths.Load(int3(q, 0)).w);
        if (meScreenIsSky(d) || abs(d - depth) > 0.15 * depth)
            continue;
        float3 pq = meScreenViewPosition((float2(ssgiFullPixel(uint2(q))) + 0.5) * sp.full.zw, d, sp.uvToView);
        off += step(0.012 * depth, abs(dot(normalV, pq - p0)));
    }
    return smoothstep(2.0, 5.0, off);
}
// The weight of a texel that counts there: about as far away, better when it faces the same way.
float ssgiRaggedWeight(float depth, float other, float cosine)
{
    return saturate(1.0 - abs(depth - other) / max(depth, 1e-3) * 7.0) * lerp(0.2, 1.0, saturate(cosine));
}

// The raw luminance (L0) averaged over the surface around a pixel: 5 x 5 taps three low-resolution pixels apart (with
// fewer, the noise of a bright patch that is rarely hit hides that the patch is gone),
// weighted by the distance from this pixel's plane, each at most `cap` (a rare very bright sample, e.g. off a
// small sunlit patch, must not look like a change of the light to all its neighbors).
// meanA, meanB: the light itself averaged the same way, without the cap. taps: how many of them were on this surface.
float ssgiRawMean(uint2 id, float depth, float3 normal, float ragged, float cap, out float4 meanA, out float3 meanB, out float taps)
{
    int2 size = int2(sp.low.xy);
    float2 uv0 = (float2(ssgiFullPixel(id)) + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, depth, sp.uvToView);
    float3 n0v = normalize(mul(meViewMatrix(), float4(normal, 0.0)).xyz);
    float sum = 0.0, sumW = 0.0;
    meanA = 0;
    meanB = 0;
    bool complete = meSsgiIsComplete(tex3.Load(int3(id, 0)).z);
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            int2 q = int2(id) + int2(x, y) * 3;
            if (any(q < 0) || any(q >= size))
                continue;
            float4 a = tex2.Load(int3(q, 0));
            float4 b = tex3.Load(int3(q, 0));
            float qd = abs(b.w);
            if (meScreenIsSky(qd) || meSsgiIsComplete(b.z) != complete || !all(isfinite(a)) || !all(isfinite(b)))
                continue;
            int2 fq = min(ssgiFullPixel(uint2(q)), int2(sp.full.xy) - 1);
            float3 pq = meScreenViewPosition((float2(fq) + 0.5) * sp.full.zw, qd, sp.uvToView);
            float w = max(exp(-abs(dot(n0v, pq - p0)) / max(depth, 1e-3) * 60.0), 0.5 * ragged * ssgiRaggedWeight(depth, qd, 1.0));
            // (not around a corner: a side in the sun is a thousand times brighter than the one in the shade, and its light comes from
            // behind that. While the camera turned, the shaded sides of pillars went black)
            if (w > 1e-3)
            {
                // (one read of the normals as they are drawn: 16 for each of 25 places, as for the pixel itself, took 3 ms)
                float4 drawn = tex1.Load(int3(fq, 0));
                if (drawn.a > 0.5)
                {
                    float3 its = normalize(drawn.xyz * 2.0 - 1.0);
                    a = meScreenCarryLight(a, its, normal);
                    w *= max(smoothstep(0.1, 0.6, dot(normal, its)), 0.2 * ragged);
                }
            }
            sum += min(a.x, cap) * w;
            meanA += a * w;
            meanB += b.xyz * w;
            sumW += w;
        }
    taps = sumW;
    if (sumW < 1e-4)
    {
        meanA = tex2.Load(int3(id, 0));
        meanB = tex3.Load(int3(id, 0)).xyz;
        return min(meanA.x, cap);
    }
    meanA /= sumW;
    meanB /= sumW;
    return sum / sumW;
}

// Do the places around a texel (8, a ring 12 low-resolution pixels wide) agree that the light changed? 0..1, from what last frame
// watched there: the mean of short average / long average - 1, against how much the places differ in it.
float ssgiRingAgrees(uint2 id)
{
    int2 size = int2(sp.low.xy);
    float each[8];
    float mean = 0.0, count = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float2 direction;
        sincos((float(i) + 0.5) * 0.785398, direction.y, direction.x);
        int2 q = int2(id) + int2(direction * (i % 2 == 0 ? 12.0 : 7.0));
        each[i] = 1e3;
        if (any(q < 0) || any(q >= size))
            continue;
        float4 w = tex6.Load(int3(q + int2(size.x, 0), 0));
        if (w.y <= 1e-6)
            continue;
        each[i] = clamp(w.x / w.y - 1.0, -1.0, 1.0);
        mean += each[i];
        count += 1.0;
    }
    if (count < 4.0)
        return 0.0;
    mean /= count;
    float apart = 0.0;
    for (int i = 0; i < 8; ++i)
        if (each[i] < 1e2)
            apart += abs(each[i] - mean) / count;
    return saturate((abs(mean) - apart) / (0.5 * apart + 0.005));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.low.xy)))
        return;
    int2 size = int2(sp.low.xy);
    float4 rawA = tex2.Load(int3(id.xy, 0));
    float4 rawB = tex3.Load(int3(id.xy, 0));
    if (!all(isfinite(rawA)) || !all(isfinite(rawB.xyz)))
    {
        rawA = 0;
        rawB.xyz = 0;
    }
    float depth = abs(rawB.w);
    bool dynamicNow = rawB.w < 0.0;
    rawB.w = depth;
    int2 fp = min(ssgiFullPixel(id.xy), int2(sp.full.xy) - 1);
    float2 uv = (float2(fp) + 0.5) * sp.full.zw;
    bool sky = meScreenIsSky(depth);
    float3 normal = float3(0, 1, 0);
    float ragged = 0.0;
    if (!sky)
    {
        normal = ssgiSurfaceNormal(fp, depth);
        ragged = ssgiRagged(tex3, int2(id.xy), meScreenViewPosition(uv, depth, sp.uvToView), normalize(mul(meViewMatrix(), float4(normal, 0.0)).xyz), depth);
    }
    float4 outAv = rawA;
    float4 outBv = rawB;
    float histLen = sky ? 0.0 : 1.0;  // this frame alone counts as one
    float moment = rawA.x * rawA.x;
    float dynamicPrev = 0.0;  // last frame's frames-to-go since its history saw a moving object (the taps' largest)
    float dynamic = dynamicNow ? SSGI_DYNAMIC_FRAMES : 0.0;  // this frame's (not accumulated: only this frame counts)
    float4 watch = 0;   // the light around the pixel over a few frames, over the history, its variance, the most of late
    float known = 0.0;  // frames of history found
    if (sp.temporal.y < 0.5 && sp.temporal.w < 1.5 && !sky)
    {
        // last frame's texels where this pixel was (bilinear, each weighted by how well depth and normal match)
        float2 motion = tex7.Load(int3(fp, 0)).xy;
        float2 prevUv = meScreenReproject(uv, motion);
        int2 texel;
        float4 bilinear;
        meScreenBilinearLow(prevUv, sp.full.xy, sp.light.z, texel, bilinear);
        float4 histA = 0, histB = 0;
        float histLength = 0.0, histMoment = 0.0, weights = 0.0;
        float4 histWatch = 0;
        for (int i = 0; i < 4; ++i)
        {
            int2 q = texel + ME_SCREEN_TAP[i];
            if (any(q < 0) || any(q >= size))
                continue;
            float4 ha = tex4.Load(int3(q, 0));
            float4 hb = tex5.Load(int3(q, 0));
            float4 hc = tex6.Load(int3(q, 0));
            if (!all(isfinite(ha)) || !all(isfinite(hb)))  // (one bad value would spread with every filter and stay for good)
                continue;
            float w = bilinear[i] * meScreenHistoryWeight(depth, hb.w, normal, meOctDecode(hc.xy));
            if (w <= 0.0 || meSsgiIsComplete(hb.z) != meSsgiIsComplete(rawB.z))
                continue;
            histA += meScreenCarryLight(ha, meOctDecode(hc.xy), normal) * w;
            histB += hb * w;
            histLength += meSsgiHistoryFrames(hc.z) * w;
            dynamicPrev = max(dynamicPrev, floor(max(hc.z, 0.0) / 64.0));
            histMoment += hc.w * w;
            histWatch += tex6.Load(int3(q + int2(size.x, 0), 0)) * w;
            weights += w;
        }
        if (weights <= 0.3 && ragged > 0.0)
        {
            // another leaf than last frame: the light of those around it goes on
            const int2 middle = int2(floor(prevUv * float2(size)));
            for (int i = 0; i < 9; ++i)
            {
                int2 q = middle + int2(i % 3, i / 3) - 1;
                if (any(q < 0) || any(q >= size))
                    continue;
                float4 ha = tex4.Load(int3(q, 0));
                float4 hb = tex5.Load(int3(q, 0));
                float4 hc = tex6.Load(int3(q, 0));
                if (!all(isfinite(ha)) || !all(isfinite(hb)) || meSsgiIsComplete(hb.z) != meSsgiIsComplete(rawB.z) || meScreenIsSky(hb.w))
                    continue;
                float w = 0.2 * ragged * ssgiRaggedWeight(depth, hb.w, dot(normal, meOctDecode(hc.xy)));
                histA += ha * w;
                histB += hb * w;
                histLength += meSsgiHistoryFrames(hc.z) * w;
                dynamicPrev = max(dynamicPrev, floor(max(hc.z, 0.0) / 64.0));
                histMoment += hc.w * w;
                histWatch += tex6.Load(int3(q + int2(size.x, 0), 0)) * w;
                weights += w;
            }
        }
        if (weights > 0.05)
        {
            // (in last frame's pre-exposed units: into this frame's)
            float e = sp.filter.w;
            histA *= e / weights;
            histB.xy *= e / weights;
            histB.zw /= weights;
            histMoment *= e * e / weights;
            histLength /= weights;
            histWatch *= float4(e, e, e * e, e) / weights;
            // (rays that take away what the screen already gave may add up to less than nothing. An average below 0 has no brightness to
            // be scaled to: the history grew fourfold every frame, into white squares)
            histWatch.xy = max(histWatch.xy, 0.0);
            known = histLength;
            // Fireflies: a raw sample far above what the history knows (four times its mean plus 8 sigma of its own noise; twice
            // that for a ray per pixel, sp.filter.y) is cut down to that; where the light changed, the limit rises with it. (Half its mean, as it once was, kept dark places dark:
            // where a small lamp is rarely hit, every hit was cut to next to nothing.) (When the sun is partly hidden, auto exposure
            // brightens the image and the few sunlit patches left become very bright samples that rarely hit: single
            // bright pixels.)
            // (The surface around the pixel counts too, 25 samples of it: a pixel that was not hit for a while knows of no noise, and
            // took away the light of a lamp that is rarely found.)
            float sigma = max(sqrt(max(histMoment - histA.x * histA.x, 0.0)), 5.0 * sqrt(histWatch.z));
            float cap = histLength >= 4.0 ? max(histA.x, histWatch.y) * (1.0 + sp.filter.y) + 2.0 * sp.filter.y * sigma + 1e-4 : 1e6;
            float4 meanA;
            float3 meanB;
            float taps;
            float mean = max(ssgiRawMean(id.xy, depth, normal, ragged, cap, meanA, meanB, taps), 0.0);
            // A place that just came into view beside its own surface finds only that surface's taps next to it: another fold of a
            // curtain, as dark as it likes. Taken for a history of its own, that was dragged along with the edge in motion and kept the
            // place black for a second after. The light around it stands in for it, where there is enough of it: a leaf keeps what it has.
            histLength = min(histLength, lerp(lerp(8.0, 1.0, smoothstep(2.0, 5.0, taps)), 64.0, smoothstep(0.3, 0.8, weights)));
            known = histLength;
            // anti-lag: did the light change (a lamp, the sun, something passing by)? This frame's samples averaged over the surface
            // around the pixel are followed twice, over SSGI_WATCH_FRAMES frames and over as many as the history; when the two are
            // further apart than the noise of the short one allows, the history counts as shorter. (One frame's average alone is so
            // noisy that a long history either took noise for a change or missed changes of a third.)
            float watchFrames = min(histLength + 1.0, SSGI_WATCH_FRAMES);
            float shortMean = lerp(histWatch.x, mean, 1.0 / watchFrames);
            // (what was seen lately, halved every frame, bounds it: noon turned into night is thousands of times darker, and an
            // average alone needs 50 frames for that; light that is rarely hit keeps its average)
            float lately = max(mean, histWatch.w * 0.5);
            shortMean = min(shortMean, 4.0 * lately);
            histWatch.z = min(histWatch.z, 16.0 * shortMean * shortMean);  // (nor is the noise of the day that of the night)
            float off = mean - histWatch.x;
            float spread = lerp(histWatch.z, off * off, 1.0 / max(histLength + 1.0, watchFrames));
            if (histLength >= 4.0)
            {
                // A change is one only as far as a wide ring around the pixel sees the same difference: a lamp switched off or a window
                // shut makes all of it darker, a rare bright sample only what shares it. The noise alone cannot tell them apart, as it
                // knows nothing of a sample that comes once in a thousand: a small sunlit spot found from the shade brightened everything
                // around it at once, and such stains came and went with the camera at rest. What the ring does not confirm is followed
                // as fast as the history is long. (A light many times brighter than all that was seen lately is gone, whatever the ring
                // says: noon turned into night, which the ring sees unevenly.)
                float agree = max(ssgiRingAgrees(id.xy), saturate(histWatch.y / max(8.0 * lately, 1e-9) - 1.0));
                float tolerance = (sp.temporal.z * sqrt(histWatch.z / (2.0 * watchFrames - 1.0)) + 0.02 * abs(histWatch.y)) * lerp(1.0, 0.3, agree) + 1e-5;
                float apart = abs(shortMean - histWatch.y);
                if (agree > 0.0 && apart > tolerance)
                {
                    // the history is brought to within the noise of what the light is now, its pattern kept, and counts for less
                    float keep = lerp(1.0, tolerance / apart, agree);
                    shortMean = lerp(shortMean, mean, 0.6 * agree);
                    float scale = clamp(shortMean / max(histWatch.y, 1e-6), 0.0, 4.0);
                    if (scale > 1.0)  // (a pixel may be far brighter than its surroundings, but does not become so by this)
                        scale = clamp(4.0 * shortMean / max(histA.x, 1e-6), 1.0, scale);
                    scale = lerp(1.0, scale, agree);
                    histA *= scale;
                    histB.xy *= scale;
                    histMoment *= scale * scale;
                    histWatch.y *= scale;
                    histLength = max(histLength * keep, 4.0);
                    cap *= max(scale, 1.0);
                }
            }
            if (known < 4.0)
            {
                // a pixel with little history takes the light of the surface around it: in motion every pixel that comes into view
                // starts so, and one bright sample there shone as a spot for as long as it was in the history
                rawA = lerp(meanA, rawA, known / 4.0);
                rawB.xyz = lerp(meanB, rawB.xyz, known / 4.0);
            }
            else if (rawA.x > cap)
            {
                float scale = cap / rawA.x;
                rawA *= scale;
                rawB.xy *= scale;
            }
            dynamic = dynamicNow ? SSGI_DYNAMIC_FRAMES : max(dynamicPrev - 1.0, 0.0);
            float longest = lerp(sp.temporal.x, min(SSGI_DYNAMIC_HISTORY, sp.temporal.x), dynamic / SSGI_DYNAMIC_FRAMES);
            histLen = min(histLength + (histLength < 4.0 ? 1.0 : sp.filter.x), longest);  // (light found with rays grows over some frames, bounce by bounce)
            float alpha = 1.0 / histLen;
            outAv = lerp(histA, rawA, alpha);
            outBv = float4(lerp(histB.xyz, rawB.xyz, alpha), depth);
            moment = lerp(histMoment, rawA.x * rawA.x, alpha);
            watch = float4(shortMean, lerp(histWatch.y, mean, alpha), spread, lately);
        }
    }
    if (known <= 0.0 && sp.temporal.w < 1.5 && !sky)
    {
        float4 meanA;
        float3 meanB;
        float taps;
        float mean = ssgiRawMean(id.xy, depth, normal, ragged, 1e6, meanA, meanB, taps);
        watch = float4(mean, mean, 0.0, mean);
        outAv = meanA;
        outBv = float4(meanB, depth);
    }
    if (sp.temporal.w < 1.5 && !sky)
    {
        // (Never light that comes from behind on average. A few samples that take away light from in front leave that, and a young place
        // that began so stayed black and passed it on to those beside it)
        const float front = dot(outAv.yzw, normal);
        outAv.yzw += normal * max(0.2 * max(outAv.x, 0.0) - front, 0.0);
    }
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
    outC.Store(id.xy + uint2(size.x, 0), min(watch, 60000.0));
    outC.Store(id.xy, float4(meOctEncode(normal), min(histLen, 63.0) + 64.0 * dynamic, min(moment, 60000.0)));
}

// ------------------------------------------------------------------------------ spatial filter
// tex2 = A, tex3 = B, tex4 = C (after accumulation: normal, history length, the luminance's second moment).
// Edge-stopping on the luminance against its noise (the variance from the accumulation, or, while the history is
// young, from the 3 x 3 taps themselves), not against the pixel's own value: a dark pixel's own value made the
// tolerance tiny exactly where the noise is strongest, and dark areas kept their noise as blotches.
[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiFilter(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.low.xy)))
        return;
    int2 size = int2(sp.low.xy);
    float4 a0 = tex2.Load(int3(id.xy, 0));
    float4 b0 = tex3.Load(int3(id.xy, 0));
    float4 c0 = tex4.Load(int3(id.xy, 0));
    if (meScreenIsSky(b0.w) || sp.filter.z > 0.5)  // (the debug views of the unfiltered stages: unchanged)
    {
        outA.Store(id.xy, a0);
        outB.Store(id.xy, b0);
        return;
    }
    float2 uv0 = (float2(ssgiFullPixel(id.xy)) + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, b0.w, sp.uvToView);
    float3 n0 = meOctDecode(c0.xy);
    float3 n0v = normalize(mul(meViewMatrix(), float4(n0, 0.0)).xyz);
    float history = meSsgiHistoryFrames(c0.z);
    int step = int(sp.filter.x);
    float ragged = ssgiRagged(tex3, int2(id.xy), p0, n0v, b0.w);
    const float kernel[3] = { 0.25, 0.5, 0.25 };

    float4 ta[9];
    float4 tb[9];
    float tw[9];  // kernel x geometry
    float sumG = 0.0, sumY = 0.0, sumY2 = 0.0, sumV = 0.0;
    for (int k = 0; k < 9; ++k)
    {
        int x = k % 3 - 1, y = k / 3 - 1;
        tw[k] = 0.0;
        ta[k] = 0;
        tb[k] = 0;
        int2 q = int2(id.xy) + int2(x, y) * step;
        if (any(q < 0) || any(q >= size))
            continue;
        float4 a = tex2.Load(int3(q, 0));
        float4 b = tex3.Load(int3(q, 0));
        if (meScreenIsSky(b.w) || meSsgiIsComplete(b.z) != meSsgiIsComplete(b0.z))
            continue;
        float4 c = tex4.Load(int3(q, 0));
        float2 uvq = (float2(ssgiFullPixel(uint2(q))) + 0.5) * sp.full.zw;
        float3 pq = meScreenViewPosition(uvq, b.w, sp.uvToView);
        // distance from the plane of this pixel (not the depth difference: a floor seen at a grazing
        // angle changes depth fast but stays in its plane)
        float plane = abs(dot(n0v, pq - p0)) / max(b0.w, 1e-3);
        float3 its = meOctDecode(c.xy);
        float cosine = dot(n0, its);
        float w = kernel[x + 1] * kernel[y + 1] * max(exp(-plane * 60.0) * pow(saturate(cosine), 8.0), 0.5 * ragged * ssgiRaggedWeight(b0.w, b.w, cosine));
        ta[k] = meScreenCarryLight(a, its, n0);
        tb[k] = b;
        tw[k] = w;
        sumG += w;
        sumY += a.x * w;
        sumY2 += a.x * a.x * w;
        sumV += max(c.w - a.x * a.x, 0.0) * w;
    }
    // the luminance's noise: over time (from about 4 frames of history on), the taps' spread while it is younger
    float variance = max(c0.w - a0.x * a0.x, 0.0);
    if (sumG > 1e-6)
    {
        float m = sumY / sumG;
        float spatial = max(sumY2 / sumG - m * m, 0.0);
        variance = lerp(max(variance, spatial), variance, saturate((history - 1.0) / 3.0));
        // a pixel none of whose samples met the small bright thing its neighbors met has no noise of its own, and
        // stayed a dark speck between them
        variance = max(variance, sumV / sumG);
    }
    float tolerance = sp.filter.y * sqrt(variance) + 0.05 * abs(a0.x) + 1e-5;
    float4 sumA = 0, sumB = 0;
    float sumW = 0.0;
    for (int k = 0; k < 9; ++k)
    {
        if (tw[k] <= 0.0)
            continue;
        float w = tw[k] * exp(-abs(ta[k].x - a0.x) / tolerance);
        sumA += ta[k] * w;
        sumB += tb[k] * w;
        sumW += w;
    }
    float4 outAv = sumW > 1e-6 ? sumA / sumW : a0;
    float4 outBv = sumW > 1e-6 ? sumB / sumW : b0;
    outBv.w = b0.w;  // the depth stays the pixel's own (upsampling compares it)
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
}

// ------------------------------------------------------------------------------ stabilization
// tex2 = A, tex3 = B (after the filter), tex4 = C (normal, history length, second moment), tex5 / tex6 = last frame's result
// (A, B), tex0 = last frame's C, tex7 = motion vectors (full resolution).
//
// What the filter leaves still changes a little every frame: every frame it weighs its taps anew, and one new sample in the
// accumulation is a sixteenth of the light there. With temporal anti-aliasing after it nobody sees that; without, the light
// flickers in spots as large as the filter. So the result follows last frame's, as far as that stays within the noise
// of this one: light that changes goes through at once.
[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiStabilize(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.low.xy)))
        return;
    int2 size = int2(sp.low.xy);
    float4 a = tex2.Load(int3(id.xy, 0));
    float4 b = tex3.Load(int3(id.xy, 0));
    float4 c = tex4.Load(int3(id.xy, 0));
    float history = meSsgiHistoryFrames(c.z);
    if (sp.temporal.y < 0.5 && sp.temporal.w < 0.5 && !meScreenIsSky(b.w) && history > 1.0)
    {
        int2 fp = min(ssgiFullPixel(id.xy), int2(sp.full.xy) - 1);
        float2 uv = (float2(fp) + 0.5) * sp.full.zw;
        int2 texel;
        float4 bilinear;
        meScreenBilinearLow(meScreenReproject(uv, tex7.Load(int3(fp, 0)).xy), sp.full.xy, sp.light.z, texel, bilinear);
        // (Only what faced the same way. Around the corner of a pillar the light comes from behind the shaded side: scaled down to the
        // light there it still came from behind, and a texel more of it with every frame made shaded sides black while the camera turned.)
        float3 normal = meOctDecode(c.xy);
        float4 lastA = 0;
        float3 lastB = 0;
        float weights = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            int2 q = texel + ME_SCREEN_TAP[i];
            if (any(q < 0) || any(q >= size))
                continue;
            float4 hb = tex6.Load(int3(q, 0));
            float3 its = meOctDecode(tex0.Load(int3(q, 0)).xy);
            float w = bilinear[i] * meScreenHistoryWeight(b.w, hb.w, normal, its);
            if (w <= 0.0 || meSsgiIsComplete(hb.z) != meSsgiIsComplete(b.z))
                continue;
            lastA += meScreenCarryLight(tex5.Load(int3(q, 0)), its, normal) * w;
            lastB += hb.xyz * w;
            weights += w;
        }
        if (weights > 0.05 && all(isfinite(lastA)) && all(isfinite(lastB)))
        {
            lastA *= sp.filter.w / weights;
            lastB *= float3(sp.filter.ww, 1.0) / weights;
            // the noise the accumulation leaves in a pixel, and a tenth of its light
            float tolerance = 0.5 * sqrt(tex4.Load(int3(id.xy + uint2(size.x, 0), 0)).z / (2.0 * history - 1.0)) + SSGI_STEADY * abs(a.x) + 1e-5;
            float kept = clamp(lastA.x, a.x - tolerance, a.x + tolerance);
            float scale = lastA.x > 1e-6 ? kept / lastA.x : 1.0;
            float alpha = 1.0 / clamp(2.0 * (history - 4.0), 1.0, SSGI_STEADY_FRAMES);
            a = lerp(lastA * scale, a, alpha);
            b.xyz = lerp(float3(lastB.xy * scale, lastB.z), b.xyz, alpha);
        }
    }
    outA.Store(id.xy, a);
    outB.Store(id.xy, b);
}

#if ME_SSGI_LEDGES
// ------------------------------------------------------------------------------ ledges
// The top of a ledge, a window's frame, the edge of a dashboard: narrower than a texel, so that often none of the four texels around its
// pixels faces its way, and what they know is the light of another side. Which way do most such pixels of a texel face, and what light do
// texels further along know for that side (meSsgiAlong)? Surfaces read it here (meSsgiSample): with the search in their own shader all pixels
// of a group waited for the few on a ledge, 0.2 to 0.4 ms of a frame.
// tex0 = depth pyramid, tex1 = the prepass normals; the light itself through the frame set. outA: meSsgiLedges.
#define ME_LEDGE_SIDE 9
groupshared float4 ledgeNear[ME_LEDGE_SIDE * ME_LEDGE_SIDE];  // the texels a group's texels lie between: xyz = the way they face, w = depth

[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiLedges(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 own : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const int2 size = int2(sp.low.xy), at = int2(id.xy);
    for (int k = int(index); k < ME_LEDGE_SIDE * ME_LEDGE_SIDE; k += 64)
    {
        const int2 q = clamp(int2(group.xy) * 8 + int2(k % ME_LEDGE_SIDE, k / ME_LEDGE_SIDE), int2(0, 0), size - 1);
        ledgeNear[k] = float4(meOctDecode(meSsgiNormal.Load(int3(q, 0)).xy), meSsgiChroma.Load(int3(q, 0)).w);
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(at >= size))
        return;
    const int divisor = int(sp.light.z);
    float3 normals[4];
    float depths[4];
    for (int i = 0; i < 4; ++i)
    {
        const int2 q = int2(own.xy) + ME_SCREEN_TAP[i];
        const float4 near = ledgeNear[q.y * ME_LEDGE_SIDE + q.x];
        normals[i] = near.xyz;
        depths[i] = near.w;
    }
    // the side most of the pixels face that need it (Boyer and Moore's vote, and the mean of those who voted for it)
    float votes = 0.0, count = 0.0, depth = 0.0;
    float3 side = 0.0, sum = 0.0;
    float2 inside = 0.0;
    const int2 first = at * divisor, end = min(first + divisor, int2(sp.full.xy));
    for (int y = first.y; y < end.y; ++y)
        for (int x = first.x; x < end.x; ++x)
        {
            const float4 drawn = tex1.Load(int3(x, y, 0));
            if (drawn.a < 0.5)
                continue;
            const float3 n = normalize(drawn.xyz * 2.0 - 1.0);
            const float4 facing = float4(dot(n, normals[0]), dot(n, normals[1]), dot(n, normals[2]), dot(n, normals[3]));
            if (all(facing > 0.95))
                continue;
            // (as meSsgiSample weighs them)
            const float2 f = float2(x - first.x, y - first.y) / float(divisor);
            const float4 bilinear = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y) + 1e-4;
            const float d = tex0.Load(int3(x, y, 0)).r;
            const float4 near = bilinear * exp(-abs(d - float4(depths[0], depths[1], depths[2], depths[3])) / max(d, 1e-3) * 40.0);
            const float weights = dot(near, 1.0);
            const float need = weights > 1e-3 ? 1.0 - smoothstep(0.05, 0.3, dot(near, smoothstep(0.7, 0.95, facing)) / weights) : 0.0;
            if (need <= 0.0)
                continue;
            if (votes <= 0.0)
            {
                side = n;
                sum = 0.0;
                inside = 0.0;
                votes = count = depth = 0.0;
            }
            if (dot(n, side) < 0.9)
            {
                votes -= need;
                continue;
            }
            votes += need;
            count += need;
            sum += n * need;
            depth += d * need;
            inside += f * need;
        }
    float4 sh = 0.0, chroma = 0.0, normal = 0.0;
    if (count > 0.0)
    {
        depth /= count;
        inside /= count;
        normal.xyz = normalize(sum);
        const bool complete = meSsgiIsComplete(meSsgiChroma.Load(int3(at, 0)).z);
        float3 cocgVis;
        const float along = meSsgiAlong(at, inside, depth, normal.xyz, complete, sh, cocgVis);
        // (where hardly a pixel needs it any more it fades out, before it is gone: pixels around the texel read it, too)
        normal.w = smoothstep(0.0, 0.01, along) * saturate(count);
        sh /= max(along, 1e-6);
        cocgVis /= max(along, 1e-6);
        chroma = float4(cocgVis + float3(0.0, 0.0, complete ? ME_SSGI_COMPLETE : 0.0), depth);
    }
    outA.Store(id.xy, sh);
    outA.Store(id.xy + uint2(size.x, 0), chroma);
    outA.Store(id.xy + uint2(2 * size.x, 0), normal);
}
#endif
