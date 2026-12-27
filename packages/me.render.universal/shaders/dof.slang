// Depth of field at half resolution (src/DepthOfField.cpp, docs/design/depth-of-field.md), on the screen pass layout of
// ScreenEffects. dofapply.slang puts the picture together.
//   csDofPrepare       the picture at 1/2, 1/4 and 1/8 with the blur radius in alpha, and per tile the largest radius in
//                      front of and behind the focus. Never mixes what is in front of, in and behind the focus
//   csDofSpread        the tiles again: what is blurred in front reaches over its neighbors
//   csDofBokeh         gathers what blurs over each pixel: a layer in front of the focus and one behind it. An even disc
//   csDofGaussian      the same over a wider disc with a soft fall-off
#include "me_tier.slang"
#include "me_dof.slang"

[[vk::binding(0, 0)]] ConstantBuffer<DofParams> dof;
[[vk::binding(1, 0)]] Texture2D<float4> picture;   // the camera's HDR image | the tiles
[[vk::binding(2, 0)]] Texture2D<float4> depths;    // the depth buffer
[[vk::binding(3, 0)]] Texture2D<float4> half0;     // rgb = color, a = blur radius
[[vk::binding(4, 0)]] Texture2D<float4> half1;
[[vk::binding(5, 0)]] Texture2D<float4> half2;
[[vk::binding(9, 0)]] SamplerState linearClamp;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out0;
[[vk::binding(12, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out1;
[[vk::binding(13, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out2;
[[vk::binding(14, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> out3;

groupshared float4 gsTexel[8][8];

// In front of the focus (0), in it (1) or behind it (2).
uint layerOf(float radius) { return radius < -ME_DOF_SHARP ? 0 : radius > ME_DOF_SHARP ? 2 : 1; }

// Four texels as one, of the layer most of them are in (behind the focus, in it, in front of it): a mixture would be a
// radius nothing in the picture has, and color of one layer in the blur of another.
float4 combine(float4 t[4])
{
    float3 count = 0;  // in front, in focus, behind
    uint layer[4];
    for (int i = 0; i < 4; ++i)
    {
        layer[i] = layerOf(t[i].a);
        count[layer[i]] += 1.0;
    }
    uint most = count.x >= max(count.y, count.z) ? 0 : count.y >= count.z ? 1 : 2;
    // behind the focus also of things far apart only the one with more of the texels
    float nearest = 1.0e6, furthest = 0;
    for (int n = 0; n < 4; ++n)
        if (layer[n] == 2)
        {
            nearest = min(nearest, t[n].a);
            furthest = max(furthest, t[n].a);
        }
    bool split = most == 2 && meDofApart(nearest, furthest);
    float middle = 0.5 * (nearest + furthest), beyond = 0;
    for (int j = 0; j < 4; ++j)
        beyond += layer[j] == 2 && t[j].a > middle ? 1.0 : 0.0;
    bool far = beyond * 2.0 >= count.z;
    float4 sum = 0;
    float weights = 0;
    for (int k = 0; k < 4; ++k)
    {
        if (layer[k] != most || (split && (t[k].a > middle) != far))
            continue;
        sum += t[k];
        weights += 1.0;
    }
    sum /= weights;
    // (a blurred leaf and the wall in one: spread as far as the leaf, not as the wall, or the leaf would glow)
    if (most == 2 && !split && meDofUneven(nearest, furthest))
        sum.a = nearest;
    return sum;
}

float radiusAt(int2 p, int2 last)
{
    float2 uv = (float2(clamp(p, int2(0, 0), last)) + 0.5) * dof.output.zw;
    return meDofRadius(dof, depths.Load(int3(int2(uv * dof.depthSize.xy), 0)).r, uv);
}

float3 heldAt(int2 p, int2 last)
{
    float3 c = picture.Load(int3(clamp(p, int2(0, 0), last), 0)).rgb;
    return meDofHold(any(isnan(c)) ? float3(0, 0, 0) : clamp(c, 0.0, 60000.0), dof.depthSize.z);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDofPrepare(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    uint2 id = group.xy * 8 + thread.xy;
    int2 last = int2(dof.output.xy) - 1;
    float4 t[4];
    // The picture has smooth edges, the depth buffer has not: a pixel behind the focus beside something nearer has some of
    // that thing's color, and would spread it as a glow around it (a leaf in the sun). It takes the color of the pixel on
    // its other side. (as far as a texel of the depth buffer reaches: with an upscaler that is more than a pixel)
    int beside = max(int(ceil(dof.output.x / dof.depthSize.x - 0.01)), 1);
    for (int i = 0; i < 4; ++i)
    {
        int2 p = min(int2(id) * 2 + ME_SCREEN_TAP[i], last);
        float radius = radiusAt(p, last);
        int2 away = 0;
        if (radius > ME_DOF_SHARP)
        {
            float4 around = float4(radiusAt(p - int2(beside, 0), last), radiusAt(p + int2(beside, 0), last),
                                   radiusAt(p - int2(0, beside), last), radiusAt(p + int2(0, beside), last));
            bool4 clear = around > max(ME_DOF_SHARP, (radius - 0.25) / 1.5);  // (not: something nearer, see meDofApart())
            away = int2(int(clear.y) - int(clear.x), int(clear.w) - int(clear.z)) * beside;
        }
        t[i] = float4(heldAt(p + away, last), radius);
    }
    float4 m = combine(t);
    if (all(id < uint2(dof.size.xy)))
        out0.Store(id, m);
    gsTexel[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread == 0))
    {
        float2 tile = 0;
        uint layers = 0;
        float nearest = 1.0e4;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
            {
                tile = max(tile, float2(-gsTexel[y][x].a, gsTexel[y][x].a));
                layers |= 1u << layerOf(gsTexel[y][x].a);
                if (gsTexel[y][x].a > ME_DOF_SHARP)
                    nearest = min(nearest, gsTexel[y][x].a);
            }
        out3.Store(group.xy, float4(tile, float(layers), nearest));
    }
    float4 m1 = 0;
    if (all(thread.xy < 4))
    {
        uint2 s = thread.xy * 2;
        float4 q[4] = { gsTexel[s.y][s.x], gsTexel[s.y][s.x + 1], gsTexel[s.y + 1][s.x], gsTexel[s.y + 1][s.x + 1] };
        m1 = combine(q);
        uint2 p = group.xy * 4 + thread.xy;
        if (all(p < (uint2(dof.size.xy) + 1) / 2))
            out1.Store(p, m1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread.xy < 4))
        gsTexel[thread.y][thread.x] = m1;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread.xy < 2))
    {
        uint2 s = thread.xy * 2;
        float4 q[4] = { gsTexel[s.y][s.x], gsTexel[s.y][s.x + 1], gsTexel[s.y + 1][s.x], gsTexel[s.y + 1][s.x + 1] };
        uint2 p = group.xy * 2 + thread.xy;
        if (all(p < (uint2(dof.size.xy) + 3) / 4))
            out2.Store(p, combine(q));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDofSpread(uint3 id : SV_DispatchThreadID)
{
    int2 tiles = int2(ceil(dof.size.xy / ME_DOF_TILE));
    if (any(int2(id.xy) >= tiles))
        return;
    int reach = max(int(ceil(dof.lens.w / ME_DOF_TILE)), 1);
    float2 most = 0;
    uint layers = 0;
    float nearest = 1.0e4, furthest = 0;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x)
        {
            int2 p = int2(id.xy) + int2(x, y);
            if (any(p < 0) || any(p >= tiles))
                continue;
            float4 tile = picture.Load(int3(p, 0));
            layers |= uint(tile.z);
            nearest = min(nearest, tile.w);
            furthest = max(furthest, tile.y);
            float2 between = max(float2(abs(int2(x, y))) - 1.0, 0.0) * ME_DOF_TILE;  // texels from this tile to that one
            if (tile.x + 1.0 > length(between))
                most.x = max(most.x, tile.x);
            if (max(abs(x), abs(y)) <= 1)
                most.y = max(most.y, tile.y);
        }
    out0.Store(id.xy, float4(most, layers == 1 || layers == 2 || (layers == 4 && !meDofUneven(nearest, furthest)) ? 0.0 : 1.0, 0));
}

// ------------------------------------------------------------------------------ the gather
// What is at a place of an image: one color as the filter makes it, or the four texels around it, each with its share. Between
// texels of two layers the filter would make up a point of neither: a blurred one with the color of the sharp leaf beside it.
struct Seen
{
    int count;
    float4 texel[4];
    float share[4];
};

// mixed: there are texels of several layers near this tile
Seen seenIn(Texture2D<float4> image, float2 uv, float2 size, bool mixed)
{
    Seen s;
    s.count = 1;
    s.share = { 1.0, 1.0, 1.0, 1.0 };
    if (mixed)
    {
        float4 a = image.GatherAlpha(linearClamp, uv);
        float smallest = min(min(a.x, a.y), min(a.z, a.w)), largest = max(max(a.x, a.y), max(a.z, a.w));
        if (layerOf(smallest) != layerOf(largest) || (smallest > 0.0 && meDofUneven(smallest, largest)))
        {
            float2 at = uv * size - 0.5;
            int2 corner = int2(floor(at));
            float2 f = at - float2(corner);
            s.count = 4;
            for (int i = 0; i < 4; ++i)
            {
                int2 o = int2(i & 1, i >> 1);
                s.texel[i] = image.Load(int3(clamp(corner + o, int2(0, 0), int2(size) - 1), 0));
                s.share[i] = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
            }
            return s;
        }
    }
    s.texel[0] = image.SampleLevel(linearClamp, uv, 0);
    return s;
}

Seen fetch(float2 uv, int level, bool mixed)
{
    if (level == 0)
        return seenIn(half0, uv, dof.size.xy, mixed);
    if (level == 1)
        return seenIn(half1, uv, floor((dof.size.xy + 1.0) * 0.5), mixed);
    return seenIn(half2, uv, floor((dof.size.xy + 3.0) * 0.25), mixed);
}

// Samples on rings around a pixel, each standing for as much of the disc as every other, from the image whose texels are
// about as big as that.
struct Rings
{
    int count;
    int level;
    float spacing;
    float part;    // of the disc's area a sample stands for, x its area / pi
    float margin;  // over which the edge of a disc fades: as wide as the samples are apart
};

Rings ringsFor(float reach, int most, float width)
{
    Rings r;
    reach += 0.5;
    r.count = clamp(int(ceil(reach / width)), 1, most);
    r.spacing = reach / (float(r.count) + 0.5);
    r.level = r.spacing < 1.7 ? 0 : r.spacing < 3.5 ? 1 : 2;
    r.part = r.spacing * r.spacing * 0.25;
    r.margin = max(r.spacing, 1.0);
    return r;
}

float2 onRing(Rings r, int ring, int i)
{
    float a = (float(i) + 0.5 * float(ring & 1)) * (6.2831853 / float(max(ring * 8, 1)));
    return float2(cos(a), sin(a)) * (float(ring) * r.spacing);
}

// A point is spread over its disc: how much of its light arrives at a distance from it (x pi, for an area of 1).
float spreadOf(float disc, float radius, float distance, float margin, bool soft)
{
    float area = max(radius * radius, 0.5);
    if (!soft)
        return saturate((disc - distance) / margin + 0.5) / area;
    float d = distance / max(disc, 0.7), fall = saturate(1.0 - d * d);
    return fall * fall * 3.0 / area;
}

void gather(uint2 id, int most, float width, bool soft)
{
    if (any(id >= uint2(dof.size.xy)))
        return;
    float3 tile = picture.Load(int3(id / uint(ME_DOF_TILE), 0)).xyz;
    bool mixed = tile.z > 0.0;
    float2 uv = (float2(id) + 0.5) * dof.size.zw;
    float4 self = half0.Load(int3(id, 0));
    float own = self.a;
    // front: rgb x a, as dofapply blends it. back: a = the radius of what is in it. a = 0: nothing to show
    float4 front = 0, back = 0;
    float radii = 0;
    // Behind the focus: as far as the pixel's own blur (it hides what lies further back and is blurred more). Next to such
    // things only the nearest of them, for the pixels of the picture that share this texel with them.
    if (tile.y > ME_DOF_SHARP && own >= -ME_DOF_SHARP)
    {
        bool blurred = own > ME_DOF_SHARP;
        Rings r = ringsFor(blurred ? own : min(tile.y, 2.0), most, width);
        for (int ring = 0; ring <= r.count; ++ring)
            for (int i = 0; i < max(ring * 8, 1); ++i)
            {
                Seen seen = fetch(uv + onRing(r, ring, i) * dof.size.zw, r.level, mixed);
                for (int k = 0; k < seen.count; ++k)
                {
                    float4 s = seen.texel[k];
                    if (ring == 0 && blurred && mixed && meDofApart(s.a, own))
                        s = self;  // (the larger texel over the pixel is of a leaf beside it)
                    if (s.a <= ME_DOF_SHARP)
                        continue;
                    // (something nearer keeps to its disc, without the soft edge around it)
                    float distance = float(ring) * r.spacing + (blurred && meDofApart(s.a, own) ? 0.5 * r.margin : 0.0);
                    // (through a blurred leaf the wall behind it is seen, as much as the leaf leaves free)
                    float w = spreadOf(blurred ? min(s.a, own) : s.a, blurred && !meDofApart(own, s.a) ? min(s.a, own) : s.a, distance, r.margin, soft) * seen.share[k];
                    back += float4(s.rgb, 1.0) * w;
                    radii += s.a * w;
                }
            }
        back = back.a > 0.0 ? float4(back.rgb / back.a, blurred ? own : max(radii / back.a, ME_DOF_SHARP)) : float4(0, 0, 0, 0);
    }
    // In front of it: everything whose disc reaches here, and how much of the pixel that covers. What such a thing hides is
    // not in the picture: the mean of what is around it instead.
    if (tile.x > ME_DOF_SHARP)
    {
        float4 hidden = 0;
        Rings r = ringsFor(tile.x, most, width);
        for (int ring = 0; ring <= r.count; ++ring)
            for (int i = 0; i < max(ring * 8, 1); ++i)
            {
                Seen seen = fetch(uv + onRing(r, ring, i) * dof.size.zw, r.level, mixed);
                for (int k = 0; k < seen.count; ++k)
                {
                    float4 s = seen.texel[k];
                    if (s.a < -ME_DOF_SHARP)
                        front += float4(s.rgb, 1.0) * (spreadOf(-s.a, s.a, float(ring) * r.spacing, r.margin, soft) * r.part * meDofShare(-s.a) * seen.share[k]);
                    else
                        hidden += float4(s.rgb, 1.0) * (seen.share[k] / (1.0 + max(s.r, max(s.g, s.b))));
                }
            }
        if (front.a > 1.0)
            front /= front.a;
        if (own < -ME_DOF_SHARP)
            back = hidden.a > 0.0 ? hidden / hidden.a : front.a > 0.0 ? front / front.a : float4(0, 0, 0, 0);
    }
    out0.Store(id, front);
    out1.Store(id, back);
}

[shader("compute")]
[numthreads(8, 8, 1)]
[require(spirv, spvImageGatherExtended)]  // (what slangc wants to be told about GatherAlpha; the SPIR-V needs nothing beyond Shader)
[require(wgsl)]
void csDofBokeh(uint3 id : SV_DispatchThreadID) { gather(id.xy, 4, 2.0, false); }

[shader("compute")]
[numthreads(8, 8, 1)]
[require(spirv, spvImageGatherExtended)]
[require(wgsl)]
void csDofGaussian(uint3 id : SV_DispatchThreadID) { gather(id.xy, 5, 2.0, true); }
