// Makes the pictures of impostors (impostor.slang, render/ImpostorRenderer.cpp) out of what the model's shaders wrote
// (me_gbuffer.slang): psPack the full size, psShrink each smaller copy from the one before.
#include "me_screen.slang"  // meOctDecode
#include "impostor_views.slang"
#include "me_tier.slang"    // ME_LOAD

static const int kTile = 128;  // pixels of one picture (ImpostorRenderer.cpp too)

[[vk::binding(0, 0)]] Sampler2D first;   // psPack: base color and occlusion; psShrink: color and coverage
[[vk::binding(1, 0)]] Sampler2D second;  // normal and smoothness; normal, smoothness, occlusion
[[vk::binding(2, 0)]] Sampler2D third;   // a = something is there; (not read)

struct PackOutput
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
};

[shader("vertex")]
float4 vsPicture(uint vertexId : SV_VulkanVertexID) : SV_Position
{
    return float4(float2((vertexId << 1) & 2, vertexId & 2) * 2.0 - 1.0, 0.0, 1.0);
}

[shader("fragment")]
PackOutput psPack(float4 position : SV_Position)
{
    int2 at = int2(position.xy);
    PackOutput o;
    bool there = abs(ME_LOAD(third, int3(at, 0)).a) >= 0.5;  // (leaves: below 0)
    int2 from = at, tile = at / kTile;
    if (!there)
    {
        // around the plant its nearest color goes on: smaller copies and soft edges mix in no black
        static const int2 kWays[8] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, 1), int2(1, -1), int2(-1, -1)};
        bool found = false;
        for (int step = 1; step <= 16 && !found; step = step < 4 ? step + 1 : step + 4)
            for (int i = 0; i < 8 && !found; ++i)
            {
                int2 p = at + kWays[i] * step;
                if (any(p < tile * kTile) || any(p >= (tile + 1) * kTile))
                    continue;
                if (abs(ME_LOAD(third, int3(p, 0)).a) >= 0.5)
                {
                    from = p;
                    found = true;
                }
            }
        if (!found)
        {
            o.color = float4(0.3, 0.3, 0.2, 0.0);
            o.normal = float4(0.5, 0.5, 0.2, 1.0);
            return o;
        }
    }
    float4 color = ME_LOAD(first, int3(from, 0)), normal = ME_LOAD(second, int3(from, 0));
    o.color = float4(color.rgb, there ? 1.0 : 0.0);
    o.normal = float4(packPictureNormal(meOctDecode(normal.xy), float2(tile)), normal.z, color.a);
    return o;
}

[shader("fragment")]
PackOutput psShrink(float4 position : SV_Position)
{
    int2 at = int2(position.xy) * 2;
    PackOutput o;
    o.color = 0.0;
    o.normal = 0.0;
    float sum = 0.0, there = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        int3 p = int3(at + int2(i & 1, i >> 1), 0);
        float4 c = ME_LOAD(first, p);
        float w = c.a + 0.001;
        o.color += c * w;
        o.normal += ME_LOAD(second, p) * w;
        sum += w;
        there += c.a;
    }
    o.color /= sum;
    o.normal /= sum;
    o.color.a = there * 0.25;
    return o;
}
