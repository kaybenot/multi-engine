// Screen-space global illumination (src/ScreenSpaceGI.cpp, docs/design/ssgi.md §4-5): diffuse light
// bounced off what is on screen, at a low resolution, as spherical harmonics (luminance L1 + chroma
// L0, YCoCg) that materials evaluate for their own normal (me_lighting.slang: meIndirectDiffuse).
//
//   csSsgiTrace     horizons with a visibility bitmask (Therrien, Levesque, Gilet 2023): per slice 32
//                   sectors of the normal's hemisphere; a sample covers the sectors between its front
//                   and back (a constant thickness), lights the newly covered ones with last frame's
//                   color history; sectors nothing covers take the fallback (meIndirectFallback)
//   csSsgiTemporal  accumulation over frames: motion vectors, rejection by depth and normal, history
//                   length per pixel; a fast history of the luminance shortens the long one when the light
//                   changed (anti-lag); a young history shows a wide gather of the raw samples (history fix)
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
    float4 temporal;  // x = max history (frames), y = 1: no history (reset), z = anti-lag (fast history noise multiple), w = debug (2: raw)
    float4 filter;    // filter passes: x = a-trous step (low-res pixels), y = luminance weight strength, z = debug (1, 2: no filter);
                      // trace / temporal: x = history fix radius (low-res pixels), y = history fix frames, z = fast history frames,
                      // w = this frame's pre-exposure over the history's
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
[[vk::binding(13, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outC;   // oct normal, history length, fast luminance

static const float SSGI_PI = 3.14159265358979;
static const float SSGI_Y0 = 0.282095;
static const float SSGI_Y1 = 0.488603;

float ssgiNoise(float2 p, float frame)  // interleaved gradient noise, moved every frame (Jimenez 2014)
{
    p += 5.588238 * frame;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// White noise from a pixel and the frame (PCG hash, Jarzynski & Olano 2020): the rotation of the wide gathers.
// (Not the interleaved gradient noise of the trace: its neighbors turn almost alike, and a sparse disk of taps
// turned alike prints arcs that the bounce then carries from frame to frame.)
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
            bool lastSky = false;              // the last thing the march saw was the sky (the open sky goes on past it)
            // steps samples within the radius (denser near the pixel), then 2 far ones (coarse mips): a ceiling or a
            // wall beyond the radius still closes the hemisphere. The first far one anywhere between the radius and the
            // screen's edge (evenly in the logarithm of the distance, a new place every frame), the second at the edge
            // (the last thing the screen shows that way: a wall, a ceiling, the sky; beyond it the screen cannot say).
            // (The first far one used to be always at 2-3x the radius: what lay between the radius and there, or
            // further, was never seen, and a bright patch or a dark object at exactly that distance drew rings.)
            float farLog = log2(max(edgePx - 2.0, radiusPx + 1.0) / max(radiusPx + float(steps), 1.0));
            for (int i = 0; i < steps + 2; ++i)
            {
                float t = (float(i) + frac(noise2 + float(i) * 0.618034)) / float(steps);
                float px = i < steps ? t * t * radiusPx + float(i) + 1.0
                                     : i == steps ? (radiusPx + float(steps)) * exp2(farLog * frac(noise2 * 7.0 + noise)) : edgePx - 2.0;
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
                    lastSky = true;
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
                lastSky = false;
                if (dot(delta, N) < 0.01 * len)  // in this pixel's tangent plane (or below): no occluder
                    continue;
                // the assumed thickness: the setting near the pixel; far samples are more likely walls than posts, and
                // the samples get sparse far away (a thin shell there would let the fallback through the gaps)
                float thick = max(thickness, 0.3 * len);
                float3 back = normalize(S + normalize(S) * thick - P);
                float thetaBack = sign * ssgiAcos(clamp(dot(back, V), -1.0, 1.0));
                float a = (clamp(min(thetaFront, thetaBack) - n, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI;
                float b = (clamp(max(thetaFront, thetaBack) - n, -SSGI_PI * 0.5, SSGI_PI * 0.5) + SSGI_PI * 0.5) / SSGI_PI;
                // the two far samples close everything below them like a classic horizon (far away the screen shows big
                // surfaces: walls, a ceiling, terrain, and two samples cannot cover them sector by sector), but only when
                // they hit a big surface: the screen beside them (across the slice, a third of their distance away) at
                // about their depth. A character or a post there is a narrow thing and only covers its thickness. (A far
                // sample at a fixed distance that closed everything when it hit something drew rings around every object:
                // the floor at that distance from a character went dark, nearer and farther not, and the rings moved
                // and flickered with it. Every sample past the radius was a horizon too: a dark halo on the wall far
                // behind a character.)
                bool horizon = false;
                if (i >= steps)
                {
                    float2 across = float2(-d.y, d.x) * (px * 0.33) * sp.full.zw;
                    horizon = true;
                    for (int k = 0; k < 2; ++k)
                    {
                        float2 nuv = clamp(suv + (k == 0 ? across : -across), 0.0, 1.0);
                        float nd = tex0.Load(int3(min(int2(nuv * sp.full.xy) >> int(mip), int2(mipSize) - 1), int(mip))).r;
                        horizon = horizon && !meScreenIsSky(nd) && abs(nd - sd) < 0.2 * sd + thick;
                    }
                }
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
            // the march ends at the screen's edge: past the last surface it saw there (toward this side's horizon) the
            // screen shows nothing either. Open sky only if the sky was the last thing seen; otherwise unknown (a closed
            // room's walls near the top of the screen took the sky's light there: a band that moved with the camera)
            if (!lastSky)
                unknownBits[side] |= (side == 0 ? ssgiSectors(uLast, 1.0) : ssgiSectors(0.0, uLast)) & ~occluded;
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
    // stays dark where the camera does not look; open terrain gets the sky). Little or nothing known (a floor at
    // the bottom of the screen: its directions show only floor or leave the screen): the light of what the screen
    // shows around it, last frame's color history at its coarsest mip (in a room the room, outdoors with the sky
    // in it), not the sky itself (that lit the floor of a closed room blue at the screen's corners)
    float openness = knownOpen + knownClosed > 1e-4 ? knownOpen / (knownOpen + knownClosed) : 1.0;
    float3 around = meIndirectFallback(positionWS, nWS) * sp.light.y;
    if (historyRatio > 0.0)
    {
        float prevDepthP;
        float2 puvP = saturate(meScreenPrevUv(positionWS, prevViewProj, prevDepthP));
        around = tex2.SampleLevel(linearSampler, puvP, historyMip).rgb * (historyRatio * sp.light.x);  // (filtered: no blocks)
    }
    float3 unknownLight = lerp(around, knownWeight > 1e-6 ? knownLight / knownWeight : around, saturate(knownWeight / (0.1 * SSGI_PI)));
    float3 ycc = meRgbToYCoCg(unknownLight);
    sh.y += ycc.x * unknownBasis;
    sh.cocg += ycc.yz * unknownBasis.x;
    float total = knownOpen + knownClosed + unknownOpen;
    float visibility = total > 0.0 ? saturate((knownOpen + unknownOpen * openness) / total) : 1.0;
    outA.Store(id.xy, sh.y);
    outB.Store(id.xy, float4(sh.cocg, visibility, depth));
}

// The raw luminance averaged over the surface around a pixel (4 taps on a disk of 0.3 sp.filter.x low-resolution
// pixels, turned per frame, weighted by the distance from this pixel's plane), the spread of the taps (the
// noise of one sample) and their weight.
void ssgiGatherLuminance(uint2 id, float depth, float3 normal, out float mean, out float spread, out float weight)
{
    int2 size = int2(sp.low.xy);
    float2 uv0 = (float2(id) * sp.light.z + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, depth, sp.uvToView);
    float3 n0v = normalize(mul(meViewMatrix(), float4(normal, 0.0)).xyz);
    float y = tex2.Load(int3(id, 0)).x;
    float sum = y, sum2 = y * y, sumW = 1.0;
    float turn = ssgiHash(uint2(7u, 3u), sp.trace2.y) * 6.2831853;  // (one turn per frame: neighbors read neighbors, the cache helps)
    for (int k = 0; k < 4; ++k)
    {
        float r = max(sp.filter.x * 0.3, 1.5) * sqrt((float(k) + 0.5) / 4.0);  // (small: the long history it is compared with is sharp)
        float angle = float(k) * 2.3999632 + turn;
        int2 q = int2(id) + int2(round(float2(cos(angle), sin(angle)) * r));
        if (any(q < 0) || any(q >= size))
            continue;
        float qd = tex3.Load(int3(q, 0)).w;
        if (meScreenIsSky(qd))
            continue;
        int2 fq = min(ssgiFullPixel(uint2(q)), int2(sp.full.xy) - 1);
        float3 pq = meScreenViewPosition((float2(fq) + 0.5) * sp.full.zw, qd, sp.uvToView);
        float w = exp(-abs(dot(n0v, pq - p0)) / max(depth, 1e-3) * 60.0);
        float v = tex2.Load(int3(q, 0)).x;
        sum += v * w;
        sum2 += v * v * w;
        sumW += w;
    }
    mean = sum / sumW;
    spread = sqrt(max(sum2 / sumW - mean * mean, 0.0));
    weight = sumW;
}

// ------------------------------------------------------------------------------ temporal accumulation
// tex0 = depth pyramid, tex1 = prepass normals, tex2 = raw A, tex3 = raw B, tex4 = history A,
// tex5 = history B, tex6 = history C, tex7 (binding 8) = motion vectors (full resolution).
[[vk::binding(8, 1)]] Texture2D<float4> tex7;

// The history fix: a pixel with a young history (just uncovered, after a cut, after a big change of the light)
// would show its own few samples, noise the bounce then carries around the room for seconds (the next frames
// gather light from this one). A wide gather of the raw samples on the same surface stands in for them
// (8 taps on a disk of sp.filter.x low-resolution pixels, turned per 4 x 4 block and frame, weighted by the
// distance from this pixel's plane and the normal), less and less up to sp.filter.y frames of history.
void ssgiHistoryFix(uint2 id, float depth, float3 normal, float histLen, inout float4 a, inout float4 b)
{
    int2 size = int2(sp.low.xy);
    float2 uv0 = (float2(id) * sp.light.z + 0.5) * sp.full.zw;
    float3 p0 = meScreenViewPosition(uv0, depth, sp.uvToView);
    float3 n0v = normalize(mul(meViewMatrix(), float4(normal, 0.0)).xyz);
    float4 sumA = a, sumB = b;  // the pixel itself, weight 1
    float sumW = 1.0;
    float turn = ssgiHash(id >> 2u, sp.trace2.y) * 6.2831853;  // (per 4 x 4 block: coherent reads within it)
    float radius = sp.filter.x;
    for (int k = 0; k < 8; ++k)
    {
        float r = radius * sqrt((float(k) + 0.5) / 8.0);
        float angle = float(k) * 2.3999632 + turn;  // golden angle spiral
        int2 q = int2(id) + int2(round(float2(cos(angle), sin(angle)) * r));
        if (any(q < 0) || any(q >= size))
            continue;
        float4 qa = tex2.Load(int3(q, 0));
        float4 qb = tex3.Load(int3(q, 0));
        if (meScreenIsSky(qb.w))
            continue;
        int2 fq = min(ssgiFullPixel(uint2(q)), int2(sp.full.xy) - 1);
        float3 pq = meScreenViewPosition((float2(fq) + 0.5) * sp.full.zw, qb.w, sp.uvToView);
        float plane = abs(dot(n0v, pq - p0)) / max(depth, 1e-3);
        float3 nq = tex1.Load(int3(fq, 0)).xyz * 2.0 - 1.0;
        float facing = dot(nq, nq) > 0.25 ? saturate(dot(normalize(nq), normal)) : 1.0;
        float w = exp(-plane * 60.0) * facing * facing * facing * facing;
        sumA += qa * w;
        sumB += qb * w;
        sumW += w;
    }
    float keep = saturate((histLen - 1.0) / max(sp.filter.y - 1.0, 1.0));  // how much of the pixel's own sample
    float depthKeep = b.w;
    a = lerp(sumA / sumW, a, keep);
    b = lerp(sumB / sumW, b, keep);
    b.w = depthKeep;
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
    bool accumulated = false;
    float fastY0 = 0.0;
    if (sp.temporal.y < 0.5 && sp.temporal.w < 1.5 && !meScreenIsSky(depth))
    {
        // last frame's texels where this pixel was (bilinear, each weighted by how well depth and normal match)
        float2 motion = tex7.Load(int3(fp, 0)).xy;
        float2 prevUv = meScreenReproject(uv, motion);
        int2 texel;
        float4 bilinear;
        meScreenBilinearLow(prevUv, sp.full.xy, sp.light.z, texel, bilinear);
        float4 histA = 0, histB = 0;
        float histLength = 0.0, histFast = 0.0, weights = 0.0;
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
            histFast += hc.w * w;
            weights += w;
        }
        if (weights > 0.05)
        {
            // (in last frame's pre-exposed units: into this frame's)
            histA *= sp.filter.w / weights;
            histB.xy *= sp.filter.w / weights;
            histB.zw /= weights;
            histFast *= sp.filter.w / weights;
            histLength /= weights;
            // two histories of the luminance: the long one (what is shown: little noise) and a fast one of a few
            // frames of the raw luminance averaged over the surface around the pixel (little noise too, little
            // detail). When the light changes (a lamp, the sun patch moving, the bounce settling after something
            // passed by: the bounce goes through last frame's image, so with the long history alone it settles over
            // seconds) and the long one is further from the fast one than k times the fast one's noise (plus a
            // twentieth), the long one is counted shorter: it takes the new samples in faster (and a short history
            // gets the history fix: smooth). Neither history is clamped: with a few samples per pixel the noise is
            // skewed (rare bright samples from sunlit patches), clamping to a noisy range darkened the result, and
            // the raw neighborhood's range jumped from pixel to pixel into crawling blotches
            float gathered, spread, gatheredWeight;
            ssgiGatherLuminance(id.xy, depth, normal, gathered, spread, gatheredWeight);
            float fastLen = min(histLength + 1.0, sp.filter.z);
            fastY0 = lerp(histFast, gathered, 1.0 / fastLen);
            // (k times the fast one's noise, plus a twentieth: a wider window, both histories' noise times 2-3, let
            // the bounce settle for seconds after something passed by)
            float window = sp.temporal.z * spread / sqrt(gatheredWeight * fastLen) + 0.05 * abs(fastY0);
            float lag = abs(histA.x - fastY0);
            if (lag > window)
                histLength = min(histLength, max(sp.filter.z, histLength * window / lag));
            histLen = min(histLength + 1.0, maxHistory);
            float4 newA = rawA, newB = rawB;
            if (histLen < sp.filter.y)
                ssgiHistoryFix(id.xy, depth, normal, histLen, newA, newB);
            float alpha = 1.0 / histLen;
            outAv = lerp(histA, newA, alpha);
            outBv = float4(lerp(histB.xyz, newB.xyz, alpha), depth);
            accumulated = true;
        }
        else
        {
            histLen = 1.0;
        }
    }
    if (!accumulated && !meScreenIsSky(depth) && sp.temporal.w < 1.5)
        ssgiHistoryFix(id.xy, depth, normal, 1.0, outAv, outBv);  // no history (uncovered, a cut): the wide gather alone
    if (!accumulated && !meScreenIsSky(depth))
    {
        float spread, gatheredWeight;
        ssgiGatherLuminance(id.xy, depth, normal, fastY0, spread, gatheredWeight);
    }
    outA.Store(id.xy, outAv);
    outB.Store(id.xy, outBv);
    outC.Store(id.xy, float4(meOctEncode(normal), saturate(histLen / 255.0), fastY0));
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
