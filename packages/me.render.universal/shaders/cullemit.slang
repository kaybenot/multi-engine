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
    uint words;      // of an instance, in uint4: 4 for the scene's (SceneInstance), an extension has its own size
    uint firstView;
};
[[vk::push_constant]] ConstantBuffer<EmitParams> emitParams;
[[vk::binding(0, 0)]] StructuredBuffer<CullItem> emitItems;
[[vk::binding(2, 0)]] StructuredBuffer<uint4> emitInstances;    // `words` per item
[[vk::binding(4, 0)]] RWStructuredBuffer<uint4> emitOutput;     // per view: itemCount instances
[[vk::binding(7, 0)]] StructuredBuffer<uint> emitVisible;       // cullVisible

[shader("compute")]
[numthreads(64, 1, 1)]
void csCullEmit(uint3 id : SV_DispatchThreadID)
{
    const uint item = id.x, view = emitParams.firstView + id.y, count = emitParams.itemCount;
    if (item >= count || id.y >= emitParams.viewCount)
        return;
    const uint field = view * meBitFieldSize(count);
    if ((emitVisible[field + (item >> 5)] & (1u << (item & 31))) == 0)
        return;
    const uint first = emitItems[item].first;
    const uint dst = (view * count + first + meCountBits(emitVisible, field, count, first, item)) * emitParams.words;
    const uint src = item * emitParams.words;
    for (uint k = 0; k < emitParams.words; ++k)
        emitOutput[dst + k] = emitInstances[src + k];
}
