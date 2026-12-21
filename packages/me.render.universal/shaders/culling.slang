// Culling of the opaque instances on the GPU (docs/design/gpu-culling.md): every item is tested against every view
// (the camera, the shadow cascades drawn this frame); visible instances are copied into their batch's part of the
// view's instance buffer and counted into the batch's indirect draw (drawIndexedIndirect, src/GpuDriven.cpp).

// One opaque draw item (SceneRenderer's sorted items, in order): its bounding sphere in render space and the
// batch (instanced draw) it belongs to.
struct CullItem
{
    float4 sphere;  // center, radius
    uint batch;     // index of its batch (one indirect draw per view)
    uint first;     // the batch's first item: where the batch's instances start in a view's instance buffer
    uint flags;     // 1: casts shadows (drawn into cascades), 2: never culled (vertex animation moves it)
    uint pad;
};

// One view: its frustum planes (render space, normalized: dot(plane.xyz, p) + plane.w >= 0 inside).
struct CullView
{
    float4 planes[6];  // left, right, bottom, top, near, far
    uint4 params;      // x: 1 = ignore the near plane (shadow casters behind it still cast), y: 1 = casters only
    float4 pad;
};

struct CullParams
{
    uint itemCount;
    uint viewCount;
    uint batchCount;
    uint pad;
};

[[vk::push_constant]] ConstantBuffer<CullParams> cullParams;
[[vk::binding(0, 0)]] StructuredBuffer<CullItem> cullItems;
[[vk::binding(1, 0)]] StructuredBuffer<CullView> cullViews;
[[vk::binding(2, 0)]] StructuredBuffer<uint4> cullInstances;      // SceneInstance (64 bytes = 4 x uint4) per item
[[vk::binding(3, 0)]] RWStructuredBuffer<Atomic<uint>> cullArgs;         // 5 uints per (view, batch): drawIndexedIndirect
[[vk::binding(4, 0)]] RWStructuredBuffer<uint4> cullOutput;       // per view: itemCount instances

[shader("compute")]
[numthreads(64, 1, 1)]
void csCull(uint3 id : SV_DispatchThreadID)
{
    const uint item = id.x;
    const uint view = id.y;
    if (item >= cullParams.itemCount || view >= cullParams.viewCount)
        return;
    const CullItem it = cullItems[item];
    const CullView v = cullViews[view];
    if (v.params.y != 0 && (it.flags & 1) == 0)
        return;
    if ((it.flags & 2) == 0)
    {
        for (uint p = 0; p < 6; ++p)
        {
            if (p == 4 && v.params.x != 0)
                continue;
            const float4 plane = v.planes[p];
            if (dot(plane.xyz, it.sphere.xyz) + plane.w < -it.sphere.w)
                return;
        }
    }
    const uint slot = cullArgs[(view * cullParams.batchCount + it.batch) * 5 + 1].add(1u);
    const uint dst = (view * cullParams.itemCount + it.first + slot) * 4;
    const uint src = item * 4;
    [unroll]
    for (uint k = 0; k < 4; ++k)
        cullOutput[dst + k] = cullInstances[src + k];
}
