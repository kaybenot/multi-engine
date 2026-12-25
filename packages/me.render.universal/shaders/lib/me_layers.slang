// Multi Engine shader library: surfaces blended from layers of textures (the Layers nodes of the shader graph,
// docs/design/layered-surfaces.md): ground made of meshes, walls with moss, snow on roofs.
//
// Layers are added one after another to a running sum, so a graph may chain as many as it has textures for, and their
// order does not matter. A layer counts with its weight times 2^(its height x sharpness): where two meet, the one whose
// texture stands higher shows through first (stones out of the grass), and a layer of weight 0 is neither sampled nor
// seen. The height is the alpha of the ORM map. Every layer samples in world space, or with the mesh's own texture coordinates.
//
// Included by me_nodes.slang.
#pragma once

struct MELayerSum
{
    float4 color;    // rgb = sum of color x weight, a = sum of the weights
    float4 normal;   // xyz = sum of world normal x weight
    float4 surface;  // sums of occlusion, roughness and metallic x weight
};

struct MELayer
{
    float weight;          // 0..1, not above 1 in total
    float3 color;          // multiplies the base map
    float normalStrength;
    float smoothness;      // roughness = the map's x (1 - smoothness)
    float metallic;        // multiplies the map's
    float size;            // meters (or units of the mesh's texture coordinates) per repeat
    bool threeSides;       // project steep parts from the side
    bool meshUv;           // the mesh's texture coordinates instead of the place in the world
    float heightOffset;    // -1..1: pushes the layer up or down where it meets others
    float heightBlend;     // 0 = blend by weight alone, 1 = hard edges along the textures' heights
    float farTiling;       // 0..1: how much of a 4 times larger copy is mixed in far away (hides the repetition)
    float farDistance;     // m, where that begins
};

// One projection: where the texture is read, and the world directions of its right and its top (for the normal map).
struct MELayerProjection
{
    float2 uv, uvFar;  // the texture and its larger copy
    float2 dx, dy;
    float3 right, up;
    float weight;
};

// Texture coordinates of a place in the world. The render origin (me_core.slang) goes in as a fraction of a repeat:
// far from the origin of the world the coordinates stay as fine as near it, and nothing moves when the render origin does.
float2 meLayerPlace(float2 p, float2 origin, float scale) { return p * scale + frac(origin * scale); }

MELayerSum meAddLayer(MELayerSum sum, MEGraphInput IN, Sampler2D baseMap, Sampler2D normalMap, Sampler2D ormMap, MELayer l)
{
    const float scale = 1.0 / max(l.size, 1e-4);
    const float3 p = IN.positionWS, o = meFrame.origin.xyz, n = IN.normalWS;
    // derivatives: here, outside of every branch
    const float3 px = ddx(p), py = ddy(p);
    const float2 ux = ddx(IN.uv0.xy), uy = ddy(IN.uv0.xy);
    if (l.weight > 0.0)
    {
        // from above, or from three sides by the direction the surface faces
        float3 sides = float3(0, 1, 0);
        if (l.threeSides && !l.meshUv)
        {
            sides = pow(abs(n), float3(6, 6, 6));
            sides /= max(sides.x + sides.y + sides.z, 1e-5);
            sides = max(sides - 0.02, 0.0);  // (flat ground: one projection, not three)
            sides /= sides.x + sides.y + sides.z;
        }
        const float farMix = saturate((length(IN.viewVectorWS) - l.farDistance) / max(l.farDistance, 1.0)) * saturate(l.farTiling);

        float4 base = 0, orm = 0;
        float3 normal = 0;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float side = axis == 0 ? sides.x : axis == 1 ? sides.y : sides.z;
            if (side <= 0.0)
                continue;
            MELayerProjection v;
            if (l.meshUv)
            {
                v.uv = IN.uv0.xy * scale;
                v.uvFar = v.uv * 0.25;
                v.dx = ux * scale;
                v.dy = uy * scale;
                v.right = IN.tangentWS;
                v.up = IN.bitangentWS;
            }
            else
            {
                // (the texture's V grows downwards: its top points to -Z from above, up on the sides)
                const float2 at = axis == 0 ? float2(p.z, -p.y) : axis == 1 ? p.xz : float2(p.x, -p.y);
                const float2 from = axis == 0 ? float2(o.z, -o.y) : axis == 1 ? o.xz : float2(o.x, -o.y);
                v.uv = meLayerPlace(at, from, scale);
                v.uvFar = meLayerPlace(at, from, scale * 0.25);
                v.dx = (axis == 0 ? float2(px.z, -px.y) : axis == 1 ? px.xz : float2(px.x, -px.y)) * scale;
                v.dy = (axis == 0 ? float2(py.z, -py.y) : axis == 1 ? py.xz : float2(py.x, -py.y)) * scale;
                v.right = axis == 0 ? float3(0, 0, 1) : float3(1, 0, 0);
                v.up = axis == 1 ? float3(0, 0, -1) : float3(0, 1, 0);
            }
            float4 b = baseMap.SampleGrad(v.uv, v.dx, v.dy);
            float3 t = meNormalUnpack(normalMap.SampleGrad(v.uv, v.dx, v.dy));
            float4 m = ormMap.SampleGrad(v.uv, v.dx, v.dy);
            if (farMix > 0.001)
            {
                b = lerp(b, baseMap.SampleGrad(v.uvFar, v.dx * 0.25, v.dy * 0.25), farMix);
                t = lerp(t, meNormalUnpack(normalMap.SampleGrad(v.uvFar, v.dx * 0.25, v.dy * 0.25)), farMix);
                m = lerp(m, ormMap.SampleGrad(v.uvFar, v.dx * 0.25, v.dy * 0.25), farMix);
            }
            base += b * side;
            orm += m * side;
            // the bumps lean the surface's own normal
            normal += (v.right * t.x + v.up * t.y) * (l.normalStrength * side) + n * (max(t.z, 0.05) * side);
        }
        // (a map without heights is 1 everywhere: the weight as it is)
        const float w = l.weight * exp2(clamp(orm.a - 1.0 + l.heightOffset, -2.0, 2.0) * saturate(l.heightBlend) * 30.0);
        const float roughness = orm.g * (1.0 - saturate(l.smoothness));
        sum.color += float4(base.rgb * l.color, 1.0) * w;
        sum.normal.xyz += normalize(normal) * w;
        sum.surface.xyz += float3(orm.r, roughness, orm.b * l.metallic) * w;
    }
    return sum;
}

// What the layers make together. Without any (all weights 0): grey, the surface as it is.
void meBlendLayers(MELayerSum sum, MEGraphInput IN, out float3 color, out float3 normalWS, out float metallic, out float smoothness, out float occlusion)
{
    const bool any = sum.color.a > 0.0;
    const float inv = any ? 1.0 / sum.color.a : 1.0;
    color = any ? sum.color.rgb * inv : float3(0.5, 0.5, 0.5);
    normalWS = normalize(any ? sum.normal.xyz * inv + IN.normalWS * 1e-4 : IN.normalWS);
    occlusion = any ? sum.surface.x * inv : 1.0;
    smoothness = any ? 1.0 - sum.surface.y * inv : 0.0;
    metallic = any ? sum.surface.z * inv : 0.0;
}

// The five weights of a mesh's vertex colors: red, green, blue and alpha are layers 1 to 4, the ground under them takes
// what they leave. MeshData.Layers (C#) stores them so that these are exact and blend evenly between the vertices.
void meLayerWeights(float4 vertexColor, out float base, out float4 layers)
{
    layers = saturate(vertexColor);
    const float sum = layers.x + layers.y + layers.z + layers.w;
    layers /= max(sum, 1.0);
    base = saturate((1.0 - sum - 0.01) / 0.99);  // (8 bits per weight: nothing is left of the ground where the layers make 1)
}
