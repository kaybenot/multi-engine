// The editor's ground grid (Slang -> SPIR-V; the same source can later target Metal / D3D12).
// Compiled by CMake with slangc into build/<Config>/shaders/scene.<entry>.spv.
// Meshes are drawn by material shaders: default.slang and compiled shader graphs (lib/).

#include "me_tier.slang"  // Compat: derivatives as SPIR-V 1.3
#include "me_depth.slang"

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

// Lines of a grid with cells of `cell` meters, faded out where a cell gets only a few pixels wide (far away,
// or seen almost along the plane): there the lines would only make moire.
float gridLine(float2 coord, float cell)
{
    float2 g = coord / cell;
    float2 width = fwidth(g);  // cells per pixel along x and z
    float2 a = abs(frac(g - 0.5) - 0.5) / max(width, float2(1e-5, 1e-5));
    float line = 1.0 - min(min(a.x, a.y), 1.0);
    return line * (1.0 - smoothstep(0.15, 0.45, max(width.x, width.y)));
}

struct GridOutput
{
    float4 color : SV_Target;
    float depth : SV_Depth;
};

// The grid's depth, pushed away from the camera by a tolerance in linear distance: a surface lying in the
// grid's plane (a built-in Plane, the bottom of a cube standing on it, terrain at height 0) always wins the depth
// test, so the lines never flicker against it and do not show under objects; things crossing the plane still cut
// it where they cross. The tolerance grows with the distance (relative error), with how fast the distance
// changes across this pixel (views along the plane) and is never less than a few steps of the depth buffer.
float gridDepth(GridVaryings input)
{
    float3 toPoint = input.world - pc.cameraPos.xyz;
    float d = length(toPoint);
    float tolerance = d * 2e-4 + fwidth(d) * 0.75;
    float4 clip = toClip(input.world + toPoint / max(d, 1e-6) * tolerance);
    float z0 = input.position.z;  // the plane's own depth at this pixel
    float stepped = asfloat(max(asuint(max(z0, 0.0)), 16u) - 16u);  // (reversed depth: farther is smaller)
    return max(min(clip.z / clip.w, stepped), ME_DEPTH_FAR);
}

[shader("fragment")]
GridOutput gridPS(GridVaryings input)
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
    GridOutput output;
    output.color = float4(pow(color, 2.2), alpha);  // the camera color is linear
    output.depth = gridDepth(input);
    return output;
}
