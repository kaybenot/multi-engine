// Visual effects (package me.vfx): the kernels its renderer extension runs around every particle
// system (packages/me.vfx/render/Vfx.cpp). The systems' Initialize / Update kernels and their outputs come from the
// compiled effects (shaders/lib/me_vfx_sim.slang, me_vfx_output.slang).
//
// Per frame, for every system (one thread each unless noted):
//   csReset      a new or restarted system: every slot free, no living particle (one thread per slot)
//   csBegin      before Update: empties the list Update and Initialize write, sizes the Update dispatch
//   csEventArgs  after every Update: sizes the Initialize dispatch of the GPU events received
//   csFinalize   after Initialize: the instance counts of the outputs' indirect draws
// Per view:
//   csLightBin   one thread per particle light: adds it to the clusters it reaches
//   csSortKeys + csBitonicStep: sorted outputs, the living particles back to front
#define VFX_SIMULATION
#include "me_vfx.slang"

// per cluster: count + VFX_BIN_LIGHTS light indices (WGSL: atomics need an atomic element type)
#if ME_BACKEND_WEBGPU
[[vk::binding(13, 3)]] RWStructuredBuffer<Atomic<uint>> vfxLightBins;
#else
[[vk::binding(13, 3)]] RWStructuredBuffer<uint> vfxLightBins;
#endif

static const uint VFX_BIN_STRIDE = 32;  // uints per cluster (Vfx::kBinStride)

[shader("compute")]
[numthreads(64, 1, 1)]
void csReset(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    uint capacity = vfxPush.counts.y;
    if (id.x == 0)
    {
        VFX_COUNTER_SET(base + kVfxAlive0, 0);
        VFX_COUNTER_SET(base + kVfxAlive1, 0);
        VFX_COUNTER_SET(base + kVfxDeadCount, capacity);
        VFX_COUNTER_SET(base + kVfxEventCount, 0);
        VFX_COUNTER_SET(base + kVfxSpawned, 0);
        VFX_COUNTER_SET(base + kVfxSorted, 0);
        for (uint o = 0; o < 8; ++o)
            VFX_COUNTER_SET(base + kVfxDrawArgs + o * 5 + 1, 0);
    }
    if (id.x < capacity)
        vfxDead[id.x] = capacity - 1 - id.x;  // slot 0 is taken first
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csBegin(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    uint read = vfxPush.counts.z;
    uint n = VFX_COUNTER(base + read);
    VFX_COUNTER_SET(base + (1 - read), 0);
    VFX_COUNTER_SET(base + kVfxEventCount, 0);
    VFX_COUNTER_SET(base + kVfxSpawned, 0);
    VFX_COUNTER_SET(base + kVfxUpdateArgs, (n + 63) / 64);
    VFX_COUNTER_SET(base + kVfxUpdateArgs + 1, 1);
    VFX_COUNTER_SET(base + kVfxUpdateArgs + 2, 1);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csEventArgs(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    uint n = min(VFX_COUNTER(base + kVfxEventCount), vfxPush.counts.y);
    VFX_COUNTER_SET(base + kVfxEventArgs, (n + 63) / 64);
    VFX_COUNTER_SET(base + kVfxEventArgs + 1, 1);
    VFX_COUNTER_SET(base + kVfxEventArgs + 2, 1);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csFinalize(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    uint alive = VFX_COUNTER(base + (1 - vfxPush.counts.z));
    for (uint o = 0; o < 8; ++o)
        VFX_COUNTER_SET(base + kVfxDrawArgs + o * 5 + 1, alive);
    VFX_COUNTER_SET(base + kVfxSorted, alive);
}

// counts.x = sort size (a power of two >= capacity), counts.z = the list drawn,
// seeds.y = float4 per particle, seeds.z bit 0 = world space
[shader("compute")]
[numthreads(64, 1, 1)]
void csSortKeys(uint3 id : SV_DispatchThreadID)
{
    uint size = vfxPush.counts.x;
    if (id.x >= size)
        return;
    uint base = vfxCounterBase();
    uint list = vfxPush.counts.z;
    uint alive = VFX_COUNTER(base + list);
    uint2 entry = uint2(0, 0);  // empty entries: distance 0, sorted to the end
    if (id.x < alive)
    {
        uint index = list == 0 ? vfxAlive0[id.x] : vfxAlive1[id.x];
        float3 p = vfxParticles[index * vfxPush.seeds.y].xyz;
        if ((vfxPush.seeds.z & 1u) == 0)
            p = vfxLocalToWorld(p);
        p = vfxToRender(p);
        float d = meFrame.cameraPos.w > 0.5 ? dot(p - meFrame.cameraPos.xyz, meFrame.cameraDir.xyz) : length(p - meFrame.cameraPos.xyz);
        entry = uint2(asuint(max(d, 1e-6)), index);
    }
    vfxSort[id.x] = entry;
}

// One step of a bitonic sort (descending: farthest first). counts.x = size, seeds.y = j, seeds.w = k.
[shader("compute")]
[numthreads(64, 1, 1)]
void csBitonicStep(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= vfxPush.counts.x)
        return;
    uint j = vfxPush.seeds.y, k = vfxPush.seeds.w;
    uint l = i ^ j;
    if (l <= i)
        return;
    uint2 a = vfxSort[i], b = vfxSort[l];
    bool first = (i & k) == 0;
    if (first ? a.x < b.x : a.x > b.x)
    {
        vfxSort[i] = b;
        vfxSort[l] = a;
    }
}

// One thread per particle light: the clusters its sphere reaches (screen rectangle x depth slices,
// the same grid as meClusterIndex in me_lighting.slang). eventPos: from the render origin of the view
// that wrote the lights to this view's.
[shader("compute")]
[numthreads(64, 1, 1)]
void csLightBin(uint3 id : SV_DispatchThreadID)
{
    uint count = min(VFX_GLOBAL(0), VFX_GLOBAL(1));
    if (id.x >= count)
        return;
    float4 pr = vfxLightsOut[id.x * 6];
    if (any(vfxPush.eventPos.xyz != 0.0))
    {
        pr.xyz += vfxPush.eventPos.xyz;
        vfxLightsOut[id.x * 6] = pr;
    }
    float r = pr.w;
    float3 c = meWorldToView(pr.xyz);
    float depth = -c.z;
    float n = meFrame.cameraParams.x, f = meFrame.cameraParams.y;
    if (depth + r < n || depth - r > f)
        return;
    uint3 grid = uint3(meFrame.clusterGrid.xyz);
    int z0 = clamp(int(floor(log(max(depth - r, n)) * meFrame.clusterDepth.x + meFrame.clusterDepth.y)), 0, int(grid.z) - 1);
    int z1 = clamp(int(floor(log(max(depth + r, n)) * meFrame.clusterDepth.x + meFrame.clusterDepth.y)), 0, int(grid.z) - 1);
    float2 lo = 1e30, hi = -1e30;
    bool full = false;
    for (uint k = 0; k < 8; ++k)
    {
        float3 p = c + float3((k & 1u) != 0 ? r : -r, (k & 2u) != 0 ? r : -r, (k & 4u) != 0 ? r : -r);
        if (meFrame.cameraPos.w < 0.5)
            p.z = min(p.z, -n);
        float4 clip = meViewToClip(p);
        if (clip.w <= 1e-6)
        {
            full = true;
            break;
        }
        float2 uv = clip.xy / clip.w * 0.5 + 0.5;
        lo = min(lo, uv);
        hi = max(hi, uv);
    }
    int2 t0 = int2(0, 0), t1 = int2(grid.xy) - 1;
    if (!full)
    {
        if (hi.x < 0 || hi.y < 0 || lo.x > 1 || lo.y > 1)
            return;
        t0 = clamp(int2(floor(lo * float2(grid.xy))), int2(0, 0), int2(grid.xy) - 1);
        t1 = clamp(int2(floor(hi * float2(grid.xy))), int2(0, 0), int2(grid.xy) - 1);
    }
    for (int z = z0; z <= z1; ++z)
        for (int y = t0.y; y <= t1.y; ++y)
            for (int x = t0.x; x <= t1.x; ++x)
            {
                uint cluster = (uint(z) * grid.y + uint(y)) * grid.x + uint(x);
#if ME_BACKEND_WEBGPU
                uint slot = vfxLightBins[cluster * VFX_BIN_STRIDE].add(1u);
                if (slot < VFX_BIN_STRIDE - 1)
                    vfxLightBins[cluster * VFX_BIN_STRIDE + 1 + slot].store(id.x);
#else
                uint slot;
                InterlockedAdd(vfxLightBins[cluster * VFX_BIN_STRIDE], 1u, slot);
                if (slot < VFX_BIN_STRIDE - 1)
                    vfxLightBins[cluster * VFX_BIN_STRIDE + 1 + slot] = id.x;
#endif
            }
}
