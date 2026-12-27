// Screen-space global illumination: its memory of light (lib/me_lightmemory.slang; docs/design/ssgi.md, section 26).
//
//   csSsgiMemoryForget  clears the probes at places the grid has just reached, before rays fill them (me.livelight: csLiveMemory)
#include "me_core.slang"
#include "me_lightmemory.slang"

struct SsgiMemoryParams
{
    MELightMemory memory;
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiMemoryParams> mp;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> grid;

[shader("compute")]
[numthreads(4, 4, 4)]
void csSsgiMemoryForget(uint3 id : SV_DispatchThreadID)
{
    const int side = ME_MEMORY_PROBES, level = int(id.z) / side;
    const int3 corner = mp.memory.corner[level].xyz, before = mp.memory.before[level].xyz;
    const int3 cell = corner + ((int3(int2(id.xy), int(id.z) & (side - 1)) - corner) & (side - 1));
    if (mp.memory.size.z > 0.5 || any(cell < before) || any(cell >= before + side))
        for (int part = 0; part < 3; ++part)
            grid[meMemoryProbeTexel(cell, level, part)] = 0;
    else if (mp.memory.size.w > 0.0)
    {
        // as much as the sun or the sky changed, as few turns are left of what was averaged (me_livememory.slang)
        const int3 at = meMemoryProbeTexel(cell, level, 2);
        const float turns = grid[at].x;
        grid[at] = float4(lerp(turns, min(turns, 1.0 / 0.282095), mp.memory.size.w), 0.0, 0.0, 0.0);
    }
}
