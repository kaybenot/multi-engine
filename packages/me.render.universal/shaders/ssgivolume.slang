// The light of the surroundings for transparent surfaces while a global illumination method runs (src/ScreenSpaceGI.cpp:
// recordVolume, docs/design/ssgi.md, sections 24 and 32). Screen-space GI, the surface cache and live light all leave their light on
// the opaque surfaces of the screen; glass, smoke and other transparent things are in front of those. These passes spread the
// light of the surfaces over a coarse grid of cells in front of the camera (me_lighting.slang: meGiVolumeSample), which
// transparent surfaces then take like light probes, and the fog (me_lighting.slang: meAirLight).
//
// First the whole picture is summed up in tiles (csSsgiVolumeTiles), then tiles of twice, four and eight times the size are made of
// those (csSsgiVolumeReduce). Nothing is left out: a lantern or a lamp on a dashboard, small and a thousand times brighter than what is
// around it, counts as much as it is large, wherever it is in the picture. (With single places looked up instead, such a thing was
// found by some columns and not by their neighbors: bright patches in the air that jumped with every movement of the camera.)
//
// Then every cell asks all of the picture (csSsgiVolume): small tiles near its column, larger ones farther away. A tile tells two
// things about the air near it: the light its surfaces receive (the GI's harmonics, one hemisphere), and the light they give back
// into the other one (their color in the picture, direct light included). A surface behind which a cell lies hardly counts: a wall
// keeps the light of its two sides apart.
//
// Set 0 is the frame set, set 1 the screen pass layout (ScreenEffects::screenSet): 0 parameters, 9 a linear sampler; of the tiles pass
// 1 = luminance harmonics, 2 = chroma, visibility and view depth, 3 = normals, 4 = this frame's opaque picture (mips), 11 = the
// smallest tiles; of the others 5-8 = the tiles, smallest first, 11 = the grid or the next larger tiles.
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"

struct SsgiVolumeParams
{
    float4 uvToView;  // meScreenViewRay of the (jittered) projection the depth was drawn with
    float4 size;      // x, y = columns, z = the picture's mip a place is read from, w = the solid angle of a small tile in the middle of the picture
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiVolumeParams> vp;
[[vk::binding(1, 1)]] Texture2D<float4> lightMap;
[[vk::binding(2, 1)]] Texture2D<float4> chromaMap;
[[vk::binding(3, 1)]] Texture2D<float4> normalMap;
[[vk::binding(4, 1)]] Texture2D<float4> picture;
[[vk::binding(5, 1)]] Texture3D<float4> tiles0;
[[vk::binding(6, 1)]] Texture3D<float4> tiles1;
[[vk::binding(7, 1)]] Texture3D<float4> tiles2;
[[vk::binding(8, 1)]] Texture3D<float4> tiles3;
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture3D)<float4> outVolume;

// What a tile holds, once for what is near in it and once for what is far (a tile of a lantern and the hill behind it is not something
// halfway between them). Sums of its places are divided by all of them, averages by those of this layer.
struct Tile
{
    float3 position;  // average, view space
    float cover;      // how much of the tile this layer takes up (0..1; the rest is the other one, the sky and what the GI does not know)
    float3 back;      // average light it gives back: its color in the picture
    float open;       // how much of the open sky's light it receives (0..1)
    float3 usual;     // the average of the logarithm of that: a few very bright places hardly change it
    float farthest;   // view depth of the farthest thing in the tile, whatever it is
    float3 l0;        // average light it receives, over all directions, and how it leans to one side (as MEProbeSample: irradiance / pi)
    float3 l1;        // luminance
    float3 normal;    // average (shorter than 1 where they differ)
};
static const uint LAYERS = 2;
static const uint TEXELS = 6;  // of a layer of a tile, one below the other in the depth of its texture (= kVolumeTileTexels in ScreenSpaceGI.cpp)
static const float DARKEST = 1e-6;

Tile emptyTile() { return (Tile)0; }

void addTile(inout Tile sum, Tile t, float weight)
{
    sum.position += t.position * weight;
    sum.cover += weight;
    sum.back += t.back * weight;
    sum.open += t.open * weight;
    sum.usual += t.usual * weight;
    sum.farthest = max(sum.farthest, t.farthest);
    sum.l0 += t.l0 * weight;
    sum.l1 += t.l1 * weight;
    sum.normal += t.normal * weight;
}

void storeTile(uint2 at, uint layer, Tile sum)
{
    const float scale = sum.cover > 0.0 ? 1.0 / sum.cover : 0.0;
    const uint z = layer * TEXELS;
    outVolume.Store(uint3(at, z), float4(sum.position * scale, sum.cover));
    outVolume.Store(uint3(at, z + 1), float4(sum.back * scale, sum.open * scale));
    outVolume.Store(uint3(at, z + 2), float4(sum.usual * scale, sum.farthest));
    outVolume.Store(uint3(at, z + 3), float4(sum.l0 * scale, 0.0));
    outVolume.Store(uint3(at, z + 4), float4(sum.l1 * scale, 0.0));
    outVolume.Store(uint3(at, z + 5), float4(sum.normal * scale, 0.0));
}

Tile loadTile(Texture3D<float4> tiles, uint2 at, uint layer)
{
    Tile t = emptyTile();
    const uint z = layer * TEXELS;
    const float4 position = tiles.Load(int4(at, z, 0)), usual = tiles.Load(int4(at, z + 2, 0));
    t.farthest = usual.a;
    t.cover = position.a;
    if (t.cover <= 0.0)
        return t;
    const float4 back = tiles.Load(int4(at, z + 1, 0));
    t.position = position.xyz;
    t.back = back.rgb;
    t.open = back.a;
    t.usual = usual.rgb;
    t.l0 = tiles.Load(int4(at, z + 3, 0)).rgb;
    t.l1 = tiles.Load(int4(at, z + 4, 0)).xyz;
    t.normal = tiles.Load(int4(at, z + 5, 0)).xyz;
    return t;
}

// How much of a thing at a view depth belongs to the far layer, between the nearest and the farthest thing of the tile. Without a step:
// what moves through a tile must not change sides at once.
float farShare(float depth, float nearest, float farthest)
{
    return saturate(log2(max(depth, 1e-3) / max(nearest, 1e-3)) / max(log2(max(farthest, 1e-3) / max(nearest, 1e-3)), 0.1));
}

// ------------------------------------------------------------------------------ the picture in tiles
static const uint SIDE = 8;    // threads
static const uint STEPS = 2;   // places a thread looks up on each axis: 16 x 16 in a tile
groupshared Tile gParts[SIDE * SIDE][LAYERS];
groupshared uint gNearest, gFarthest, gSeen;  // (bits of positive floats: in their order)

// A place of the picture. False: the sky, or a surface whose GI holds only what moving objects change.
bool lookUp(float2 uv, out Tile o)
{
    o = emptyTile();
    const int3 texel = int3(min(int2(uv * meFrame.ssgi.zw), int2(meFrame.ssgi.zw) - 1), 0);
    const float4 chroma = chromaMap.Load(texel);
    const float depth = chroma.w > 0.0 ? chroma.w : ME_SCREEN_SKY_DEPTH;
    o.farthest = depth;
    if (meScreenIsSky(depth) || meSsgiIsComplete(chroma.z))
        return false;
    const float4 sh = lightMap.Load(texel);
    const float3 normal = meOctDecode(normalMap.Load(texel).xy);
    // (Every cell asks the whole picture: one place whose normal or light is no number would be in all of them, and every pane in the
    // picture would reflect the largest number there is, or nothing)
    if (!all(isfinite(sh)) || !all(isfinite(chroma.xyz)) || !all(isfinite(normal)))
        return false;
    o.normal = normal;
    o.position = meScreenViewPosition(uv, depth, vp.uvToView);
    const float intensity = meFrame.ssgi.y;
    o.l0 = max(meYCoCgToRgb(float3(sh.x, chroma.xy)), 0.0) * (0.282095 * intensity);
    o.l1 = sh.yzw * (0.488603 * 2.0 / 3.0 * intensity);
    o.open = saturate((meLuminance(o.l0) + dot(o.l1, o.normal)) / max(meLuminance(meAmbient(o.normal)) * intensity, 1e-9));
    o.back = min(picture.SampleLevel(linearSampler, uv, vp.size.z).rgb, 60000.0);
    o.usual = log2(max(o.back, DARKEST));
    return true;
}

[shader("compute")]
[numthreads(SIDE, SIDE, 1)]
void csSsgiVolumeTiles(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    if (index == 0)
    {
        gNearest = asuint(ME_SCREEN_SKY_DEPTH);
        gFarthest = 0u;
        gSeen = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    Tile places[STEPS * STEPS];
    bool known[STEPS * STEPS];
    uint i;
    for (i = 0; i < STEPS * STEPS; ++i)
    {
        const uint2 step = thread.xy * STEPS + uint2(i % STEPS, i / STEPS);
        const float2 uv = (float2(group.xy) + (float2(step) + 0.5) / float(SIDE * STEPS)) / vp.size.xy;
        known[i] = lookUp(uv, places[i]);
        InterlockedMax(gSeen, asuint(places[i].farthest));
        if (known[i])
        {
            InterlockedMin(gNearest, asuint(places[i].farthest));
            InterlockedMax(gFarthest, asuint(places[i].farthest));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const float nearest = asfloat(gNearest), farthest = asfloat(gFarthest);
    Tile sums[LAYERS] = { emptyTile(), emptyTile() };
    for (i = 0; i < STEPS * STEPS; ++i)
    {
        if (!known[i])
            continue;
        const float share = farShare(places[i].farthest, nearest, farthest), one = 1.0 / float(SIDE * STEPS * SIDE * STEPS);
        addTile(sums[0], places[i], one * (1.0 - share));
        addTile(sums[1], places[i], one * share);
    }
    gParts[index][0] = sums[0];
    gParts[index][1] = sums[1];
    GroupMemoryBarrierWithGroupSync();
    if (index >= LAYERS)
        return;
    Tile sum = emptyTile();
    for (i = 0; i < SIDE * SIDE; ++i)
    {
        const Tile part = gParts[i][index];
        sum.position += part.position;
        sum.cover += part.cover;
        sum.back += part.back;
        sum.open += part.open;
        sum.usual += part.usual;
        sum.l0 += part.l0;
        sum.l1 += part.l1;
        sum.normal += part.normal;
    }
    sum.farthest = asfloat(gSeen);
    storeTile(group.xy, index, sum);
}

// ------------------------------------------------------------------------------ larger tiles
[shader("compute")]
[numthreads(4, 4, 1)]
void csSsgiVolumeReduce(uint3 id : SV_DispatchThreadID)
{
    uint width, height, depth;
    outVolume.GetDimensions(width, height, depth);
    if (any(id.xy >= uint2(width, height)))
        return;
    Tile parts[4 * LAYERS];
    float nearest = ME_SCREEN_SKY_DEPTH, farthest = 0.0;
    uint i;
    for (i = 0; i < 4 * LAYERS; ++i)
    {
        parts[i] = loadTile(tiles0, id.xy * 2 + uint2(i & 1, (i >> 1) & 1), i >> 2);
        if (parts[i].cover > 0.0)
        {
            nearest = min(nearest, -parts[i].position.z);
            farthest = max(farthest, -parts[i].position.z);
        }
    }
    Tile sums[LAYERS] = { emptyTile(), emptyTile() };
    for (i = 0; i < 4 * LAYERS; ++i)
    {
        const float share = parts[i].cover > 0.0 ? farShare(-parts[i].position.z, nearest, farthest) : 0.0;
        addTile(sums[0], parts[i], 0.25 * parts[i].cover * (1.0 - share));
        addTile(sums[1], parts[i], 0.25 * parts[i].cover * share);
    }
    storeTile(id.xy, 0, sums[0]);
    storeTile(id.xy, 1, sums[1]);
}

// ------------------------------------------------------------------------------ the grid
// What a cell asks about: the picture once, without a gap. Of the largest tiles all but the 2 x 2 around the column; in place of those
// their 16 parts, again without the 2 x 2 around the column, and so on down to the smallest.
static const uint LEVELS = 4;
static const uint TILES = 16;  // of a level (the largest: 15)
static const uint PLACES = TILES * LEVELS * LAYERS;
static const uint THREADS = ME_GI_VOLUME_SLICES;

struct Place
{
    float3 position;  // render space
    float area;       // of its surface (m2); 0: nothing
    float3 normal;
    float open;
    float3 l0;        // what it receives
    float3 l1;
    float3 back;      // what it gives back
    float3 usual;     // (logarithm)
};
groupshared Place gPlaces[PLACES];
groupshared float gDeepest[THREADS];

int2 nearestTiles(uint2 column, uint level, int2 size)  // the first of the 2 x 2 around the column
{
    return clamp(int2(floor((float2(column) + 0.5) / float(1u << level) - 0.5)), 0, size - 2);
}

Place placeOf(uint2 column, uint index)
{
    Place o = (Place)0;
    const uint level = index / (TILES * LAYERS), layer = (index / TILES) % LAYERS, i = index % TILES;
    const int2 size = int2(vp.size.xy) >> level;
    int2 at;
    if (level == LEVELS - 1)
    {
        if (i >= uint(size.x * size.y))
            return o;
        at = int2(i % uint(size.x), i / uint(size.x));
    }
    else
        at = nearestTiles(column, level + 1, size >> 1) * 2 + int2(i & 3, i >> 2);
    if (level > 0)
    {
        const int2 inner = at - nearestTiles(column, level, size);
        if (all(inner >= 0) && all(inner < 2))
            return o;  // (its parts are asked instead)
    }
    Tile t;
    switch (level)
    {
    case 0: t = loadTile(tiles0, at, layer); break;
    case 1: t = loadTile(tiles1, at, layer); break;
    case 2: t = loadTile(tiles2, at, layer); break;
    default: t = loadTile(tiles3, at, layer); break;
    }
    if (t.cover <= 0.0)
        return o;
    const float distance2 = max(dot(t.position, t.position), 1e-4), depth = max(-t.position.z, 1e-2);
    o.position = mul(meInvViewMatrix(), float4(t.position, 1.0)).xyz;
    o.normal = t.normal;
    // the surface behind the pixels: larger the farther it is and the flatter it is looked at (vp.size.w x (depth / distance)^3: a
    // tile's solid angle there)
    const float facing = saturate(-dot(t.normal, mul(meInvViewMatrix(), float4(t.position, 0.0)).xyz) / sqrt(distance2));
    const float slant = depth / sqrt(distance2);
    o.area = t.cover * vp.size.w * float(1u << (2 * level)) * slant * slant * slant * distance2 / max(facing, 0.15);
    o.open = t.open;
    o.l0 = t.l0;
    o.l1 = t.l1;
    o.back = t.back;
    o.usual = t.usual;
    return o;
}

[shader("compute")]
[numthreads(THREADS, 1, 1)]
void csSsgiVolume(uint3 group : SV_GroupID, uint slice : SV_GroupThreadID)
{
    uint i;
    for (i = slice; i < PLACES; i += THREADS)
        gPlaces[i] = placeOf(group.xy, i);
    // the farthest thing in the nine tiles around the column
    gDeepest[slice] = 0.0;
    if (slice < 9)
    {
        const int2 at = clamp(int2(group.xy) + int2(slice % 3, slice / 3) - 1, 0, int2(vp.size.xy) - 1);
        gDeepest[slice] = tiles0.Load(int4(at, 2, 0)).a;
    }
    GroupMemoryBarrierWithGroupSync();

    // The middle of the cell; not behind everything seen around the column: nothing there is ever drawn, but cells are
    // blended, and what stands close to a wall must not get the light from behind it.
    float farthest = 0.0;
    for (i = 0; i < 9; ++i)
        farthest = max(farthest, gDeepest[i]);
    const float depth = min(meGiVolumeDepth(float(slice)), farthest > 0.0 ? farthest : ME_SCREEN_SKY_DEPTH);
    const float3 position = mul(meInvViewMatrix(), float4(meScreenViewPosition((float2(group.xy) + 0.5) / vp.size.xy, depth, vp.uvToView), 1.0)).xyz;

    // What the surfaces near the cell receive, and what usually comes back from them: the nearest ones decide.
    const float close = 0.5 + 0.02 * depth;  // within this distance (m) all places count about the same
    const float reach = 8.0 + 0.25 * depth;  // so far (m) a surface says something about the light at the cell
    float3 l0 = 0.0, l1 = 0.0, usual = 0.0, lean = 0.0;
    float open = 0.0, weights = 0.0, seen = 0.0;
    for (i = 0; i < PLACES; ++i)
    {
        const Place p = gPlaces[i];
        if (p.area <= 0.0)
            continue;
        const float3 to = position - p.position;
        const float distance2 = dot(to, to), distance = sqrt(distance2);
        const float front = saturate(0.5 + dot(to, p.normal) / (0.05 + 0.2 * distance)) + 0.01;
        const float near2 = distance2 + close * close + 0.1 * p.area;
        const float weight = p.area * front / (near2 * near2);
        l0 += p.l0 * weight;
        l1 += p.l1 * weight;
        usual += p.usual * weight;
        lean += p.normal * weight;
        open += p.open * weight;
        weights += weight;
        // how much of what is around the cell this is (steradians, seen from any side)
        const float far = distance / reach;
        seen += p.area / (distance2 + 0.1 * p.area + 0.01) / (1.0 + far * far * far * far);
    }
    if (weights > 0.0)
    {
        const float scale = 1.0 / weights;
        // the other hemisphere: as bright all over as the surfaces near it usually look
        usual = exp2(usual * scale);
        l0 = l0 * scale + 0.5 * usual;
        l1 = l1 * scale - lean * (scale * 0.5 * meLuminance(usual));
        open *= scale;

        // What is brighter than that, a lamp or a patch of sunlight, by the part of the surroundings it takes up.
        const float size2 = 0.01 * depth * depth;  // (a cell is no point)
        for (i = 0; i < PLACES; ++i)
        {
            const Place p = gPlaces[i];
            if (p.area <= 0.0)
                continue;
            const float3 more = max(p.back - usual, 0.0);
            const float3 to = p.position - position;
            const float distance2 = max(dot(to, to), 1e-6);
            const float3 direction = to / sqrt(distance2);
            // (the surfaces of a lamp look to all sides: their average normal is short)
            const float facing = max(-dot(p.normal, direction), 0.0) + 0.25 * saturate(1.0 - length(p.normal));
            const float shown = p.area * facing;
            const float share = shown / (distance2 + size2 + shown / (2.0 * ME_PI)) / (4.0 * ME_PI);
            l0 += more * share;
            l1 += direction * (2.0 * share * meLuminance(more));
        }
    }
    const float known = 1.0 - exp(-seen * seen / (0.2 * 0.2));  // (a lamp post in front of the sky says little about the air around it)

    // How open the air is. Its surfaces tell it only as far as they are around it: a wood in a field takes up little of what the air above
    // it sees, the rest is sky. In the distance the picture shows what is around a cell, and there has to be enough of it (steradians). Near
    // the camera it does not, a room's walls beside the cell are outside it, and few surfaces have to do.
    const float across = depth * abs(vp.uvToView.y);  // half as high as the picture is there (m)
    const float enough = 0.2 + 3.0 * saturate(across / 20.0);
    // (a field under the open sky reads about 0.8 in screen-space GI: that is open; what is dark stays as it is)
    open = lerp(1.0, saturate(open * (1.0 + 0.5 * open)), 1.0 - exp(-seen * seen / (enough * enough)));

    // (All light from one side is the most there can be: what is over that is no light, and a pane would reflect it alone)
    const float side = length(l1), most = 2.0 * meLuminance(l0);
    if (side > most)
        l1 *= most / side;

    const uint3 cell = uint3(group.xy, slice);
    outVolume.Store(cell, float4(min(l0 * known, 60000.0), known));
    outVolume.Store(cell + uint3(0, 0, ME_GI_VOLUME_SLICES), float4(clamp(l1 * known, -60000.0, 60000.0), open * known));
}
