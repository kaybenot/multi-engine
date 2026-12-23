// Culling of the opaque instances on the GPU (docs/design/gpu-driven.md, src/GpuDriven.cpp): every item is tested
// against every view (the camera, the shadow cascades and local light tiles drawn this frame); visible instances are
// copied into their batch's part of the view's instance buffer and counted into the batch's indirect draw.
//
//   csCull      frustum tests of all views. The camera's view also tests the items against the occlusion pyramid
//               (occlusion.slang) of the last frame, with the last frame's matrix: what it hides is put aside.
//   csCullLate  the items put aside, against the pyramid of what this frame drew so far: the ones that are visible
//               after all go into the late view (drawn right away) and into the camera's (for the passes after that).
//               Nothing that would show is ever left out: the first test only decides what is drawn first.
// The draws that kept an instance are then gathered by cullcompact.slang.

// One opaque draw item (SceneRenderer's sorted items, in order): its bounds in render space and the
// batch (instanced draw) it belongs to.
struct CullItem
{
    float4 sphere;  // center, radius
    float4 extent;  // half the size of its axis-aligned box around the center
    uint batch;     // index of its batch (one indirect draw per view)
    uint first;     // the batch's first item: where the batch's instances start in a view's instance buffer
    uint flags;     // 1: casts shadows (drawn into cascades and tiles), 2: never culled (vertex animation moves it)
    uint pad;
};

// One view: its frustum planes (render space, normalized: dot(plane.xyz, p) + plane.w >= 0 inside).
struct CullView
{
    float4 planes[6];   // left, right, bottom, top, near, far
    uint4 params;       // x: 1 = ignore the near plane (shadow casters behind it still cast), y: 1 = casters only,
                        // z: 1 = test against the occlusion pyramid, w: 1 = not for csCull (the late view)
    float4 reach;       // a local light: center and range, casters outside cannot shadow what it lights (w = 0: none)
    float4 occluder[4]; // the matrix the pyramid's depth was drawn with (columns)
    float4 screen;      // xy: its size in pixels, z: the pyramid's mips
};

struct CullParams
{
    uint itemCount;
    uint viewCount;
    uint batchCount;
    uint firstView;  // of cullViews: view i writes the outputs of view i - firstView
};

[[vk::push_constant]] ConstantBuffer<CullParams> cullParams;
[[vk::binding(0, 0)]] StructuredBuffer<CullItem> cullItems;
[[vk::binding(1, 0)]] StructuredBuffer<CullView> cullViews;
[[vk::binding(2, 0)]] StructuredBuffer<uint4> cullInstances;      // SceneInstance (64 bytes = 4 x uint4) per item
[[vk::binding(3, 0)]] RWStructuredBuffer<Atomic<uint>> cullArgs;  // 5 uints per (view, batch): drawIndexedIndirect
[[vk::binding(4, 0)]] RWStructuredBuffer<uint4> cullOutput;       // per view: itemCount instances
[[vk::binding(5, 0)]] RWStructuredBuffer<Atomic<uint>> cullAside; // [0] items hidden in the end, [1 + item]: 1 = put aside
[[vk::binding(6, 0)]] Texture2D<float> cullPyramid;               // the farthest depth per texel (occlusion.slang)

void appendInstance(uint view, uint item, CullItem it)
{
    const uint slot = cullArgs[(view * cullParams.batchCount + it.batch) * 5 + 1].add(1u);
    const uint dst = (view * cullParams.itemCount + it.first + slot) * 4;
    const uint src = item * 4;
    [unroll]
    for (uint k = 0; k < 4; ++k)
        cullOutput[dst + k] = cullInstances[src + k];
}

// Whether the item's box lies behind the depth in the pyramid everywhere on the screen. The box's nearest depth
// against the farthest depth of every texel its screen rectangle touches: no pixel of the item could pass the depth test.
bool occluded(CullItem it, CullView v)
{
    float2 lo = 1e30, hi = -1e30;
    float nearest = 1e30;
    for (uint c = 0; c < 8; ++c)
    {
        const float3 corner = it.sphere.xyz + it.extent.xyz * float3((c & 1) != 0 ? 1.0 : -1.0, (c & 2) != 0 ? 1.0 : -1.0, (c & 4) != 0 ? 1.0 : -1.0);
        const float4 p = v.occluder[0] * corner.x + v.occluder[1] * corner.y + v.occluder[2] * corner.z + v.occluder[3];
        if (p.w <= 1e-5 || p.z <= 0.0)
            return false;  // reaches the camera's plane: no rectangle
        lo = min(lo, p.xy / p.w);
        hi = max(hi, p.xy / p.w);
        nearest = min(nearest, p.z / p.w);
    }
    if (any(hi <= -1.0) || any(lo >= 1.0))
        return false;  // beside the pyramid's picture: nothing known about it
    const int2 last = int2(v.screen.xy) - 1;
    // (a hundredth of a pixel for the rounding of the vertex shader's own transform)
    const int2 p0 = clamp(int2(floor((lo * 0.5 + 0.5) * v.screen.xy - 0.01)), 0, last);
    const int2 p1 = clamp(int2(floor((hi * 0.5 + 0.5) * v.screen.xy + 0.01)), 0, last);
    // the finest mip where the rectangle is at most 4 x 4 texels (a texel of mip k: 2^(k+1) pixels)
    const int mips = int(v.screen.z);
    int mip = 0;
    while (mip < mips - 1 && any((p1 >> (mip + 1)) - (p0 >> (mip + 1)) > 3))
        ++mip;
    const int2 t0 = p0 >> (mip + 1), t1 = p1 >> (mip + 1);
    const float depth = nearest - 2e-7;  // surfaces that touch stay visible whatever the last bit says
    for (int y = t0.y; y <= t1.y; ++y)
        for (int x = t0.x; x <= t1.x; ++x)
            if (depth <= cullPyramid.Load(int3(x, y, mip)))
                return false;
    return true;
}

bool insideView(CullItem it, CullView v)
{
    for (uint p = 0; p < 6; ++p)
    {
        if (p == 4 && v.params.x != 0)
            continue;
        const float4 plane = v.planes[p];
        if (dot(plane.xyz, it.sphere.xyz) + plane.w < -it.sphere.w)
            return false;
    }
    if (v.reach.w > 0.0)
    {
        const float3 d = it.sphere.xyz - v.reach.xyz;
        const float r = v.reach.w + it.sphere.w;
        if (dot(d, d) > r * r)
            return false;
    }
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csCull(uint3 id : SV_DispatchThreadID)
{
    const uint item = id.x;
    if (item >= cullParams.itemCount || id.y >= cullParams.viewCount)
        return;
    const CullItem it = cullItems[item];
    const CullView v = cullViews[cullParams.firstView + id.y];
    if (v.params.w != 0 || (v.params.y != 0 && (it.flags & 1) == 0))
        return;
    if ((it.flags & 2) == 0)
    {
        if (!insideView(it, v))
            return;
        if (v.params.z != 0 && occluded(it, v))
        {
            cullAside[1 + item].store(1u);  // (cleared before the pass)
            return;
        }
    }
    appendInstance(id.y, item, it);
}

// Views 0 (the camera) and 1 (the late view: its matrix and pyramid are this frame's).
[shader("compute")]
[numthreads(64, 1, 1)]
void csCullLate(uint3 id : SV_DispatchThreadID)
{
    const uint item = id.x;
    if (item >= cullParams.itemCount || cullAside[1 + item].load() == 0)
        return;
    const CullItem it = cullItems[item];
    if (occluded(it, cullViews[1]))
    {
        cullAside[0].add(1u);
        return;
    }
    appendInstance(0, item, it);
    appendInstance(1, item, it);
}
