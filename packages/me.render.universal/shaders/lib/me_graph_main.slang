// Multi Engine shader library: the entry points around a shader graph (and the default material).
//
// The including file defines, before including this:
//   struct SGVertexOut { float3 position; float3 normal; float3 tangent; };   object space
//   SGVertexOut sgVertex(MEGraphInput IN);
//   struct SGSurface { float3 baseColor; float3 normal; float metallic; float smoothness;
//                      float3 emission; float occlusion; float alpha; float alphaClip; };
//   SGSurface sgSurface(MEGraphInput IN);
// and optionally these switches (0/1 unless noted):
//   ME_UNLIT, ME_ALPHA_CLIP, ME_TRANSPARENT, ME_PREMULTIPLY, ME_TWO_SIDED (flip normals of back
//   faces), ME_HAS_NORMAL (the surface normal is connected), ME_NORMAL_SPACE (0 tangent,
//   1 object, 2 world), ME_RELIEF (the graph has a relief from a height map: me_relief.slang).
//
// The vertex stage of a graph only says where a vertex is in object space (default: unchanged);
// the object -> world -> clip transform is always done here, so a graph never has to build it.
//
// A graph's property reads (meProperty, defined by the generated code with ME_MATERIAL_OVERRIDES)
// take an entity's own values when its instance carries some: SceneInstance::pad[0] (rollHighlight.z)
// is the first float4 of them in meObjectData + 1 (component MaterialValues). Instances without own values point to
// their material's there, so that one draw covers several materials; the block bound for it then has an id below 0.
// With ME_TEXTURE_TABLE=1 the textures come from the renderer's table (set 3), at places the values hold.
//
// Shadow maps are drawn with the same vsMain (meFrame then describes the light's view, see
// meIsShadowPass), so vertex animation casts the right shadow. Alpha-clipped graphs, and those whose relief has silhouettes, are also
// compiled with psShadow, which clips (and writes the normal for the depth prepass): opaque ones need no
// fragment stage in shadow maps.
//
// Lit opaque graphs also have psGBuffer: the same surface as psMain, written into the G-buffer of a
// deferred lighting path (me_gbuffer.slang) instead of being lit here.
#pragma once
#include "me_core.slang"
#include "me_wind.slang"
#include "me_lighting.slang"
#include "me_decals.slang"
#include "me_fog.slang"
#include "me_gbuffer.slang"

#ifndef ME_UNLIT
#define ME_UNLIT 0
#endif
#ifndef ME_ALPHA_CLIP
#define ME_ALPHA_CLIP 0
#endif
#ifndef ME_TRANSPARENT
#define ME_TRANSPARENT 0
#endif
#ifndef ME_PREMULTIPLY
#define ME_PREMULTIPLY 0
#endif
#ifndef ME_TWO_SIDED
#define ME_TWO_SIDED 0
#endif
#ifndef ME_HAS_NORMAL
#define ME_HAS_NORMAL 0
#endif
#ifndef ME_NORMAL_SPACE
#define ME_NORMAL_SPACE 0
#endif
#ifndef ME_MATERIAL_OVERRIDES
#define ME_MATERIAL_OVERRIDES 0
#endif
#ifndef ME_RELIEF
#define ME_RELIEF 0
#endif
#if ME_RELIEF
#include "me_relief.slang"
#endif

struct MEVertexInput
{
    // per vertex (MeshVertex)
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float4 color;     // RGBA8 unorm, sRGB
    [[vk::location(3)]] float2 uv;
    // per instance (SceneInstance)
    [[vk::location(4)]] float4 positionYaw;
    [[vk::location(5)]] float4 scalePitch;
    [[vk::location(6)]] float4 tint;      // sRGB
    [[vk::location(7)]] float4 rollHighlight;
    // bind pose (skinned meshes: the vertex before skinning; static meshes: the same as above)
    [[vk::location(8)]] float3 bindPosition;
    [[vk::location(9)]] float3 bindNormal;
    [[vk::location(10)]] uint2 light;     // per instance: x = where its light record is, y = its rendering layers
    // per vertex too: the tangent and in w the side of the bitangent (-1 / 1); all 0 when the mesh has none
    [[vk::location(11)]] float4 tangent;
    [[vk::location(12)]] float2 lightUv;  // per vertex: the place in the object's lightmap (0..1)
};

struct MEVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float3 positionOS;
    float3 normalWS;
    nointerpolation uint3 instLight;  // x = light record, y = instance id, z = rendering layers (one place for three: browsers have 16, and one goes to the front face)
    float2 lightUv;  // (up to here surfacelight.slang reads them)
    float3 normalOS;
    float3 bindPositionOS;
    float3 bindNormalOS;
    float4 tangentWS;  // w: the side of the bitangent, 0: the mesh has no tangents
    float4 uv0;
    float4 vertexColor;
    nointerpolation float4 instPosYaw;
    nointerpolation float4 instScalePitch;
    nointerpolation float4 instTint;
    nointerpolation float4 instRollHighlight;
};

MEInstance meInstanceFrom(float4 positionYaw, float4 scalePitch, float4 tint, float4 rollHighlight, uint light)
{
    MEInstance o;
    o.position = positionYaw.xyz;
    o.yaw = positionYaw.w;
    o.scale = scalePitch.xyz;
    o.pitch = scalePitch.w;
    o.tint = tint;
    o.roll = rollHighlight.x;
    o.highlight = rollHighlight.y;
    o.light = light;
    return o;
}

float4 meScreenFromClip(float4 clip)
{
    float2 ndc = clip.xy / max(abs(clip.w), 1e-6) * sign(clip.w + 1e-12);
    // Vulkan NDC: y = -1 is the top; screen position (0,0) is the bottom left like other engines
    return float4(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, clip.z / max(abs(clip.w), 1e-6), 1);
}

#if !ME_BACKEND_WEBGPU
// Set by the renderer for passes without a fragment stage (shadow maps; kDepthOnlyConstant in SceneRendererInternal.h): the
// driver then drops everything that does not move the vertex, and reads less of each vertex.
[[vk::constant_id(64)]] const bool meDepthOnly = false;
#endif

[shader("vertex")]
MEVaryings vsMain(MEVertexInput input, uint vertexId : SV_VulkanVertexID, uint instanceId : SV_VulkanInstanceID)
{
    MEInstance inst = meInstanceFrom(input.positionYaw, input.scalePitch, float4(meSRGBToLinear(input.tint.rgb), input.tint.a), input.rollHighlight, input.light.x);
#if ME_MATERIAL_OVERRIDES
    meSelectMaterialOverride(input.rollHighlight.z);  // the entity's own values (MaterialValues), if any
#endif

    MEGraphInput g;
    g.instance = inst;
    g.positionOS = input.position;
    g.normalOS = meUnitNormal(input.normal);
    const bool hasTangent = input.tangent.w != 0.0;
    const float tangentSide = input.tangent.w < 0.0 ? -1.0 : 1.0;
    g.tangentOS = hasTangent ? normalize(input.tangent.xyz) : meFallbackTangent(g.normalOS);
    g.bitangentOS = cross(g.normalOS, g.tangentOS) * tangentSide;
    g.positionWS = meObjectToWorld(inst, g.positionOS);
    g.normalWS = meObjectToWorldNormal(inst, g.normalOS);
    g.tangentWS = normalize(meObjectToWorldDir(inst, g.tangentOS));
    // (a mirroring scale turns the cross product around)
    const float worldSide = inst.scale.x * inst.scale.y * inst.scale.z < 0.0 ? -tangentSide : tangentSide;
    g.bitangentWS = cross(g.normalWS, g.tangentWS) * worldSide;
    g.bindPositionOS = input.bindPosition;
    g.bindNormalOS = normalize(input.bindNormal);
    g.viewVectorWS = meFrame.cameraPos.xyz - g.positionWS;
    g.viewDirWS = meViewDirection(g.positionWS);
    g.uv0 = float4(input.uv, 0, 0);
    g.lightUv = input.lightUv;
    g.vertexColor = float4(meSRGBToLinear(input.color.rgb), input.color.a);
    g.color = g.vertexColor * inst.tint;
    g.clipPos = meWorldToClip(g.positionWS);
    g.screenPos = meScreenFromClip(g.clipPos);
    g.pixelPos = float4(g.screenPos.x * meFrame.screen.x, (1.0 - g.screenPos.y) * meFrame.screen.y, g.screenPos.z, 1);
    g.frontFace = true;
    g.instanceId = instanceId;
    g.vertexId = vertexId;

    SGVertexOut vo = sgVertex(g);

    MEVaryings o;
    o.positionOS = vo.position;
    o.positionWS = meObjectToWorld(inst, vo.position);
    if (input.rollHighlight.w > 0.0)  // a plant (SceneInstance::wind)
        o.positionWS += meWindSway(inst.position, o.positionWS, input.rollHighlight.w);
    o.normalOS = vo.normal;
    o.normalWS = meObjectToWorldNormal(inst, vo.normal);
    o.tangentWS = hasTangent ? float4(normalize(meObjectToWorldDir(inst, vo.tangent)), worldSide) : float4(0, 0, 0, 0);
    o.bindPositionOS = g.bindPositionOS;
    o.bindNormalOS = g.bindNormalOS;
    o.position = meWorldToClip(meIsShadowPass() ? meShadowCasterPosition(o.positionWS) : o.positionWS);
    o.uv0 = g.uv0;
    o.vertexColor = g.vertexColor;
    o.instPosYaw = input.positionYaw;
    o.instScalePitch = input.scalePitch;
    o.instTint = inst.tint;
    o.instRollHighlight = input.rollHighlight;
    o.instLight = uint3(input.light.x, instanceId, input.light.y);
    o.lightUv = input.lightUv;
#if !ME_BACKEND_WEBGPU
    if (meDepthOnly)
    {
        const float4 position = o.position;
        o = (MEVaryings)0;
        o.position = position;
    }
#endif
    return o;
}

// What a graph's fragment stage sees, rebuilt from the varyings (t, b: the tangent frame a normal map is applied with:
// normalize(t * x + b * y + normalWS * z)).
MEGraphInput meFragmentInput(MEVaryings v, bool frontFace, out float3 t, out float3 b)
{
    MEInstance inst = meInstanceFrom(v.instPosYaw, v.instScalePitch, v.instTint, v.instRollHighlight, v.instLight.x);
#if ME_MATERIAL_OVERRIDES
    meSelectMaterialOverride(v.instRollHighlight.z);
#endif

    MEGraphInput g;
    g.instance = inst;
    g.positionOS = v.positionOS;
    g.positionWS = v.positionWS;
    const float normalLength = max(length(v.normalWS), 1e-8);
    g.normalWS = v.normalWS / normalLength;
    g.normalOS = normalize(v.normalOS);
    const float3 frontNormal = g.normalWS;
#if ME_TWO_SIDED
    if (!frontFace)
    {
        g.normalWS = -g.normalWS;
        g.normalOS = -g.normalOS;
    }
#endif
    g.bindPositionOS = v.bindPositionOS;
    g.bindNormalOS = normalize(v.bindNormalOS);
    g.uv0 = v.uv0;
    g.lightUv = v.lightUv;
    meCotangentFrame(g.normalWS, g.positionWS, g.uv0.xy, t, b);  // (derivatives: outside of the branch)
    if (v.tangentWS.w != 0.0 && dot(v.tangentWS.xyz, v.tangentWS.xyz) > 1e-6)
    {
        // The mesh's tangents, put together the way MikkTSpace does: programs that bake normal maps expect the interpolated
        // vectors as they are, without making them unit length or perpendicular again
        t = v.tangentWS.xyz / normalLength;
        b = cross(frontNormal, v.tangentWS.xyz) * (v.tangentWS.w < 0.0 ? -1.0 : 1.0);
    }
    g.tangentWS = normalize(t);
    g.bitangentWS = normalize(b);
    g.tangentOS = normalize(meWorldToObjectDir(inst, t));
    g.bitangentOS = normalize(meWorldToObjectDir(inst, b));
    g.viewVectorWS = meFrame.cameraPos.xyz - g.positionWS;
    g.viewDirWS = meViewDirection(g.positionWS);
    g.vertexColor = v.vertexColor;
    g.color = v.vertexColor * inst.tint;
    g.clipPos = meWorldToClip(g.positionWS);
    g.pixelPos = float4(v.position.xy, v.position.z, 1);
    g.screenPos = float4(v.position.x * meFrame.screen.z, 1.0 - v.position.y * meFrame.screen.w, v.position.z, 1);
    g.frontFace = frontFace;
    g.instanceId = v.instLight.y;
    g.vertexId = 0;
    return g;
}

// Shadow maps and the depth prepass of alpha-clipped graphs: the same clip as psMain, no shading. The color is the
// prepass's normal, as psPrepass writes it (prepass.slang); shadow maps have no color target, it goes nowhere there.
[shader("fragment")]
float4 psShadow(MEVaryings v, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float3 t, b;
    MEGraphInput g = meFragmentInput(v, frontFace, t, b);
#if ME_RELIEF
    meReliefOutline = !ME_ALPHA_CLIP;  // (without alpha nothing else of the surface counts here)
#endif
    SGSurface s = sgSurface(g);
#if ME_RELIEF
    if (meReliefCut)
        discard;
#if ME_ALPHA_CLIP
    if (s.alpha < s.alphaClip)
        discard;
#endif
#else
    if (s.alpha < s.alphaClip)
        discard;
#endif
    float3 n = g.normalWS;
#if !ME_TWO_SIDED
    if (!frontFace)  // (meFragmentInput turns it for two-sided graphs only)
        n = -n;
#endif
    return float4(n * 0.5 + 0.5, 1.0);
}

#if ME_SURFACE_TYPE
// What the graph's material type adds (me_surface_types.slang): the generated SGSurface has these outputs only then.
MESurfaceType meSurfaceTypeOf(SGSurface s, MEGraphInput g)
{
    MESurfaceType t;
    t.geometricNormal = g.normalWS;
    t.coat = s.coat;
    t.coatSmoothness = s.coatSmoothness;
    t.sheenColor = s.sheenColor;
    t.sheenRoughness = s.sheenRoughness;
    t.subsurface = s.subsurface;
    t.subsurfaceColor = s.subsurfaceColor;
    t.thickness = s.thickness;
    t.translucency = s.translucency;
    t.translucencyColor = s.translucencyColor;
    t.transmission = s.transmission;
    t.ior = s.ior;
    t.depth = s.depth * meMax3(abs(g.instance.scale));
    t.absorptionColor = s.absorptionColor;
    t.absorptionDistance = s.absorptionDistance;
    t.radius = 0.0;
    t.spread = 1.0;
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN
    float bend = length(fwidth(g.normalWS));
    float radius = length(fwidth(g.positionWS)) / max(bend, 1e-6);
    // Light only shows past its edge where the surface bends away. Flatter than a ball of 2 m (of a model at its own size)
    // it counts as flat: no light past the edge, and thin.
    float flatness = radius / (2.0 * max(meMax3(abs(g.instance.scale)), 1.0));
    flatness *= flatness;
    t.spread = 1.0 / (1.0 + flatness);
    t.radius = max(radius / (1.0 + flatness * flatness), 0.05);
#endif
    return t;
}
#endif

// The surface a lit graph's lighting sees (psMain lights it, psGBuffer stores it): the graph's outputs with the
// normal in world space (t, b: the tangent frame of meFragmentInput) and the decals on it (layers: the object's).
MESurface meLitSurface(SGSurface s, MEGraphInput g, float3 t, float3 b, uint layers)
{
    MESurface surface;
    surface.baseColor = max(s.baseColor, 0.0);
    surface.metallic = s.metallic;
    surface.smoothness = s.smoothness;
    surface.emission = s.emission;
    surface.occlusion = s.occlusion;
    surface.alpha = s.alpha;
    surface.light = meBaseLightOf(g);
#if ME_HAS_NORMAL
#if ME_NORMAL_SPACE == 1
    surface.normalWS = meObjectToWorldNormal(g.instance, s.normal);
#elif ME_NORMAL_SPACE == 2
    surface.normalWS = normalize(s.normal);
#else
    surface.normalWS = normalize(t * s.normal.x + b * s.normal.y + g.normalWS * s.normal.z);
#endif
#else
    surface.normalWS = g.normalWS;
#endif
#if ME_SURFACE_TYPE
    surface.type = meSurfaceTypeOf(s, g);
#endif
#if ME_RELIEF
    surface.reliefSun = meReliefSun;
#endif
    meApplyDecals(surface, g.positionWS, g.normalWS, layers);
    return surface;
}

[shader("fragment")]
float4 psMain(MEVaryings v, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float3 t, b;
    MEGraphInput g = meFragmentInput(v, frontFace, t, b);
    MEInstance inst = g.instance;

#if ME_RELIEF
    meReliefSunWanted = !ME_UNLIT;
#endif
    SGSurface s = sgSurface(g);

#if ME_RELIEF
    if (meReliefCut)
        discard;
#endif
#if ME_ALPHA_CLIP
    if (s.alpha < s.alphaClip)
        discard;
#endif

#if ME_UNLIT
    float3 color = s.baseColor;
#else
    MESurface surface = meLitSurface(s, g, t, b, v.instLight.z);
    s.alpha = surface.alpha;
    float3 color = meShadeLit(surface, g.positionWS, g.viewDirWS);
#endif

    float3 outColor = color;  // the camera color is linear HDR (post-processing encodes it)
    outColor = lerp(outColor, float3(1.0, 0.65, 0.05), inst.highlight * 0.45);  // editor selection
#if ME_TRANSPARENT
    outColor = meApplyAtmosphere(outColor, g.positionWS);  // opaque surfaces get these in passes after they are drawn
    outColor = meApplyFog(outColor, g.positionWS);
#if ME_SURFACE_TYPE == ME_SURFACE_GLASS && !ME_UNLIT
    // what is behind the glass, the air in front of the glass included: its picture has that air already
    MEGlass glass = meGlass(surface, g.positionWS, g.viewDirWS);
    float3 air = meApplyFog(meApplyAtmosphere(float3(0, 0, 0), g.positionWS), g.positionWS);
    outColor += (glass.color - air * glass.through) * (1.0 - 0.45 * inst.highlight);
    outColor = max(outColor, 0.0);
#endif
    float alpha = saturate(s.alpha);
#if ME_PREMULTIPLY
    outColor *= alpha;
#endif
#else
#if ME_UNLIT
    float alpha = meOpaqueAlpha(0.0);
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    float alpha = 1.0;  // (two surfaces of their own smoothness)
#else
    float alpha = meOpaqueAlpha(surface.smoothness);
#endif
#endif
    return float4(outColor, alpha);
}

#if !ME_UNLIT && !ME_TRANSPARENT
// The G-buffer of a deferred lighting path (me_gbuffer.slang): the surface psMain would light, stored. Clips like
// psMain; the lighting, the editor's selection highlight and everything after them happen in the lighting pass.
[shader("fragment")]
MEGBufferOutput psGBuffer(MEVaryings v, bool frontFace : SV_IsFrontFace)
{
    float3 t, b;
    MEGraphInput g = meFragmentInput(v, frontFace, t, b);
#if ME_RELIEF
    meReliefSunWanted = true;
#endif
    SGSurface s = sgSurface(g);
#if ME_RELIEF
    if (meReliefCut)
        discard;
#endif
#if ME_ALPHA_CLIP
    if (s.alpha < s.alphaClip)
        discard;
#endif
    return meEncodeGBuffer(meLitSurface(s, g, t, b, v.instLight.z), g.instance.highlight);
}
#endif
