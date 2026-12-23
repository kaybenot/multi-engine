// After culling.slang: the indirect draws that kept an instance, gathered per bucket (the draws one indirect call can
// cover) together with their number, so that the GPU does not walk through thousands of empty draws
// (drawIndexedIndirectCount, src/GpuDriven.cpp; only where the device has it).

struct CompactParams
{
    uint batchCount;
    uint viewCount;
    uint cameraViews;  // the first views use the camera's buckets, the others the shadows'
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<CompactParams> compactParams;
[[vk::binding(0, 0)]] StructuredBuffer<uint4> compactBatches;              // per batch: camera bucket, its first draw, shadow bucket, its first draw
[[vk::binding(1, 0)]] StructuredBuffer<uint> compactArgs;                  // cullArgs
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> compactDraws;               // per view: the draws with instances, bucket by bucket
[[vk::binding(3, 0)]] RWStructuredBuffer<Atomic<uint>> compactCounts;      // per view: batchCount counters, one per bucket

[shader("compute")]
[numthreads(64, 1, 1)]
void csCompact(uint3 id : SV_DispatchThreadID)
{
    const uint batch = id.x, view = id.y;
    if (batch >= compactParams.batchCount || view >= compactParams.viewCount)
        return;
    const uint src = (view * compactParams.batchCount + batch) * 5;
    if (compactArgs[src + 1] == 0)
        return;
    const uint4 info = compactBatches[batch];
    const uint2 bucket = view < compactParams.cameraViews ? info.xy : info.zw;
    if (bucket.x == 0xFFFFFFFFu)
        return;
    const uint slot = compactCounts[view * compactParams.batchCount + bucket.x].add(1u);
    const uint dst = (view * compactParams.batchCount + bucket.y + slot) * 5;
    [unroll]
    for (uint k = 0; k < 5; ++k)
        compactDraws[dst + k] = compactArgs[src + k];
}
