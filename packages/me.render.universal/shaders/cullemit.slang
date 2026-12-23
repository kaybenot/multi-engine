// After culling.slang: copies the instances that a view keeps into its instance buffer, every batch's together and in the
// order of the items (me_cullbits.slang, src/GpuDriven.cpp). The bindings are those of culling.slang.
#include "me_cullbits.slang"

struct CullItem  // (as in culling.slang)
{
    float4 sphere;
    float4 extent;
    uint batch;
    uint first;
    uint flags;
    uint pad;
};
struct EmitParams
{
    uint itemCount;
    uint viewCount;
    uint batchCount;
    uint firstView;
};
[[vk::push_constant]] ConstantBuffer<EmitParams> emitParams;
[[vk::binding(0, 0)]] StructuredBuffer<CullItem> emitItems;
[[vk::binding(2, 0)]] StructuredBuffer<uint4> emitInstances;    // SceneInstance (64 bytes = 4 x uint4) per item
[[vk::binding(4, 0)]] RWStructuredBuffer<uint4> emitOutput;     // per view: itemCount instances
[[vk::binding(7, 0)]] StructuredBuffer<uint> emitVisible;       // cullVisible

[shader("compute")]
[numthreads(64, 1, 1)]
void csCullEmit(uint3 id : SV_DispatchThreadID)
{
    const uint item = id.x, view = id.y, count = emitParams.itemCount;
    if (item >= count || view >= emitParams.viewCount)
        return;
    const uint field = view * meBitFieldSize(count);
    if ((emitVisible[field + (item >> 5)] & (1u << (item & 31))) == 0)
        return;
    const uint first = emitItems[item].first;
    const uint dst = (view * count + first + meCountBits(emitVisible, field, count, first, item)) * 4;
    const uint src = item * 4;
    [unroll]
    for (uint k = 0; k < 4; ++k)
        emitOutput[dst + k] = emitInstances[src + k];
}
