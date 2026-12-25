// GPU skinning: deforms a skinned mesh with this frame's bone palette, once per frame, into a
// vertex buffer every pass (camera, shadow maps, renderer features) then draws like a static mesh.
//   set 0: binding 0 the palette (3 float4 rows per bone, model space x inverse bind),
//          binding 1 the output vertices (MeshVertex layout, 44 bytes)
//   set 1: binding 0 the mesh's vertices (bind pose), binding 1 its SkinVertex stream (16 bytes:
//          4 x uint16 bone index, 4 x unorm16 weight)
// One dispatch poses every instance of a mesh (docs/design/draw-call-batching.md): their palettes follow each other, and so
// do their output vertices. Push constants: the mesh's vertices, the first instance's palette row and output byte, the rows
// of a palette, the vertices of all instances, the first of them this dispatch poses (a dispatch has a size limit).

struct SkinParams
{
    uint vertexCount;
    uint paletteBase;  // in float4 rows
    uint outBase;      // in bytes
    uint paletteRows;  // of one instance
    uint total;        // vertexCount x instances
    uint first;
    uint2 pad;
};

[[vk::push_constant]] ConstantBuffer<SkinParams> skinParams;
[[vk::binding(0, 0)]] StructuredBuffer<float4> skinPalette;
[[vk::binding(1, 0)]] RWByteAddressBuffer skinOutput;
[[vk::binding(0, 1)]] ByteAddressBuffer skinVertices;
[[vk::binding(1, 1)]] ByteAddressBuffer skinWeights;

static const uint kVertexBytes = 44;

[shader("compute")]
[numthreads(64, 1, 1)]
void csSkin(uint3 id : SV_DispatchThreadID)
{
    const uint at = skinParams.first + id.x;
    if (at >= skinParams.total)
        return;
    const uint instance = at / skinParams.vertexCount;
    const uint v = at - instance * skinParams.vertexCount;
    const uint src = v * kVertexBytes;
    const float3 position = asfloat(skinVertices.Load3(src));
    const float3 normal = asfloat(skinVertices.Load3(src + 12));
    const uint4 tail = skinVertices.Load4(src + 24);  // color, uv.x, uv.y: copied as they are; the tangent (packTangent)
    const float3 tangent = float3(int3(asint(tail.w) << 24, asint(tail.w) << 16, asint(tail.w) << 8) >> 24) / 127.0;

    const uint4 packed = skinWeights.Load4(v * 16);
    const uint joints[4] = { packed.x & 0xFFFF, packed.x >> 16, packed.y & 0xFFFF, packed.y >> 16 };
    const float weights[4] = { float(packed.z & 0xFFFF) / 65535.0, float(packed.z >> 16) / 65535.0,
                               float(packed.w & 0xFFFF) / 65535.0, float(packed.w >> 16) / 65535.0 };

    float3 p = float3(0, 0, 0);
    float3 n = float3(0, 0, 0);
    float3 t = float3(0, 0, 0);
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        const float w = weights[k];
        if (w <= 0.0)
            continue;
        const uint row = skinParams.paletteBase + instance * skinParams.paletteRows + joints[k] * 3;
        const float4 r0 = skinPalette[row];
        const float4 r1 = skinPalette[row + 1];
        const float4 r2 = skinPalette[row + 2];
        const float4 hp = float4(position, 1.0);
        p += w * float3(dot(r0, hp), dot(r1, hp), dot(r2, hp));
        n += w * float3(dot(r0.xyz, normal), dot(r1.xyz, normal), dot(r2.xyz, normal));
        t += w * float3(dot(r0.xyz, tangent), dot(r1.xyz, tangent), dot(r2.xyz, tangent));
    }
    const float len = length(n);
    n = len > 1e-8 ? n / len : normal;
    uint packedTangent = tail.w;  // 0 (no tangent) stays 0
    const float tangentLength = length(t);
    if (tangentLength > 1e-8)
    {
        const uint3 c = asuint(int3(round(t / tangentLength * 127.0))) & 0xFF;
        packedTangent = c.x | (c.y << 8) | (c.z << 16) | (tail.w & 0xFF000000u);
    }

    const uint dst = skinParams.outBase + at * kVertexBytes;
    skinOutput.Store3(dst, asuint(p));
    skinOutput.Store3(dst + 12, asuint(n));
    skinOutput.Store4(dst + 24, uint4(tail.xyz, packedTangent));
    skinOutput.Store(dst + 40, 0u);  // (what moves has no lightmap)
}
