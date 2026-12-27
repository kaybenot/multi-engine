// The light of the surroundings for transparent surfaces while a global illumination method runs (src/ScreenSpaceGI.cpp:
// recordVolume, docs/design/ssgi.md, section 24). Screen-space GI, the surface cache and live light all leave their light on
// the opaque surfaces of the screen; glass, smoke and other transparent things are in front of those. This pass spreads the
// light of the surfaces over a coarse grid of cells in front of the camera (me_lighting.slang: meGiVolumeSample), which
// transparent surfaces then take like light probes, and the fog (me_lighting.slang: meAirLight).
//
// One group per column of cells: each of its threads looks up one place of the screen around the column, then works out one
// cell. A place tells two things about the air near it: the light its surface receives (the GI's harmonics, one hemisphere),
// and the light the surface gives back into the other one (its color in the picture). A cell averages the places by how near
// they are and whether it lies in front of their surface: a wall keeps the light of its two sides apart.
//
// Set 0 is the frame set, set 1 the screen pass layout (ScreenEffects::screenSet): 0 parameters, 1 = luminance harmonics, 2 =
// chroma, visibility and view depth, 3 = normals, 4 = this frame's opaque picture (mips), 9 a linear sampler, 11 = the grid.
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"

struct SsgiVolumeParams
{
    float4 uvToView;  // meScreenViewRay of the (jittered) projection the depth was drawn with
    float4 size;      // x, y = columns, z = the picture's mip a place is read from
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiVolumeParams> vp;
[[vk::binding(1, 1)]] Texture2D<float4> lightMap;
[[vk::binding(2, 1)]] Texture2D<float4> chromaMap;
[[vk::binding(3, 1)]] Texture2D<float4> normalMap;
[[vk::binding(4, 1)]] Texture2D<float4> picture;
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture3D)<float4> outVolume;

static const uint PLACES = ME_GI_VOLUME_SLICES;  // (one per thread)
static const uint NEAR_PLACES = 8;               // the first ones are within about a cell of the column's middle

struct Place
{
    float3 position;  // render space
    float known;      // 0: the sky, off the screen, or a surface whose GI holds only what moving objects change
    float3 normal;
    float depth;      // view depth; the sky's is far
    float3 l0;        // the average over all directions, and how it leans to one side (as MEProbeSample: irradiance / pi)
    float3 l1;        // luminance
    float open;       // how much of the open sky's light its surface receives (0..1)
};
groupshared Place gPlaces[PLACES];

Place lookUp(uint2 column, uint i)
{
    Place o;
    o.position = o.normal = o.l0 = o.l1 = 0.0;
    o.known = 0.0;
    o.depth = 0.0;
    o.open = 0.0;
    // a spiral, denser in the middle, out to half the picture's height
    const float along = (float(i) + 0.5) / float(PLACES);
    const float angle = 2.399963 * float(i);
    const float radius = 0.5 * along * sqrt(along);
    const float2 uv = (float2(column) + 0.5) / vp.size.xy + float2(cos(angle) * meFrame.screen.y / meFrame.screen.x, sin(angle)) * radius;
    if (any(uv < 0.0) || any(uv >= 1.0))
        return o;
    const int3 texel = int3(int2(uv * meFrame.ssgi.zw), 0);
    const float4 chroma = chromaMap.Load(texel);
    o.depth = chroma.w > 0.0 ? chroma.w : ME_SCREEN_SKY_DEPTH;
    if (meScreenIsSky(o.depth) || meSsgiIsComplete(chroma.z))
        return o;
    const float4 sh = lightMap.Load(texel);
    o.normal = meOctDecode(normalMap.Load(texel).xy);
    o.position = mul(meInvViewMatrix(), float4(meScreenViewPosition(uv, o.depth, vp.uvToView), 1.0)).xyz;
    o.known = 1.0;
    const float intensity = meFrame.ssgi.y;
    o.l0 = max(meYCoCgToRgb(float3(sh.x, chroma.xy)), 0.0) * (0.282095 * intensity);
    o.l1 = sh.yzw * (0.488603 * 2.0 / 3.0 * intensity);
    o.open = saturate((meLuminance(o.l0) + dot(o.l1, o.normal)) / max(meLuminance(meAmbient(o.normal)) * intensity, 1e-9));
    // the other hemisphere: as bright all over as the surface looks from here
    const float3 back = min(picture.SampleLevel(linearSampler, uv, vp.size.z).rgb, 60000.0) * 0.5;
    o.l0 += back;
    o.l1 -= o.normal * meLuminance(back);
    return o;
}

[shader("compute")]
[numthreads(PLACES, 1, 1)]
void csSsgiVolume(uint3 group : SV_GroupID, uint slice : SV_GroupThreadID)
{
    gPlaces[slice] = lookUp(group.xy, slice);
    GroupMemoryBarrierWithGroupSync();

    // The middle of the cell; not behind everything seen around the column: nothing there is ever drawn, but cells are
    // blended, and what stands close to a wall must not get the light from behind it.
    float farthest = 0.0;
    for (uint n = 0; n < NEAR_PLACES; ++n)
        farthest = max(farthest, gPlaces[n].depth);
    const float depth = min(meGiVolumeDepth(float(slice)), farthest > 0.0 ? farthest : ME_SCREEN_SKY_DEPTH);
    const float3 position = mul(meInvViewMatrix(), float4(meScreenViewPosition((float2(group.xy) + 0.5) / vp.size.xy, depth, vp.uvToView), 1.0)).xyz;

    const float close = 0.5 + 0.02 * depth;  // within this distance (m) all places count about the same
    const float reach = 8.0 + 0.25 * depth;  // so far (m) a surface says something about the light at the cell
    float3 l0 = 0.0, l1 = 0.0;
    float open = 0.0, weights = 0.0, unknown = 1.0;
    for (uint i = 0; i < PLACES; ++i)
    {
        const Place p = gPlaces[i];
        if (p.known <= 0.0)
            continue;
        const float3 to = position - p.position;
        const float distance2 = dot(to, to), distance = sqrt(distance2);
        const float front = saturate(0.5 + dot(to, p.normal) / (0.05 + 0.2 * distance));
        const float weight = (front + 0.01) / (distance2 + close * close);
        l0 += p.l0 * weight;
        l1 += p.l1 * weight;
        open += p.open * weight;
        weights += weight;
        const float far = distance / reach;
        unknown *= 1.0 - 1.0 / (1.0 + far * far * far * far);
    }
    const float known = weights > 0.0 ? 1.0 - unknown : 0.0;
    const float scale = weights > 0.0 ? known / weights : 0.0;  // (times how much is known: cells blend right)
    const uint3 cell = uint3(group.xy, slice);
    outVolume.Store(cell, float4(min(l0 * scale, 60000.0), known));
    outVolume.Store(cell + uint3(0, 0, ME_GI_VOLUME_SLICES), float4(clamp(l1 * scale, -60000.0, 60000.0), open * scale));
}
