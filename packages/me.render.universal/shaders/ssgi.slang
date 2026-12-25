// Screen-space global illumination (src/ScreenSpaceGI.cpp, docs/design/ssgi.md §4-5, §16): diffuse light
// bounced off what is on screen, at a low resolution, as spherical harmonics (luminance L1 + chroma
// L0, YCoCg) that materials evaluate for their own normal (me_lighting.slang: meIndirectDiffuse).
//
//   csSsgiTrace     horizons with a visibility bitmask (Therrien, Levesque, Gilet 2023): per slice 32
//                   sectors of the normal's hemisphere; a sample covers the sectors between its front
//                   and back (a constant thickness), or, when it lies on one surface with the previous
//                   sample, everything between the two; newly covered sectors take last frame's color
//                   history at the sample; sectors nothing covers take the pixel's base light (meBaseRadiance, me_baselight.slang). A
//                   pixel whose base light is complete (a lightmap) only looks for objects that are not in it
//   csSsgiTemporal  accumulation over frames: motion vectors, rejection by depth and normal, history
//                   length per pixel, the luminance's second moment (its variance); the history is counted
//                   shorter when it is further from this frame's samples around the pixel than their noise,
//                   and kept short for a few frames after the trace saw a moving object
//   csSsgiFilter    joint bilateral a-trous 3 x 3 (plane distance, normal, luminance against its variance)
//
// Set 0 is the frame set (meFrame, the sky's harmonics, light records: the base light), set 1 the screen pass layout
// (ScreenEffects::screenSet): 0 parameters, 1-8 textures, 9-10 samplers, 11-14 storage images.
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"

struct SsgiParams
{
    float4 uvToView;  // meScreenViewRay of the (jittered) projection the depth was drawn with
    float4 low;       // xy = this pass's (low) resolution, zw = 1 / it
    float4 full;      // xy = render resolution, zw = 1 / it
    float4 trace;     // x = radius (m), y = thickness (m), z = max radius (full-resolution pixels), w = samples per side
    float4 trace2;    // x = slices, y = frame (noise), z = history exposure ratio (0: no color history), w = history mips
    float4 light;     // x = bounce (screen light multiplier), y = fallback multiplier, z = full / low pixels (2, 4), w = depth pyramid mips
    float4 temporal;  // x = max history (frames), y = 1: no history (reset), z = anti-lag (times the noise), w = debug (2: raw)
    float4 filter;    // accumulation: x = how much a history grows per frame after its 4th, y = how many times its mean a sample may exceed it by; filter passes: x = a-trous step (low-res pixels), y = luminance tolerance (times its noise), z = debug (1, 2: no filter), w = 1: the noise of the pixels around counts too;
                      // trace / temporal: w = this frame's pre-exposure over the history's
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiParams> sp;
[[vk::binding(1, 1)]] Texture2D<float4> tex0;
[[vk::binding(2, 1)]] Texture2D<float4> tex1;
[[vk::binding(3, 1)]] Texture2D<float4> tex2;
[[vk::binding(4, 1)]] Texture2D<float4> tex3;
[[vk::binding(4, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> surfaceLights;  // trace: the objects' light records (full resolution; meDecodeBaseLight)
[[vk::binding(5, 1)]] Texture2D<float4> tex4;
[[vk::binding(6, 1)]] Texture2D<float4> tex5;
[[vk::binding(7, 1)]] Texture2D<float4> tex6;
[[vk::binding(8, 1)]] Texture2D<float4> tex7;  // motion vectors (full resolution, uv units, this frame - last)
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outA;  // luminance SH
[[vk::binding(12, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outB;  // Co, Cg, visibility, depth (trace: negative = saw a moving object)
[[vk::binding(13, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outC;   // oct normal, history (meSsgiHistoryFrames), luminance second moment

static const float SSGI_PI = 3.14159265358979;
static const float SSGI_Y0 = 0.282095;
static const float SSGI_Y1 = 0.488603;
// After the trace saw a moving object (a character passing by: it occludes and lights what is around it), the
// pixel's history is at most SSGI_DYNAMIC_HISTORY frames, growing back to the full length over SSGI_DYNAMIC_FRAMES
// frames. (A long history kept the occlusion of where the character was for a third of a second: a dark trail on the
// ground behind it. Nothing else rejects that history: the ground does not move.)
static const float SSGI_DYNAMIC_FRAMES = 8.0;
static const float SSGI_DYNAMIC_HISTORY = 4.0;

float ssgiNoise(float2 p, float frame)  // interleaved gradient noise, moved every frame (Jimenez 2014)
{
    p += 5.588238 * frame;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// White noise from a pixel and the frame (PCG hash, Jarzynski & Olano 2020): the jitter of the sample distances.
// (Not a second interleaved gradient noise with an offset: that one is a shifted copy of the first, so the
// slice's angle and the samples' distances moved together and printed the same pattern into both.)
float ssgiHash(uint2 p, float frame)
{
    uint v = p.x * 1973u + p.y * 9277u + uint(frame) * 26699u;
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    v = (v >> 22u) ^ v;
    return float(v) * (1.0 / 4294967296.0);
}

// The full-resolution pixel a low-resolution one stands for (the top-left of its block).
int2 ssgiFullPixel(uint2 id) { return int2(id) * int(sp.light.z); }

// The world-space normal of a full-resolution pixel (tex1 = the prepass normals); pixels without one
// (alpha 0; alpha-clipped surfaces: depth only) get it from the depth (tex0 = depth pyramid, mip 0).
float3 ssgiNormal(int2 p, float3 positionView)
{
    float4 n = tex1.Load(int3(p, 0));
    float3 nw = n.xyz * 2.0 - 1.0;
    if (n.a > 0.5)
        return normalize(nw);
    int2 size = int2(sp.full.xy);
    float3 pos[4];
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    for (int i = 0; i < 4; ++i)
    {
        int2 q = clamp(p + offsets[i], int2(0, 0), size - 1);
        float d = tex0.Load(int3(q, 0)).r;
        pos[i] = meScreenViewPosition((float2(q) + 0.5) * sp.full.zw, d, sp.uvToView);
    }
    float3 nv = meScreenNormalFromPositions(positionView, pos[0], pos[1], pos[2], pos[3]);
    return normalize(mul(meInvViewMatrix(), float4(nv, 0.0)).xyz);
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

// ------------------------------------------------------------------------------ trace
// tex0 = depth pyramid (linear view depth; a texel of mip k is the full-resolution pixel texel 2^k), tex1 = prepass
// normals (world, full resolution), tex2 = last frame's color history (rgb pre-exposed, a = its view depth; mips).
// outA = luminance SH, outB = (Co, Cg, visibility, view depth).
//
// Per slice and side: `steps` samples within the radius (denser near the pixel), then 2 far ones (in the
// logarithm of the distance): one anywhere up to near the screen's edge, one always near the edge, so that how a side
// ends does not change from frame to frame. Every distance jittered per pixel and frame, so the
// accumulation covers the whole range evenly. A sample covers its own thickness; when it lies on the same surface
// as the previous sample of its side (a wall, a ceiling, terrain: depths within the thickness plus 5%), it covers
// everything between the two as well, so a big surface seen through sparse samples closes the hemisphere without
// gaps for the sky to leak through (and without the noise of those gaps). Sectors nothing covers take the fallback in
// their direction (the sky / AmbientLight; one function, where world-space GI would plug in).
// Rays between the direction to the camera and the last thing a side saw leave the screen
// before they get anywhere: what they hit is not known (the ceiling above the camera, seen from the floor). Those
// sectors take the fallback times the openness of the pixel: the known directions, and each side's unknown ones judged
// by how the side ended (on a surface that rises above the pixel's plane: it goes on, closed; on the ground or
// the sky: open). A closed room stays dark, open terrain gets the sky, and a character on open ground does not close it.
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
    float3 nWS = ssgiNormal(fp, P);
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
    float4x4 prevViewProj = meColumns(meFrame.prevViewProj[0], meFrame.prevViewProj[1], meFrame.prevViewProj[2], meFrame.prevViewProj[3]);

    float radius = sp.trace.x;
    float thickness = sp.trace.y;
    float radiusPx = min(radius / max(depth, 0.05) * sp.full.y / (2.0 * abs(sp.uvToView.y)), sp.trace.z);
    int steps = int(sp.trace.w);
    int slices = int(sp.trace2.x);
    float historyRatio = sp.trace2.z;
    float historyMip = sp.trace2.w - 1.0;
    float pyramidMip = sp.light.w - 1.0;
    float bounce = sp.light.x;
    // over a complete base light only what moving objects change is collected (the light itself is added where the surface is
    // lit, at full resolution): directions nothing moving covers add nothing
    float fallbackScale = complete ? 0.0 : sp.light.y;
    float noiseSlice = ssgiNoise(float2(id.xy), sp.trace2.y);
    float noiseStep = ssgiHash(id.xy, sp.trace2.y);

    SsgiSH sh;
    sh.y = 0;
    sh.cocg = 0;
    SsgiSH offSh;  // fallback of the directions the screen cannot show (times the openness at the end)
    offSh.y = 0;
    offSh.cocg = 0;
    float dynamicWeight = 0.0;  // measure of the sectors covered by moving objects
    float3 knownLight = 0;  // light of the covered sectors whose history is valid, and their measure
    float knownWeight = 0.0;
    float4 holeBasis = 0;   // the harmonics basis of covered sectors without a valid history (a hole, the first frame), weighted
    float visOpen = 0.0, visClosed = 0.0, visOff = 0.0, visOffOpen = 0.0;  // cosine-weighted measures (the visibility)
    float sliceMeasure = SSGI_PI / float(slices);  // dphi of one slice (both sides of it)
    const float sectorAngle = SSGI_PI / 32.0;

    for (int s = 0; s < slices; ++s)
    {
        float phi = (float(s) + noiseSlice) / float(slices) * SSGI_PI;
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
        // the 4 groups of 8 sectors: |sin| of their angle from the view direction (the solid angle's measure in
        // this parametrization) and the cosine to the normal (the visibility's weight)
        float groupSin[4];
        float groupCos[4];
        for (int g = 0; g < 4; ++g)
        {
            float psi = (float(g) + 0.5) / 4.0 * SSGI_PI - SSGI_PI * 0.5;
            groupSin[g] = abs(sin(psi + n));
            groupCos[g] = cos(psi);
        }
        float u0 = ssgiSector(-n);  // the view direction

        uint occluded = 0u;
        uint unknown[2] = { 0u, 0u };
        float unknownOpen[2] = { 1.0, 1.0 };  // how open the side's unknown directions are taken to be
        for (int side = 0; side < 2; ++side)
        {
            float2 d = side == 0 ? dir : -dir;
            float sign = side == 0 ? 1.0 : -1.0;
            // the far samples reach the screen's edge in this direction, whatever the pixel's place on the screen
            float2 toEdge = (select(d > 0.0, 1.0 - uv, uv) * sp.full.xy) / max(abs(d), 1e-4);
            float farLog = max(log2(min(toEdge.x, toEdge.y) / max(radiusPx, 1.0)), 0.0);
            float uLast = u0;  // the last direction the march saw (nothing yet: the view direction)
            bool havePrev = false;
            float prevDepth = 0.0, prevU = 0.0, prevPx = 0.0;
            for (int i = 0; i < steps + 2; ++i)
            {
                float jitter = frac(noiseStep + float(i) * 0.618034);
                float px;
                if (i < steps)
                {
                    float t = (float(i) + jitter) / float(steps);
                    px = max(t * t * radiusPx, float(i) + 1.0);
                }
                else
                {
                    px = radiusPx * exp2(farLog * (i == steps ? jitter * 0.8 : 0.9 + 0.1 * jitter));
                }
                if (px <= prevPx + 0.5)
                    continue;
                prevPx = px;
                float2 suv = uv + d * px * sp.full.zw;
                if (any(suv < 0.0) || any(suv >= 1.0))
                    break;
                float mip = clamp(floor(log2(px)) - 3.0, 0.0, pyramidMip);
                int2 mipSize = max(int2(sp.full.xy) >> int(mip), int2(1, 1));
                int2 texel = min(int2(suv * sp.full.xy) >> int(mip), mipSize - 1);
                int2 spx = texel << int(mip);  // the full-resolution pixel the texel holds
                float2 tuv = (float2(spx) + 0.5) * sp.full.zw;
                float sd = tex0.Load(int3(texel, int(mip))).r;
                if (meScreenIsSky(sd))
                {
                    // the sky: rays toward it escape, up to the direction of that pixel's camera ray
                    uLast = ssgiSector(sign * ssgiAcos(dot(normalize(meScreenViewRay(tuv, sp.uvToView)), V)) - n);
                    unknownOpen[side] = 1.0;
                    havePrev = false;
                    continue;
                }
                // what this pixel's lightmap already holds, light and occlusion of it: seen through
                if (complete && meBaseComplete(meDecodeBaseLight(surfaceLights.Load(int3(spx, 0)))))
                {
                    havePrev = false;
                    continue;
                }
                float3 S = meScreenViewPosition(tuv, sd, sp.uvToView);
                float3 delta = S - P;
                float len = length(delta);
                if (len < 1e-4)
                    continue;
                float3 front = delta / len;
                float uFront = ssgiSector(sign * ssgiAcos(dot(front, V)) - n);
                // on one surface with the previous sample: the surface between them covers what lies between
                bool joined = havePrev && abs(sd - prevDepth) < thickness + 0.05 * sd;
                float uPrev = prevU;
                havePrev = true;
                prevDepth = sd;
                prevU = uFront;
                uLast = uFront;
                unknownOpen[side] = 1.0 - smoothstep(0.05, 0.3, dot(front, N));
                if (!joined && dot(delta, N) < 0.01 * len)  // in this pixel's tangent plane (or below), alone: no occluder
                    continue;
                float3 back = normalize(S + normalize(S) * (thickness + 0.05 * len) - P);
                float uBack = ssgiSector(sign * ssgiAcos(dot(back, V)) - n);
                float a = min(uFront, uBack), b = max(uFront, uBack);
                if (joined)
                {
                    a = min(a, uPrev);
                    b = max(b, uPrev);
                }
                uint mask = ssgiSectors(a, b);
                uint fresh = mask & ~occluded;
                occluded |= mask;
                if (fresh == 0u)
                    continue;
                float weight = 0.0;
                for (int g = 0; g < 4; ++g)
                    weight += float(countbits((fresh >> uint(g * 8)) & 0xFFu)) * groupSin[g];
                weight *= sectorAngle * sliceMeasure;

                // light from the sample's surface toward this pixel: last frame's color there
                float3 dirWS = normalize(mul(invView, float4(front, 0.0)).xyz);
                float valid = 0.0;
                float3 radiance = 0;
                float3 sampleWS = mul(invView, float4(S, 1.0)).xyz;
                float prevDepthW;
                float2 puv = meScreenPrevUv(sampleWS, prevViewProj, prevDepthW);
                // a moving object (its motion vector says it was elsewhere than the camera's motion alone would put
                // it): last frame's color where the object was, and the pixel's history must stay short
                float2 moved = meScreenReproject(tuv, tex7.Load(int3(spx, 0)).xy);
                bool moving = any(abs(moved - puv) * sp.full.xy > 1.0);
                if (moving)
                {
                    puv = moved;
                    dynamicWeight += weight;
                }
                if (historyRatio > 0.0)
                {
                    float2 edge = min(puv, 1.0 - puv);
                    float onScreen = saturate(min(edge.x, edge.y) * 50.0);
                    if (onScreen > 0.0)
                    {
                        // a hole in the history (freshly uncovered): the depth of the pixel it lands on (mip 0: the
                        // exact pixel, valid however the camera moved; a coarse mip's depth is one pixel of a block that
                        // no longer lines up after the camera moved, and every far sample was a "hole" in motion)
                        int2 hp = clamp(int2(puv * sp.full.xy), int2(0, 0), int2(sp.full.xy) - 1);
                        float histDepth = tex2.Load(int3(hp, 0)).a;
                        float rel = abs(histDepth - prevDepthW) / max(prevDepthW, 1e-3);
                        valid = (moving ? 1.0 : saturate(2.0 - rel * 10.0)) * onScreen;  // (a moving object's last depth is unknown)
                        // the light: filtered, from a mip that grows with the distance (a point load of a coarse
                        // mip jumped from block to block as the image moved: blotches crawling with the camera)
                        float hmip = clamp(log2(px) - 4.0, 0.0, historyMip);
                        float3 hist = tex2.SampleLevel(linearSampler, puv, hmip).rgb;
                        // the sample's surface must face this pixel (its back gives no light, it only occludes)
                        float4 sn = tex1.Load(int3(spx, 0));
                        float facing = sn.a > 0.5 ? saturate(-dot(normalize(sn.xyz * 2.0 - 1.0), dirWS) * 4.0 + 0.25) : 1.0;
                        radiance = hist * (historyRatio * bounce) * facing;
                    }
                }
                ssgiAdd(sh, radiance, dirWS, weight * valid);
                knownLight += radiance * (weight * valid);
                knownWeight += weight * valid;
                holeBasis += (weight * (1.0 - valid)) * float4(SSGI_Y0, SSGI_Y1 * dirWS);
            }
            // between the direction to the camera and the last thing seen: the screen cannot say what is there
            unknown[side] = side == 0 ? ssgiSectors(u0, uLast) : ssgiSectors(uLast, u0);
        }
        // sectors nothing covered: the fallback in their direction (4 groups of 8), and the visibility
        unknown[0] &= ~occluded;
        unknown[1] &= ~(occluded | unknown[0]);
        for (int g = 0; g < 4; ++g)
        {
            uint shift = uint(g * 8);
            float closed = float(countbits((occluded >> shift) & 0xFFu));
            float off0 = float(countbits((unknown[0] >> shift) & 0xFFu));
            float off1 = float(countbits((unknown[1] >> shift) & 0xFFu));
            float off = off0 + off1;
            float open = 8.0 - closed - off;
            float measure = groupSin[g] * groupCos[g] * projLen;
            visClosed += closed * measure;
            visOpen += open * measure;
            visOff += off * measure;
            visOffOpen += (off0 * unknownOpen[0] + off1 * unknownOpen[1]) * measure;
            if (open + off > 0.0)
            {
                float theta = (float(g) + 0.5) / 4.0 * SSGI_PI - SSGI_PI * 0.5 + n;
                float3 dirView = V * cos(theta) + ortho * sin(theta);
                float3 dirWS = normalize(mul(invView, float4(dirView, 0.0)).xyz);
                float3 light = 0;
                if (!complete)
                    light = meBaseRadiance(place, dirWS) * fallbackScale;
                float w = sectorAngle * groupSin[g] * sliceMeasure;
                ssgiAdd(sh, light, dirWS, open * w);
                ssgiAdd(offSh, light, dirWS, off * w);
            }
        }
    }
    // the openness of the pixel: the known directions and the guess for the unknown ones (closed room: dark, terrain: sky);
    // a complete base light knows them
    float total = visOpen + visClosed + visOff;
    float openness = total > 1e-4 && !complete ? (visOpen + visOffOpen) / total : 1.0;
    openness = lerp(openness, 1.0, place.probes.weight);  // (probes measured the light here: walls off the screen are in it)
    sh.y += offSh.y * openness;
    sh.cocg += offSh.cocg * openness;
    // covered sectors without a valid history: the average light of the covered ones with it, or (little known)
    // the fallback toward the normal times the openness
    float3 around = meBaseRadiance(place, nWS) * (complete ? 1.0 : fallbackScale * openness);
    float3 holeLight = knownWeight > 1e-6 ? lerp(around, knownLight / knownWeight, saturate(knownWeight / (0.1 * SSGI_PI))) : around;
    float3 ycc = meRgbToYCoCg(holeLight);
    sh.y += ycc.x * holeBasis;
    sh.cocg += ycc.yz * holeBasis.x;
    float visibility = total > 0.0 ? saturate((visOpen + visOff * openness) / total) : 1.0;
    outA.Store(id.xy, sh.y);
    // a moving object covered more than 1% of the hemisphere (2 pi): the depth's sign tells the accumulation
    if (complete)
        visibility += ME_SSGI_COMPLETE;  // the later passes and the upsampling mix pixels of one kind only
    outB.Store(id.xy, float4(sh.cocg, visibility, dynamicWeight > 0.0628 ? -depth : depth));
}

// ------------------------------------------------------------------------------ temporal accumulation
// tex0 = depth pyramid, tex1 = prepass normals, tex2 = raw A, tex3 = raw B (w: depth, negative = saw a moving object),
// tex4 = history A, tex5 = history B, tex6 = history C, tex7 = motion vectors (full resolution).

// The raw luminance (L0) averaged over the surface around a pixel: 3 x 3 taps two low-resolution pixels apart,
// weighted by the distance from this pixel's plane, each at most `cap` (a rare very bright sample, e.g. off a
// small sunlit patch, must not look like a change of the light to all its neighbors), and the taps' weight.
float ssgiRawMean(uint2 id, float depth, float3 normal, float cap, out float weight)
{
    int2 size = int2(sp.low.xy);
    float2 uv0 = (float2(ssgiFullPixel(id)) + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, depth, sp.uvToView);
    float3 n0v = normalize(mul(meViewMatrix(), float4(normal, 0.0)).xyz);
    float sum = 0.0, sumW = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 q = int2(id) + int2(x, y) * 2;
            if (any(q < 0) || any(q >= size))
                continue;
            float qd = abs(tex3.Load(int3(q, 0)).w);
            if (meScreenIsSky(qd) || meSsgiIsComplete(tex3.Load(int3(q, 0)).z) != meSsgiIsComplete(tex3.Load(int3(id, 0)).z))
                continue;
            int2 fq = min(ssgiFullPixel(uint2(q)), int2(sp.full.xy) - 1);
            float3 pq = meScreenViewPosition((float2(fq) + 0.5) * sp.full.zw, qd, sp.uvToView);
            float w = exp(-abs(dot(n0v, pq - p0)) / max(depth, 1e-3) * 60.0);
            sum += min(tex2.Load(int3(q, 0)).x, cap) * w;
            sumW += w;
        }
    weight = sumW;
    return sumW > 1e-4 ? sum / sumW : min(tex2.Load(int3(id, 0)).x, cap);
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
    float depth = abs(rawB.w);
    bool dynamicNow = rawB.w < 0.0;
    rawB.w = depth;
    int2 fp = min(ssgiFullPixel(id.xy), int2(sp.full.xy) - 1);
    float2 uv = (float2(fp) + 0.5) * sp.full.zw;
    bool sky = meScreenIsSky(depth);
    float3 normal = float3(0, 1, 0);
    if (!sky)
        normal = ssgiNormal(fp, meScreenViewPosition(uv, depth, sp.uvToView));
    float4 outAv = rawA;
    float4 outBv = rawB;
    float histLen = sky ? 0.0 : 1.0;  // this frame alone counts as one
    float moment = rawA.x * rawA.x;
    float dynamicPrev = 0.0;  // last frame's frames-to-go since its history saw a moving object (the taps' largest)
    float dynamic = dynamicNow ? SSGI_DYNAMIC_FRAMES : 0.0;  // this frame's (not accumulated: only this frame counts)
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
        for (int i = 0; i < 4; ++i)
        {
            int2 q = texel + ME_SCREEN_TAP[i];
            if (any(q < 0) || any(q >= size))
                continue;
            float4 hb = tex5.Load(int3(q, 0));
            float4 hc = tex6.Load(int3(q, 0));
            float w = bilinear[i] * meScreenHistoryWeight(depth, hb.w, normal, meOctDecode(hc.xy));
            if (w <= 0.0 || meSsgiIsComplete(hb.z) != meSsgiIsComplete(rawB.z))
                continue;
            histA += tex4.Load(int3(q, 0)) * w;
            histB += hb * w;
            histLength += meSsgiHistoryFrames(hc.z) * w;
            dynamicPrev = max(dynamicPrev, floor(max(hc.z, 0.0) / 64.0));
            histMoment += hc.w * w;
            weights += w;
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
            // anti-lag: the light changed (a lamp, the sun, something passing by) when the history is further from
            // this frame's samples averaged over the surface around the pixel than their noise allows. The noise is
            // the history's own (its variance over time: rare bright samples included, so a dark neighborhood
            // without one of them does not count as a change), divided by the taps averaged. Only a history of a
            // few frames knows its variance; a younger one is short anyway.
            //
            // Fireflies: a raw sample far above what the history knows (more than 8 sigma of its own noise plus half
            // its mean; four times it for light found with rays, one per pixel) is cut down to that, unless the light changed. (When the sun is partly hidden, auto exposure
            // brightens the image and the few sunlit patches left become very bright samples that rarely hit: single
            // bright pixels. The anti-lag counted one of them in its neighbors' average as a change of the light and
            // shortened their histories, which showed it almost whole.)
            if (histLength >= 4.0)
            {
                float sigmaHistory = sqrt(max(histMoment - histA.x * histA.x, 0.0));
                float cap = histA.x + 8.0 * sigmaHistory + sp.filter.y * abs(histA.x) + 1e-4;
                float tapsWeight;
                float mean = ssgiRawMean(id.xy, depth, normal, cap, tapsWeight);
                float sigma = sigmaHistory / sqrt(max(tapsWeight, 1.0));
                float tolerance = sp.temporal.z * sigma + 0.05 * abs(histA.x) + 1e-5;
                float excess = abs(histA.x - mean) - tolerance;
                if (excess > 0.0)
                {
                    float keep = tolerance / (tolerance + excess);
                    histLength = max(histLength * keep * keep, 1.0);
                }
                else if (rawA.x > cap)
                {
                    float scale = cap / rawA.x;
                    rawA *= scale;
                    rawB.xy *= scale;
                }
            }
            dynamic = dynamicNow ? SSGI_DYNAMIC_FRAMES : max(dynamicPrev - 1.0, 0.0);
            float cap = lerp(sp.temporal.x, min(SSGI_DYNAMIC_HISTORY, sp.temporal.x), dynamic / SSGI_DYNAMIC_FRAMES);
            histLen = min(histLength + (histLength < 4.0 ? 1.0 : sp.filter.x), cap);  // (light found with rays grows over some frames, bounce by bounce)
            float alpha = 1.0 / histLen;
            outAv = lerp(histA, rawA, alpha);
            outBv = float4(lerp(histB.xyz, rawB.xyz, alpha), depth);
            moment = lerp(histMoment, rawA.x * rawA.x, alpha);
        }
    }
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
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
        float w = kernel[x + 1] * kernel[y + 1] * exp(-plane * 60.0) * pow(saturate(dot(n0, meOctDecode(c.xy))), 8.0);
        ta[k] = a;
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
        // one ray per pixel: a pixel none of whose rays met the small bright thing its neighbors met has no noise of its own, and
        // stayed a dark speck between them
        if (sp.filter.w > 0.5)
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
