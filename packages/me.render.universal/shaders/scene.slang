// The editor's ground grid (Slang -> SPIR-V; the same source can later target Metal / D3D12).
// Compiled by CMake with slangc into build/<Config>/shaders/scene.<entry>.spv.
// Meshes are drawn by material shaders: default.slang and compiled shader graphs (lib/).

#include "me_tier.slang"  // Compat: derivatives as SPIR-V 1.3

struct PushData
{
    float4 c0;         // view-projection matrix, column 0
    float4 c1;
    float4 c2;
    float4 c3;
    float4 cameraPos;  // xyz = camera position, w = grid extent
};

[[vk::push_constant]]
ConstantBuffer<PushData> pc;

float4 toClip(float3 p)
{
    return pc.c0 * p.x + pc.c1 * p.y + pc.c2 * p.z + pc.c3;
}

// ---------------------------------------------------------------- infinite ground grid

struct GridVaryings
{
    float4 position : SV_Position;
    float3 world;
};

static const float2 kGridQuad[6] = {
    float2(-1, -1), float2(1, -1), float2(1, 1),
    float2(-1, -1), float2(1, 1), float2(-1, 1),
};

[shader("vertex")]
GridVaryings gridVS(uint vertexId : SV_VulkanVertexID)
{
    float extent = pc.cameraPos.w;
    float2 q = kGridQuad[vertexId];
    float3 world = float3(pc.cameraPos.x + q.x * extent, 0.0, pc.cameraPos.z + q.y * extent);
    GridVaryings output;
    output.position = toClip(world);
    output.world = world;
    return output;
}

float gridLine(float2 coord, float cell)
{
    float2 g = coord / cell;
    float2 width = fwidth(g);
    float2 a = abs(frac(g - 0.5) - 0.5) / max(width, float2(1e-5, 1e-5));
    return 1.0 - min(min(a.x, a.y), 1.0);
}

[shader("fragment")]
float4 gridPS(GridVaryings input) : SV_Target
{
    float2 xz = input.world.xz;
    float minor = gridLine(xz, 1.0) * 0.25;
    float major = gridLine(xz, 10.0) * 0.6;
    float alpha = max(minor, major);
    float3 color = float3(0.55, 0.57, 0.6);

    // Axes: X red, Z blue.
    float2 axisWidth = fwidth(xz) * 1.5;
    if (abs(input.world.z) < axisWidth.y) { color = float3(0.85, 0.25, 0.25); alpha = 0.9; }
    if (abs(input.world.x) < axisWidth.x) { color = float3(0.25, 0.45, 0.9); alpha = 0.9; }

    float distanceToCamera = length(input.world - pc.cameraPos.xyz);
    alpha *= saturate(1.0 - distanceToCamera / pc.cameraPos.w);
    if (alpha < 0.01) discard;
    return float4(pow(color, 2.2), alpha);  // the camera color is linear
}
