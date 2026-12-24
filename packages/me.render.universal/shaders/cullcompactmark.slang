// The first half of the compaction (cullcompact.slang): marks the draws that kept an instance at their places, and counts them
// per bucket.
#include "me_cullbits.slang"

struct CompactParams
{
    uint batchCount;
    uint viewCount;
    uint cameraViews;
    uint firstView;    // the views of this dispatch: [firstView, firstView + viewCount)
};
struct CompactBatch  // (as in cullcompact.slang)
{
    uint cameraBucket, cameraFirst, shadowBucket, shadowFirst, shadowPlace;
};
[[vk::push_constant]] ConstantBuffer<CompactParams> markParams;
[[vk::binding(0, 0)]] StructuredBuffer<CompactBatch> markBatches;
[[vk::binding(1, 0)]] StructuredBuffer<uint> markArgs;                 // cullArgs
[[vk::binding(3, 0)]] RWStructuredBuffer<Atomic<uint>> markCounts;     // per view: batchCount counters, one per bucket
[[vk::binding(4, 0)]] RWStructuredBuffer<Atomic<uint>> markPlaces;     // per view: a bit per place (me_cullbits.slang)

[shader("compute")]
[numthreads(64, 1, 1)]
void csCompactMark(uint3 id : SV_DispatchThreadID)
{
    const uint batch = id.x, view = markParams.firstView + id.y, count = markParams.batchCount;
    if (batch >= count || id.y >= markParams.viewCount)
        return;
    if (markArgs[(view * count + batch) * 5 + 1] == 0)
        return;
    const CompactBatch info = markBatches[batch];
    const bool camera = view < markParams.cameraViews;
    const uint bucket = camera ? info.cameraBucket : info.shadowBucket;
    if (bucket == 0xFFFFFFFFu)
        return;
    const uint place = camera ? batch : info.shadowPlace;
    const uint field = view * meBitFieldSize(count);
    markPlaces[field + (place >> 5)].or(1u << (place & 31));
    markPlaces[field + meBitWords(count) + (place >> 10)].add(1u);
    markCounts[view * count + bucket].add(1u);
}
