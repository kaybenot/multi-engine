// Screen-space global illumination (src/ScreenSpaceGI.cpp, docs/design/ssgi.md §4-5): diffuse light
// bounced off what is on screen, at a low resolution, as spherical harmonics (luminance L1 + chroma
// L0, YCoCg) that materials evaluate for their own normal (me_lighting.slang: meIndirectDiffuse).
//
//   csSsgiTrace     horizons with a visibility bitmask (Therrien, Levesque, Gilet 2023): per slice 32
//                   sectors of the normal's hemisphere; a sample covers the sectors between its front
//                   and back (a constant thickness), lights the newly covered ones with last frame's
//                   color history; sectors nothing covers take the fallback (meIndirectFallback)
//   csSsgiTemporal  accumulation over frames: motion vectors, rejection by depth and normal, history
//                   length per pixel, the history clamped to the neighborhood's range
//   csSsgiFilter    joint bilateral a-trous 3 x 3 (plane distance, normal, luminance)
//
// Set 0 is the frame set (meFrame, the sky's harmonics: the fallback), set 1 the screen pass layout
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
    float4 temporal;  // x = max history (frames), y = 1: no history (reset), z = neighborhood clamp (sigmas), w = debug (2: raw)
    float4 filter;    // x = a-trous step (low-res pixels), y = luminance weight strength, z = debug (1, 2: no filter)
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiParams> sp;
[[vk::binding(1, 1)]] Texture2D<float4> tex0;
[[vk::binding(2, 1)]] Texture2D<float4> tex1;
[[vk::binding(3, 1)]] Texture2D<float4> tex2;
[[vk::binding(4, 1)]] Texture2D<float4> tex3;
[[vk::binding(5, 1)]] Texture2D<float4> tex4;
[[vk::binding(6, 1)]] Texture2D<float4> tex5;
[[vk::binding(7, 1)]] Texture2D<float4> tex6;
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outA;  // luminance SH
[[vk::binding(12, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outB;  // Co, Cg, visibility, depth
[[vk::binding(13, 1)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture2D)<float4> outC;     // oct normal, history length

static const float SSGI_PI = 3.14159265358979;
static const float SSGI_Y0 = 0.282095;
static const float SSGI_Y1 = 0.488603;

float ssgiNoise(float2 p, float frame)  // interleaved gradient noise, moved every frame (Jimenez 2014)
{
    p += 5.588238 * frame;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// The full-resolution pixel a low-resolution one stands for (the top-left of its block).
int2 ssgiFullPixel(uint2 id) { return int2(id) * int(sp.light.z); }

// The world-space normal of a full-resolution pixel (tex1 = the prepass normals); pixels without one
// (alpha-clipped surfaces: depth only) get it from the depth (tex0 = depth pyramid, mip 0).
float3 ssgiNormal(int2 p, float3 positionView)
{
    float4 n = tex1.Load(int3(p, 0));
    float3 nw = n.xyz * 2.0 - 1.0;
    if (dot(nw, nw) > 0.25)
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

// A mask of the sectors between a and b (0..1 over the normal's hemisphere in the slice), 32 sectors.
uint ssgiSectors(float a, float b)
{
    uint start = uint(clamp(floor(a * 32.0), 0.0, 31.0));
    uint end = uint(clamp(ceil(b * 32.0), 0.0, 32.0));
    if (end <= start)
        return 0u;
    uint count = end - start;
    return (count >= 32u ? 0xFFFFFFFFu : ((1u << count) - 1u)) << start;
}

uint ssgiBits(uint v) { return countbits(v); }

// acos to ~1e-4 rad without the library call (Abramowitz & Stegun 4.4.45): three per sample.
float ssgiAcos(float x)
{
    float a = abs(x);
    float r = ((-0.0187293 * a + 0.0742610) * a - 0.2121144) * a + 1.5707288;
    r *= sqrt(max(1.0 - a, 0.0));
    return x < 0.0 ? SSGI_PI - r : r;
}

// ------------------------------------------------------------------------------ trace
// tex0 = depth pyramid (linear view depth, min mips), tex1 = prepass normals (world, full resolution),
// tex2 = last frame's color history (rgb pre-exposed, a = its view depth; mips).
// outA = luminance SH, outB = (Co, Cg, visibility, view depth).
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
    float4x4 prevViewProj = meColumns(meFrame.prevViewProj[0], meFrame.prevViewProj[1], meFrame.prevViewProj[2], meFrame.prevViewProj[3]);

    float radius = sp.trace.x;
    float thickness = sp.trace.y;
    float radiusPx = min(radius / max(depth, 0.05) * sp.full.y / (2.0 * abs(sp.uvToView.y)), sp.trace.z);
    int steps = int(sp.trace.w);
    int slices = int(sp.trace2.x);
    float historyRatio = sp.trace2.z;
    float historyMip = sp.trace2.w - 1.0;
    float pyramidMip = sp.light.w - 1.0;
    float noise = ssgiNoise(float2(id.xy), sp.trace2.y);
    float noise2 = ssgiNoise(float2(id.xy) + float2(17.0, 31.0), sp.trace2.y);

    SsgiSH sh;
    sh.y = 0;
    sh.cocg = 0;
    // what the screen shows (open sky and lit occluders): its average light stands in for the directions it
    // cannot show (rays leaving the view in front of the screen's edge or behind the camera)
    float3 knownLight = 0;
    float knownWeight = 0.0;
    float4 unknownBasis = 0;  // the harmonics basis of the unknown directions, weighted
    float knownOpen = 0.0, knownClosed = 0.0, unknownOpen = 0.0;  // cosine-weighted measures
    float sliceMeasure = SSGI_PI / float(slices);  // dphi of one slice (both sides of it)
    const float sectorAngle = SSGI_PI / 32.0;

    for (int s = 0; s < slices; ++s)
    {
        float phi = (float(s) + noise) / float(slices) * SSGI_PI;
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
        float n = (dot(projN, ortho) >= 0.0 ? 1.0 : -1.0) * ssgiAcos(clamp(dot(projN, V), -1.0, 1.0));

        uint occluded = 0u;
        // per side: the sectors the screen cannot show (between the view direction and the last point the march
        // saw: rays there leave the view in front of what the screen shows), and how much that counts
        uint unknownBits[2];
        float unknownWeight[2];
        float u0 = (SSGI_PI * 0.5 - n) / SSGI_PI;  // the view direction in sector units: + side above, - side below
        for (int side = 0; side < 2; ++side)
        {
            float2 d = side == 0 ? dir : -dir;
            float sign = side == 0 ? 1.0 : -1.0;
            // the screen edge along this direction, in pixels: when it is within 2x the radius the rays that leave
            // the view there are unknown; beyond 4x the radius the far samples stopped before it (smooth in between)
            float2 room = float2(d.x > 0.0 ? 1.0 - uv.x : uv.x, d.y > 0.0 ? 1.0 - uv.y : uv.y) * sp.full.xy;
            float2 ad = max(abs(d), 1e-4);
            float edgePx = min(room.x / ad.x, room.y / ad.y);
            unknownWeight[side] = 1.0;
            float prevPx = 0.0;
            float lastTheta = sign * SSGI_PI;  // nothing seen: the whole side unknown
            // steps samples within the radius (denser near the pixel), then 2 far ones (2x, 4x the radius, coarse
            // mips): a ceiling or a wall beyond the radius still closes the hemisphere
            for (int i = 0; i < steps + 2; ++i)
            {
                float t = (float(i) + frac(noise2 + float(i) * 0.618034)) / float(steps);
                // far samples: 2x the radius, then the screen's edge (the last thing the screen shows that way: a wall, a
                // ceiling, the sky); what lies beyond it, the screen cannot say
                float px = i < steps ? t * t * radiusPx + float(i) + 1.0 : i == steps ? radiusPx * (2.0 + noise2) : edgePx - 2.0;
                if (i >= steps)
                {
                    px = min(px, edgePx - 2.0);
                    if (px <= prevPx + 1.0)
                        continue;
                }
                prevPx = px;
                float2 suv = uv + d * px * sp.full.zw;
                if (any(suv < 0.0) || any(suv > 1.0))
                    break;
                float mip = clamp(floor(log2(max(px, 1.0))) - 2.0, 0.0, pyramidMip);

                float2 mipSize = max(floor(sp.full.xy / exp2(mip)), 1.0);
                int2 texel = min(int2(suv * sp.full.xy) >> int(mip), int2(mipSize) - 1);  // (texel t of mip k = pixel t 2^k)
                float sd = tex0.Load(int3(texel, int(mip))).r;
                if (meScreenIsSky(sd))
                {
                    // the sky: rays toward it escape (open), up to the direction of that pixel's camera ray
                    lastTheta = sign * ssgiAcos(clamp(dot(normalize(meScreenViewRay(suv, sp.uvToView)), V), -1.0, 1.0));
                    continue;
                }
                float2 tuv = (float2(texel) * exp2(mip) + 0.5) * sp.full.zw;  // (the full-resolution pixel the texel holds)
                float3 S = meScreenViewPosition(tuv, sd, sp.uvToView);
                float3 delta = S - P;
                float len = length(delta);
                if (len < 1e-4)
                    continue;
                float3 front = delta / len;
                float thetaFront = sign * ssgiAcos(clamp(dot(front, V), -1.0, 1.0));
                lastTheta = thetaFront;
                if (dot(delta, N) < 0.01 * len)  // in this pixel's tangent plane (or below): no occluder
                    continue;
                // the assumed thickness: the setting near the pixel; far samples are more likely walls than posts, and
                // the samples get sparse far away (a thin shell there would let the fallback through the gaps)
                float thick = max(thickness, 0.3 * len);
                float3 back = normalize(S + normalize(S) * thick - P);
                float thetaBack = sign * ssgiAcos(clamp(dot(back, V), -1.0, 1.0));
                float a = (clamp(min(thetaFront, thetaBack) - n, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI;
                float b = (clamp(max(thetaFront, thetaBack) - n, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI;
                // far samples (past the radius) close everything below them like a classic horizon: far away the
                // screen shows big surfaces (walls, a ceiling, terrain), and two samples cannot cover them in slices
                const bool horizon = i >= steps || len > radius;  // (past the radius in metres too)
                uint mask = !horizon ? ssgiSectors(a, b) : side == 0 ? ssgiSectors(a, 1.0) : ssgiSectors(0.0, b);
                uint fresh = mask & ~occluded;
                occluded |= mask;
                if (fresh == 0u)
                    continue;
                // light from the sample's surface toward this pixel: last frame's color there
                float3 dirWS = normalize(mul(invView, float4(front, 0.0)).xyz);
                float3 sampleWS = mul(invView, float4(S, 1.0)).xyz;
                float3 radiance;
                float prevDepth;
                float2 puv = meScreenPrevUv(sampleWS, prevViewProj, prevDepth);
                float2 edge = min(puv, 1.0 - puv);
                float onScreen = saturate(min(edge.x, edge.y) * 20.0);
                float valid = 0.0;
                float3 screenLight = 0;
                if (historyRatio > 0.0 && onScreen > 0.0)
                {
                    float hmip = min(mip, historyMip);  // (the same mip as the depth: its alpha is the same pixel's depth)
                    // the texel itself (not filtered: its alpha is the depth of one pixel, the one the sample stands for)
                    float2 hsize = max(floor(sp.full.xy / exp2(hmip)), 1.0);
                    float4 hist = tex2.Load(int3(min(int2(puv * sp.full.xy) >> int(hmip), int2(hsize) - 1), int(hmip)));
                    // a hole in the history (freshly uncovered): its depth does not match where the sample was
                    valid = saturate(1.5 - abs(hist.a - prevDepth) / max(prevDepth, 1e-3) * 5.0) * onScreen;
                    // the sample's surface must face this pixel (its back gives no light, it only occludes)
                    float3 sn = tex1.Load(int3(int2(suv * sp.full.xy), 0)).xyz * 2.0 - 1.0;
                    float facing = dot(sn, sn) > 0.25 ? saturate(-dot(normalize(sn), dirWS) * 4.0 + 0.25) : 1.0;
                    screenLight = hist.rgb * (historyRatio * sp.light.x) * facing;
                }
                // where the history does not know the surface (a hole, the screen's edge, the first frame) it gets the
                // average light of what is known, like the directions the screen cannot show (unknownBasis), and counts
                // as dark in that average (the sky there would light a closed room)
                radiance = screenLight;
                if (historyRatio <= 0.0)  // no color history at all (the first frame after a cut): the fallback, no black frame
                {
                    radiance = meIndirectFallback(positionWS, dirWS) * sp.light.y;
                    valid = 1.0;
                }
                float thetaMid = 0.5 * (thetaFront + thetaBack);
                float weight = float(ssgiBits(fresh)) * sectorAngle * abs(sin(thetaMid)) * sliceMeasure;
                ssgiAdd(sh, radiance, dirWS, weight * valid);
                knownLight += radiance * (weight * valid);
                knownWeight += weight;
                unknownBasis += (weight * (1.0 - valid)) * float4(SSGI_Y0, SSGI_Y1 * dirWS);
            }
            float uLast = (clamp(lastTheta - n, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI;
            unknownBits[side] = (side == 0 ? ssgiSectors(u0, uLast) : ssgiSectors(uLast, u0)) & ~occluded;
        }
        // sectors nothing covered: the fallback in their direction (4 groups of 8), and the visibility. Directions
        // the screen cannot show (unknownBits) take the average light of the ones it shows (unknownBasis)
        for (int g = 0; g < 4; ++g)
        {
            float psi = (float(g) + 0.5) / 4.0 * SSGI_PI - SSGI_PI * 0.5;
            float theta = psi + n;
            float measure = abs(sin(theta)) * cos(psi) * projLen;
            uint shift = uint(g * 8);
            float closed = float(ssgiBits((occluded >> shift) & 0xFFu));
            float openAll = float(ssgiBits((~occluded >> shift) & 0xFFu));
            float dark = float(ssgiBits(((unknownBits[0] & ~occluded) >> shift) & 0xFFu)) * unknownWeight[0] +
                         float(ssgiBits(((unknownBits[1] & ~occluded) >> shift) & 0xFFu)) * unknownWeight[1];
            float open = openAll - dark;
            float3 dirView = V * cos(theta) + ortho * sin(theta);
            knownClosed += closed * measure;
            knownOpen += open * measure;
            unknownOpen += dark * measure;
            if (openAll > 0.0)
            {
                float3 dirWS = normalize(mul(invView, float4(dirView, 0.0)).xyz);
                float3 light = meIndirectFallback(positionWS, dirWS) * sp.light.y;
                float w = sectorAngle * abs(sin(theta)) * sliceMeasure;
                if (open > 0.0)
                {
                    ssgiAdd(sh, light, dirWS, open * w);
                    knownLight += light * (open * w);
                    knownWeight += open * w;
                }
                unknownBasis += dark * w * float4(SSGI_Y0, SSGI_Y1 * dirWS);
            }
        }
    }
    // off-screen directions: assumed as open as the ones the screen showed (a closed room seen from inside
    // stays dark where the camera does not look; open terrain gets the sky); nothing known: the sky
    float openness = knownOpen + knownClosed > 1e-4 ? knownOpen / (knownOpen + knownClosed) : 1.0;
    float3 unknownLight = knownWeight > 1e-6 ? knownLight / knownWeight : meIndirectFallback(positionWS, nWS) * sp.light.y;
    float3 ycc = meRgbToYCoCg(unknownLight);
    sh.y += ycc.x * unknownBasis;
    sh.cocg += ycc.yz * unknownBasis.x;
    float total = knownOpen + knownClosed + unknownOpen;
    float visibility = total > 0.0 ? saturate((knownOpen + unknownOpen * openness) / total) : 1.0;
    outA.Store(id.xy, sh.y);
    outB.Store(id.xy, float4(sh.cocg, visibility, depth));
}

// ------------------------------------------------------------------------------ temporal accumulation
// tex0 = depth pyramid, tex1 = prepass normals, tex2 = raw A, tex3 = raw B, tex4 = history A,
// tex5 = history B, tex6 = history C, tex7 (binding 8) = motion vectors (full resolution).
[[vk::binding(8, 1)]] Texture2D<float4> tex7;

[shader("compute")]
[numthreads(8, 8, 1)]
void csSsgiTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.low.xy)))
        return;
    int2 size = int2(sp.low.xy);
    float4 rawA = tex2.Load(int3(id.xy, 0));
    float4 rawB = tex3.Load(int3(id.xy, 0));
    float depth = rawB.w;
    int2 fp = min(ssgiFullPixel(id.xy), int2(sp.full.xy) - 1);
    float2 uv = (float2(fp) + 0.5) * sp.full.zw;
    float3 normal = float3(0, 1, 0);
    if (!meScreenIsSky(depth))
        normal = ssgiNormal(fp, meScreenViewPosition(uv, depth, sp.uvToView));
    float maxHistory = sp.temporal.x;
    float4 outAv = rawA;
    float4 outBv = rawB;
    float histLen = meScreenIsSky(depth) ? 0.0 : 1.0;  // this frame alone counts as one
    if (sp.temporal.y < 0.5 && sp.temporal.w < 1.5 && !meScreenIsSky(depth))
    {
        // the neighborhood of the raw result: mean and deviation of luminance and chroma (L0)
        float3 m1 = 0, m2 = 0;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                int2 q = clamp(int2(id.xy) + int2(x, y), int2(0, 0), size - 1);
                float3 v = float3(tex2.Load(int3(q, 0)).x, tex3.Load(int3(q, 0)).xy);
                m1 += v;
                m2 += v * v;
            }
        m1 /= 9.0;
        float3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, 0.0));
        // last frame's texels where this pixel was (bilinear, each weighted by how well depth and normal match)
        float2 motion = tex7.Load(int3(fp, 0)).xy;
        float2 prevUv = meScreenReproject(uv, motion);
        int2 texel;
        float4 bilinear;
        meScreenBilinear(prevUv, sp.low.xy, texel, bilinear);
        float4 histA = 0, histB = 0;
        float histLength = 0.0, weights = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            int2 q = texel + ME_SCREEN_TAP[i];
            if (any(q < 0) || any(q >= size))
                continue;
            float4 hb = tex5.Load(int3(q, 0));
            float4 hc = tex6.Load(int3(q, 0));
            float w = bilinear[i] * meScreenHistoryWeight(depth, hb.w, normal, meOctDecode(hc.xy));
            if (w <= 0.0)
                continue;
            histA += tex4.Load(int3(q, 0)) * w;
            histB += hb * w;
            histLength += hc.z * 255.0 * w;
            weights += w;
        }
        if (weights > 0.05)
        {
            histA /= weights;
            histB /= weights;
            histLength /= weights;
            // clamp to the neighborhood (fast reaction to a changed light without noise feeding it)
            float k = sp.temporal.z;
            float3 lo = m1 - sigma * k, hi = m1 + sigma * k;
            float y0 = clamp(histA.x, lo.x, hi.x);
            float ratio = histA.x > 1e-6 ? y0 / histA.x : 1.0;
            float3 clampedL1 = histA.yzw * ratio;
            float2 cocg = clamp(histB.xy, lo.yz, hi.yz);
            // a big clamp (the light changed): a shorter history, so the new light comes in faster
            float change = abs(y0 - histA.x) / max(max(histA.x, y0), 1e-4);
            histLength *= saturate(1.0 - change * 2.0);
            histLen = min(histLength + 1.0, maxHistory);
            float alpha = 1.0 / histLen;
            outAv = lerp(float4(y0, clampedL1), rawA, alpha);
            outBv = float4(lerp(cocg, rawB.xy, alpha), lerp(histB.z, rawB.z, alpha), depth);
        }
        else
        {
            histLen = 1.0;
        }
    }
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
    outC.Store(id.xy, float4(meOctEncode(normal), saturate(histLen / 255.0), 1.0));
}

// ------------------------------------------------------------------------------ spatial filter
// tex2 = A, tex3 = B, tex4 = C (this frame, after accumulation or the last filter step).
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
    float2 uv0 = (float2(id.xy) * sp.light.z + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, b0.w, sp.uvToView);
    float3 n0 = meOctDecode(c0.xy);
    float3 n0v = normalize(mul(meViewMatrix(), float4(n0, 0.0)).xyz);
    float history = c0.z * 255.0;
    // little history (just uncovered): a wider luminance tolerance, so the filter blurs the noise more
    float lumTolerance = max(a0.x, 1e-4) * sp.filter.y * (1.0 + 4.0 / (1.0 + history));
    int step = int(sp.filter.x);
    float4 sumA = 0, sumB = 0;
    float sumW = 0.0;
    const float kernel[3] = { 0.25, 0.5, 0.25 };
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 q = int2(id.xy) + int2(x, y) * step;
            if (any(q < 0) || any(q >= size))
                continue;
            float4 a = tex2.Load(int3(q, 0));
            float4 b = tex3.Load(int3(q, 0));
            float4 c = tex4.Load(int3(q, 0));
            if (meScreenIsSky(b.w))
                continue;
            float2 uvq = (float2(q) * sp.light.z + 0.5) * sp.full.zw;
            float3 pq = meScreenViewPosition(uvq, b.w, sp.uvToView);
            // distance from the plane of this pixel (not the depth difference: a floor seen at a grazing
            // angle changes depth fast but stays in its plane)
            float plane = abs(dot(n0v, pq - p0)) / max(b0.w, 1e-3);
            float w = kernel[x + 1] * kernel[y + 1];
            w *= exp(-plane * 60.0);
            w *= pow(saturate(dot(n0, meOctDecode(c.xy))), 8.0);
            w *= exp(-abs(a.x - a0.x) / lumTolerance);
            sumA += a * w;
            sumB += b * w;
            sumW += w;
        }
    float4 outAv = sumW > 1e-6 ? sumA / sumW : a0;
    float4 outBv = sumW > 1e-6 ? sumB / sumW : b0;
    outBv.w = b0.w;  // the depth stays the pixel's own (upsampling compares it)
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
}
