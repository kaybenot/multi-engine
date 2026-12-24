// Lights -> clusters of the clustered forward grid on the GPU (docs/design/gpu-culling.md): the GPU form of
// ClusteredLights::build (src/ClusteredForward.h). One thread per cluster tests every light that may touch it and
// fills the same two buffers the CPU would (meClusters, meLightIndices of shaders/lib/me_lighting.slang).

static const uint kClustersX = 16;
static const uint kClustersY = 9;
static const uint kClustersZ = 24;

// A light as the assignment sees it (ClusteredLights::GpuLightBounds): its sphere in view space and the
// clusters its screen rectangle and depth range may touch (inclusive, 8 bits each).
struct LightBounds
{
    float4 sphere;  // view-space center, radius
    uint4 range;    // x: x0 | x1 << 8, y: y0 | y1 << 8, z: z0 | z1 << 8, w: index into meLights
};

struct LightParams
{
    float4 invProj[4];  // columns of the inverse projection
    float4 depth;       // near, far
    uint4 counts;       // lights, the most lights a cluster keeps, -, -
};

[[vk::push_constant]] ConstantBuffer<LightParams> lightParams;
[[vk::binding(0, 0)]] StructuredBuffer<LightBounds> lightBounds;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint2> lightClusters;  // first, count (meClusters)
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> lightIndices;    // meLightIndices

float3 unprojectPoint(float x, float y, float z)
{
    const float4 v = lightParams.invProj[0] * x + lightParams.invProj[1] * y + lightParams.invProj[2] * z + lightParams.invProj[3];
    const float w = abs(v.w) > 1e-12 ? v.w : 1e-12;
    return v.xyz / w;
}

groupshared LightBounds sharedLights[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void csLightClusters(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID)
{
    const uint clusterCount = kClustersX * kClustersY * kClustersZ;
    const uint ci = id.x;
    const bool active = ci < clusterCount;
    const uint x = ci % kClustersX;
    const uint y = (ci / kClustersX) % kClustersY;
    const uint z = min(ci / (kClustersX * kClustersY), kClustersZ - 1);

    // the cluster's box in view space: the four corner rays of its tile cut at its slice's depths
    // (exactly as ClusteredLights::buildClusterBounds does on the CPU)
    const float n = lightParams.depth.x, f = lightParams.depth.y;
    const float d0 = n * pow(f / n, float(z) / float(kClustersZ));
    const float d1 = n * pow(f / n, float(z + 1) / float(kClustersZ));
    float3 boxMin = float3(1e30, 1e30, 1e30), boxMax = float3(-1e30, -1e30, -1e30);
    for (uint corner = 0; corner < 4; ++corner)
    {
        const float nx = float(x + (corner & 1)) / float(kClustersX) * 2.0 - 1.0;
        const float ny = float(y + (corner >> 1)) / float(kClustersY) * 2.0 - 1.0;
        const float3 a = unprojectPoint(nx, ny, 1.0), b = unprojectPoint(nx, ny, 0.0);
        const float da = -a.z, db = -b.z;
        for (uint k = 0; k < 2; ++k)
        {
            const float d = k == 0 ? d0 : d1;
            const float t = abs(db - da) > 1e-9 ? (d - da) / (db - da) : 0.0;
            const float3 p = a + (b - a) * t;
            boxMin = min(boxMin, p);
            boxMax = max(boxMax, p);
        }
    }

    const uint lightCount = lightParams.counts.x;
    const uint capacity = lightParams.counts.y;
    const uint first = ci * capacity;
    uint count = 0;
    // the lights in chunks of 64 through shared memory (each thread loads one); in the order of the list, so
    // a cluster's lights come out in ascending order like the CPU's
    for (uint base = 0; base < lightCount; base += 64)
    {
        if (base + local.x < lightCount)
            sharedLights[local.x] = lightBounds[base + local.x];
        GroupMemoryBarrierWithGroupSync();
        const uint chunk = min(64u, lightCount - base);
        if (active)
            for (uint i = 0; i < chunk; ++i)
            {
                const LightBounds l = sharedLights[i];
                if (x < (l.range.x & 0xFF) || x > (l.range.x >> 8) || y < (l.range.y & 0xFF) || y > (l.range.y >> 8) ||
                    z < (l.range.z & 0xFF) || z > (l.range.z >> 8))
                    continue;
                // from the sphere's center to the box, along each axis (0 between its sides)
                const float3 c = l.sphere.xyz;
                const float3 d = max(boxMin - c, float3(0, 0, 0)) + max(c - boxMax, float3(0, 0, 0));
                if (dot(d, d) > l.sphere.w * l.sphere.w)
                    continue;
                if (count < capacity)
                    lightIndices[first + count] = l.range.w;
                ++count;
            }
        GroupMemoryBarrierWithGroupSync();
    }
    if (active)
        lightClusters[ci] = uint2(first, min(count, capacity));
}
