// After culling.slang and cullcompactmark.slang: the indirect draws that kept an instance, gathered per bucket (the draws one
// indirect call can cover) in their order, so that the GPU does not walk through thousands of empty draws
// (drawIndexedIndirectCount, src/GpuDriven.cpp; only where the device has it).
#include "me_cullbits.slang"

struct CompactParams
{
    uint batchCount;
    uint viewCount;
    uint cameraViews;  // the first views use the camera's buckets, the others the shadows'
    uint firstView;    // the views of this dispatch: [firstView, firstView + viewCount)
};
struct CompactBatch
{
    uint cameraBucket, cameraFirst;  // its bucket (0xFFFFFFFF: none) and the bucket's first place; a batch's own place is its index
    uint shadowBucket, shadowFirst;
    uint shadowPlace;                // its own place in the shadows' order
};
[[vk::push_constant]] ConstantBuffer<CompactParams> compactParams;
[[vk::binding(0, 0)]] StructuredBuffer<CompactBatch> compactBatches;
[[vk::binding(1, 0)]] StructuredBuffer<uint> compactArgs;        // cullArgs
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> compactDraws;     // per view: the draws with instances, bucket by bucket
[[vk::binding(4, 0)]] StructuredBuffer<uint> compactPlaces;      // markPlaces

[shader("compute")]
[numthreads(64, 1, 1)]
void csCompact(uint3 id : SV_DispatchThreadID)
{
    const uint batch = id.x, view = compactParams.firstView + id.y, count = compactParams.batchCount;
    if (batch >= count || id.y >= compactParams.viewCount)
        return;
    const uint src = (view * count + batch) * 5;
    if (compactArgs[src + 1] == 0)
        return;
    const CompactBatch info = compactBatches[batch];
    const bool camera = view < compactParams.cameraViews;
    if ((camera ? info.cameraBucket : info.shadowBucket) == 0xFFFFFFFFu)
        return;
    const uint first = camera ? info.cameraFirst : info.shadowFirst, place = camera ? batch : info.shadowPlace;
    const uint slot = meCountBits(compactPlaces, view * meBitFieldSize(count), count, first, place);
    const uint dst = (view * count + first + slot) * 5;
    [unroll]
    for (uint k = 0; k < 5; ++k)
        compactDraws[dst + k] = compactArgs[src + k];
}
