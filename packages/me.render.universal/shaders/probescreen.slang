// The light probes' light of what the camera sees (shaders/lib/me_probescreen.slang, src/ProbeScreen.cpp): after the prepass or the
// G-buffer, one question for every block of 2 x 2 pixels, that of its first pixel, and a second one where another of them lies on
// another surface.
//
//   set 0      the camera's frame set (me_core.slang)
//   set 1, 1   the camera depth
//   set 1, 2   normals (the prepass's, or the G-buffer's: with the bumps)
//   set 1, 11  the answers, four parts beside each other, the second ones below
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_probescreen.slang"
#include "me_tier.slang"

[[vk::binding(1, 1)]] Texture2D<float4> cameraDepth;
[[vk::binding(2, 1)]] Texture2D<float4> cameraNormals;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> asked;

float depthOf(int2 pixel) { return cameraDepth.Load(int3(pixel, 0)).r; }
float3 placeOf(int2 pixel) { return meWorldPositionFromDepth((float2(pixel) + 0.5) * meFrame.screen.zw, depthOf(pixel)); }

// The plane of what a pixel shows where its block lies across an edge: from the pixels beside it that are nearest in depth.
float3 facetAlone(int2 q, float3 positionWS, int2 last)
{
    const float depth = depthOf(q);
    const int2 left = max(q - int2(1, 0), 0), right = min(q + int2(1, 0), last), up = max(q - int2(0, 1), 0), down = min(q + int2(0, 1), last);
    const float3 x = abs(depthOf(right) - depth) < abs(depthOf(left) - depth) && right.x != q.x || left.x == q.x ? placeOf(right) - positionWS : positionWS - placeOf(left);
    const float3 y = abs(depthOf(down) - depth) < abs(depthOf(up) - depth) && down.y != q.y || up.y == q.y ? placeOf(down) - positionWS : positionWS - placeOf(up);
    const float3 plane = cross(x, y);
    return plane * rsqrt(max(dot(plane, plane), 1e-30));
}

groupshared float told[64];  // how bright what each block of the group was told is (-1: nothing)

// Whether a block beside this one was told something clearly different: the light changes hard here (the end of a volume, a wall's foot).
bool changes(int2 at)
{
    const float mine = told[at.x + at.y * 8];
    bool found = false;
    for (int i = 0; i < 4; ++i)
    {
        const int2 q = at + int2(i == 0 ? 1 : i == 1 ? -1 : 0, i == 2 ? 1 : i == 3 ? -1 : 0);
        const float other = all(q >= 0) && all(q < 8) ? told[q.x + q.y * 8] : -1.0;
        found = found || other >= 0.0 && abs(other - mine) > 0.1 * max(other, mine) + 0.002;
    }
    return found;
}

void nothing(int2 at) { asked.Store(uint2(at), float4(0, 0, 0, 2)); }
float answer(int2 at, int2 size, float3 positionWS, float3 n)
{
    const MEProbeSample s = meBasePlace(meNoBaseLight(), positionWS, n).probes;
    const float2 facing = meOctEncode(n);
    const float bright = meFrame.exposure.x;
    asked.Store(uint2(at), float4(s.l0 * bright, 1.0 - s.weight));
    asked.Store(uint2(at + int2(size.x, 0)), float4(s.l1x * bright, facing.x));
    asked.Store(uint2(at + int2(0, size.y)), float4(s.l1y * bright, facing.y));
    asked.Store(uint2(at + size), float4(s.l1z * bright, meProbeScreenPlane(positionWS, n)));
    return meLuminance(s.l0) * bright;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csProbeScreen(uint3 id : SV_DispatchThreadID, uint3 inGroup : SV_GroupThreadID)
{
    const int2 size = meProbeScreenSize(), at = int2(id.xy), below = int2(0, size.y * 2);
    // The plane of the triangle as the block's own shaders see it (meFacetNormal): from the pixels beside each other in it. Any other
    // would be told something else where stones are rough and probes are hidden.
    const int2 pixel = at * 2, last = int2(meFrame.screen.xy) - 1;
    const float3 corner = placeOf(pixel);
    float3 plane = cross(placeOf(min(pixel + int2(1, 0), last)) - corner, placeOf(min(pixel + int2(0, 1), last)) - corner);
    plane *= rsqrt(max(dot(plane, plane), 1e-30));

    // Which of its pixels ask: the first there is, and the first that lies on another surface than that one
    float3 places[2] = { float3(0, 0, 0), float3(0, 0, 0) }, normals[2] = { float3(0, 0, 1), float3(0, 0, 1) };
    int count = 0;
    float3 lastPlace = 0.0, lastNormal = 0.0;  // the last pixel, where it is on the first one's surface: it asks only if the light changes here
    bool same = false;
    for (int i = 0; i < 4 && count < 2 && all(at < size); ++i)
    {
        const int2 q = min(pixel + int2(i & 1, i >> 1), last);
        const float4 marked = cameraNormals.Load(int3(q, 0));
        if (depthOf(q) <= 0.0 || marked.a < 0.5)  // the sky, or a surface that is not in the prepass
            continue;
        const float3 positionWS = placeOf(q), toEye = meViewDirection(positionWS);
        const float3 bumped = normalize(marked.xyz * 2.0 - 1.0);
        float3 facet = dot(plane, toEye) < 0.0 ? -plane : plane;
        if (dot(facet, bumped) < 0.5)
        {
            facet = facetAlone(q, positionWS, last);
            facet = dot(facet, toEye) < 0.0 ? -facet : facet;
        }
        const float3 n = mePlaceNormal(facet, bumped, toEye);
        if (count == 1 && meProbeScreenMiss(positionWS, n, meWorldToClip(positionWS).w, normals[0], meProbeScreenPlane(places[0], normals[0])) <= 1.0)
        {
            same = i == 3;
            lastPlace = positionWS;
            lastNormal = n;
            continue;
        }
        places[count] = positionWS;
        normals[count] = n;
        ++count;
    }
    const float bright = count > 0 ? answer(at, size, places[0], normals[0]) : -1.0;
    if (count == 0 && all(at < size))
        nothing(at);
    told[inGroup.x + inGroup.y * 8] = bright;
    GroupMemoryBarrierWithGroupSync();
    if (count == 1 && same && changes(int2(inGroup.xy)))
    {
        places[1] = lastPlace;
        normals[1] = lastNormal;
        count = 2;
    }
    if (count > 1)
        answer(at + below, size, places[1], normals[1]);
    else if (all(at < size))
        nothing(at + below);
}
