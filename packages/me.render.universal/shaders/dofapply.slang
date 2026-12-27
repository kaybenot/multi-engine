// The picture with its depth of field (src/DepthOfField.cpp, docs/design/depth-of-field.md): the sharp one, over it what
// is blurred behind the focus, over that what is blurred in front of it. On PostProcess's descriptor layout.
#include "me_tier.slang"
#include "me_dof.slang"

[[vk::binding(0, 0)]] ConstantBuffer<DofParams> dof;
[[vk::binding(1, 0)]] Sampler2D depths;
[[vk::binding(2, 0)]] Sampler2D front;
[[vk::binding(3, 0)]] Sampler2D picture;
[[vk::binding(4, 0)]] Sampler2D behind;

struct Varyings
{
    float4 position : SV_Position;
    float2 uv;
};

// The blur radius of a texel of the depth buffer, see meDofRadius().
float radiusAt(int2 texel, float2 uv)
{
    return meDofRadius(dof, ME_LOAD(depths, int3(clamp(texel, int2(0, 0), int2(dof.depthSize.xy) - 1), 0)).r, uv);
}

// The four texels around a point of the layer behind the focus, for a pixel that shows something of this radius: only those
// of the same thing. rgb = the color (compressed), a = 0 where there is none. A radius up to ME_DOF_SHARP takes them all.
float4 behindAt(float2 uv, float radius)
{
    float2 at = uv * dof.size.xy - 0.5;
    int2 corner = int2(floor(at));
    float2 f = at - float2(corner);
    float4 same = 0;
    for (int i = 0; i < 4; ++i)
    {
        int2 o = int2(i & 1, i >> 1);
        float4 t = ME_LOAD(behind, int3(clamp(corner + o, int2(0, 0), int2(dof.size.xy) - 1), 0));
        if (t.a > 0.0 && (radius <= ME_DOF_SHARP || !meDofApart(min(t.a, radius), max(t.a, radius))))
            same += float4(t.rgb, 1.0) * ((o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y));
    }
    return same.a > 0.001 ? float4(same.rgb / same.a, same.a) : float4(0, 0, 0, 0);
}

float3 pictureAt(int2 p) { return max(ME_LOAD(picture, int3(clamp(p, int2(0, 0), int2(dof.output.xy) - 1), 0)).rgb, 0.0); }

// Something seen sharp as c, blurred as far as its radius says.
float3 blurredBy(float3 c, float4 far, float share)
{
    float limit = dof.depthSize.z;  // (mixed as compressed colors: half of a glint would still be one)
    return far.a > 0.0 ? meDofRelease(lerp(meDofHold(c, limit), far.rgb, share * saturate(far.a * 4.0)), limit) : c;
}

// How far a color is from the nearest one between two others, squared, over how far those are apart.
float offBetween(float3 c, float3 a, float3 b)
{
    float3 between = b - a;
    float apart = max(dot(between, between), 1.0e-6);
    float3 off = c - a - between * saturate(dot(c - a, between) / apart);
    return dot(off, off) / apart;
}

static const int2 ME_DOF_AROUND[5] = { int2(0, 0), int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };

[shader("fragment")]
float4 psDepthOfField(Varyings v) : SV_Target
{
    int2 pixel = int2(v.position.xy);
    float4 sharp = ME_LOAD(picture, int3(pixel, 0));
    float2 uv = v.position.xy * dof.output.zw;
    float4 near = front.SampleLevel(uv, 0);
    if (near.a <= 0.0 && behind.SampleLevel(uv, 0).a <= 0.0)
        return sharp;
    // The pixel and those around it: which shows the nearest thing, which the furthest.
    int2 texel = int2(uv * dof.depthSize.xy);
    float radius[5];
    int nearest = 0, furthest = 0;
    for (int i = 0; i < 5; ++i)
    {
        radius[i] = radiusAt(texel + ME_DOF_AROUND[i], uv);
        nearest = radius[i] < radius[nearest] ? i : nearest;
        furthest = radius[i] > radius[furthest] ? i : furthest;
    }
    float3 c = max(sharp.rgb, 0.0);
    float inFront = meDofShare(-radius[nearest]);  // (beside something blurred in front of the focus: blurred with it)
    if (inFront > 0.0 || !meDofApart(max(radius[nearest], 0.0), radius[furthest]))
        c = blurredBy(c, behindAt(uv, radius[0]), max(meDofShare(radius[0]), inFront));
    else
    {
        // The edge of something nearer (a leaf) before something further and more blurred (a wall). The picture has it
        // smooth, the depth buffer has steps and moves a little from frame to frame (TAA). So the picture says how much of
        // the pixel is the leaf: where its color is between those of the pixels to both sides. Leaf and wall are blurred
        // apart and put together again by that.
        bool onLeaf = !meDofApart(max(radius[nearest], 0.0), radius[0]);
        int other = onLeaf ? furthest : nearest, opposite = other == 0 ? 0 : ((other - 1) ^ 1) + 1;
        int beside = max(int(ceil(dof.output.x / dof.depthSize.x - 0.01)), 1);  // (more than a pixel with an upscaler)
        int2 towards = ME_DOF_AROUND[other] * beside;
        float leafRadius = radius[nearest], wallRadius = onLeaf ? radius[furthest] : radius[0];
        float4 farWall = behindAt(uv, wallRadius);
        bool within = !meDofApart(max(min(radius[opposite], radius[0]), 0.0), max(radius[opposite], radius[0]));  // the same thing on the other side
        float3 wall, leaf;
        if (onLeaf)
        {
            leaf = within ? pictureAt(pixel - towards) : c;
            // (two pixels away the wall may be another color, a joint between bricks; one away it may still be part leaf)
            float3 close = pictureAt(pixel + towards);
            wall = pictureAt(pixel + 2 * towards);
            wall = offBetween(c, close, leaf) < offBetween(c, wall, leaf) ? close : wall;
        }
        else
        {
            wall = within || farWall.a <= 0.0 ? pictureAt(pixel - towards) : meDofRelease(farWall.rgb, dof.depthSize.z);
            leaf = pictureAt(pixel + towards);
            float3 nearer = beside > 1 ? pictureAt(pixel + ME_DOF_AROUND[other]) : leaf;  // (it may be thinner than that)
            leaf = dot(nearer - wall, nearer - wall) > dot(leaf - wall, leaf - wall) ? nearer : leaf;
        }
        // (a twig is thinner than the depth buffer moves: a pixel with the wall's depth may show more of it than the one beside)
        // (only on the line from the wall to the leaf: a dark joint of the wall itself is not a twig)
        float3 aside = c - wall - (leaf - wall) * (dot(c - wall, leaf - wall) / max(dot(leaf - wall, leaf - wall), 1.0e-6));
        if (dot(c - wall, leaf - wall) > dot(leaf - wall, leaf - wall) && dot(aside, aside) * 16.0 < dot(leaf - wall, leaf - wall))
            leaf = c;
        float3 between = leaf - wall;
        float apart = max(dot(between, between), 1.0e-6), part = saturate(dot(c - wall, between) / apart);
        // A color that is not between them (a stripe of the leaf's own texture) says nothing: the depth buffer decides.
        float3 off = c - wall - between * part;
        part = lerp(part, onLeaf ? 1.0 : 0.0, saturate(dot(off, off) / apart * 16.0));
        if (onLeaf && beside == 1)
            part = max(part, 0.3);
        if (onLeaf)  // (its own color, not that of the pixel beside it)
            leaf = part > 0.01 ? max(c - (1.0 - part) * wall, 0.0) / part : c;
        leaf = blurredBy(leaf, leafRadius > ME_DOF_SHARP ? behindAt(uv, leafRadius) : float4(0, 0, 0, 0), meDofShare(leafRadius));
        c = lerp(blurredBy(wall, farWall, meDofShare(wallRadius)), leaf, part);
    }
    if (near.a > 0.0)
        c = lerp(c, meDofRelease(near.rgb / near.a, dof.depthSize.z), near.a);
    return float4(c, sharp.a);
}
