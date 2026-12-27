// The automatic focus of the depth of field (src/DepthOfField.cpp, docs/design/depth-of-field.md): how far away things are at
// points around the middle of the picture, for the CPU, which takes the nearest thing that covers a third of them and moves the focus there. On
// PostProcess's descriptor layout.
#include "me_tier.slang"
#include "me_dof.slang"

[[vk::binding(0, 0)]] ConstantBuffer<DofParams> dof;
[[vk::binding(1, 0)]] Sampler2D depths;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> distances;

static const uint ME_DOF_FOCUS_POINTS = 32;  // must match kFocusPoints in src/DepthOfField.cpp

[shader("compute")]
[numthreads(32, 1, 1)]
void csDofFocus(uint3 id : SV_DispatchThreadID)
{
    // evenly over a disc, its radius a twentieth of the picture's height
    float r = sqrt((float(id.x) + 0.5) / float(ME_DOF_FOCUS_POINTS)) * 0.05, a = float(id.x) * 2.39996323;
    float2 uv = 0.5 + float2(cos(a) * dof.output.y * dof.output.z, sin(a)) * r;
    float raw = ME_LOAD(depths, int3(int2(uv * dof.depthSize.xy), 0)).r;
    distances[id.x] = asuint(meDofDistance(dof, raw, uv));
}
