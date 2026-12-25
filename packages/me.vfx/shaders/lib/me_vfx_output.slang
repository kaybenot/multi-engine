// Multi Engine shader library: the entry points of a VFX Graph output (particles drawn as camera
// facing quads or as meshes). Outputs are compiled like shader graphs (CompiledShader with
// vertexSource ParticleQuad / ParticleMesh) and use the same frame data, material block and
// textures (sets 0 and 1), plus the particle buffers (set 3) and the scene behind (set 2).
//
// The including file (generated) defines, before including this:
//   struct VfxParticle { ... };  VfxParticle vfxLoad(uint index);
//   void vfxOutputParticle(inout VfxParticle P);       the output's per-particle blocks
//   struct SGSurface { ... as in me_graph_main.slang ... };
//   SGSurface sgSurface(MEGraphInput IN, VfxParticle P);
// and these switches:
//   VFX_OUTPUT_MESH      0 quads (6 vertices per particle), 1 a mesh per particle
//   VFX_OUTPUT_STRIP     1: a ribbon through the particle's trail (6 vertices per segment), with
//                        VFX_TRAIL points, VFX_TRAIL_TIMED 0/1 + VFX_TRAIL_TIME (s: older points are cut), VFX_TRAIL_TAPER and
//                        VFX_TRAIL_FADE (0..1: narrower / more transparent at the end),
//                        VFX_TRAIL_UV (0: the texture along the whole trail, 1: once per segment)
//   VFX_ORIENT           quads: 0 face the camera plane, 1 face the camera position, 2 along the
//                        velocity, 3 horizontal (facing up), 4 vertical (turning around Y), 5 fixed (angle)
//   VFX_STRETCH          along the velocity: extra length per m/s
//   VFX_SORTED           draw through the sorted list (back to front)
//   VFX_WORLD_SPACE      particles are in world space (else: in the effect's space)
//   VFX_SOFT_PARTICLES   0/1, VFX_SOFT: soft particles, meters over which they fade into the scene
//   VFX_SHAPE            0 the quad, 1 a soft disc, 2 a hard disc (multiplies alpha)
//   VFX_FLIPBOOK         columns, rows of a flipbook texture (0 = none); VFX_FLIPBOOK_BLEND 0/1
//   ME_UNLIT, ME_TRANSPARENT, ME_PREMULTIPLY, ME_ALPHA_CLIP, ME_HAS_NORMAL (tangent space)
#pragma once
#include "me_vfx.slang"
#include "me_lighting.slang"
#include "me_fog.slang"

#ifndef VFX_OUTPUT_MESH
#define VFX_OUTPUT_MESH 0
#endif
#ifndef VFX_OUTPUT_STRIP
#define VFX_OUTPUT_STRIP 0
#endif
#ifndef VFX_TRAIL_TIMED
#define VFX_TRAIL_TIMED 0
#define VFX_TRAIL_TIME 0.0
#endif
#ifndef VFX_TRAIL_TAPER
#define VFX_TRAIL_TAPER 1.0
#endif
#ifndef VFX_TRAIL_FADE
#define VFX_TRAIL_FADE 1.0
#endif
#ifndef VFX_TRAIL_UV
#define VFX_TRAIL_UV 0
#endif
#ifndef VFX_ORIENT
#define VFX_ORIENT 0
#endif
#ifndef VFX_STRETCH
#define VFX_STRETCH 0.0
#endif
#ifndef VFX_SORTED
#define VFX_SORTED 0
#endif
#ifndef VFX_WORLD_SPACE
#define VFX_WORLD_SPACE 0
#endif
#ifndef VFX_SOFT_PARTICLES
#define VFX_SOFT_PARTICLES 0
#define VFX_SOFT 0.0
#endif
#ifndef VFX_SHAPE
#define VFX_SHAPE 0
#endif
#ifndef VFX_FLIPBOOK_COLUMNS
#define VFX_FLIPBOOK_COLUMNS 0
#define VFX_FLIPBOOK_ROWS 0
#endif
#ifndef VFX_FLIPBOOK_BLEND
#define VFX_FLIPBOOK_BLEND 0
#endif
#ifndef ME_UNLIT
#define ME_UNLIT 1
#endif
#ifndef ME_ALPHA_CLIP
#define ME_ALPHA_CLIP 0
#endif
#ifndef ME_TRANSPARENT
#define ME_TRANSPARENT 1
#endif
#ifndef ME_PREMULTIPLY
#define ME_PREMULTIPLY 0
#endif
#ifndef ME_HAS_NORMAL
#define ME_HAS_NORMAL 0
#endif

struct VfxVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float3 normalWS;
    float3 tangentWS;
    float3 bitangentWS;
    float4 uv0;   // xy: the texture's uv (flipbook frame), zw: the quad's own 0..1 uv
    float4 uv1;   // xy: the next flipbook frame's uv, z: how far towards it
    float4 color; // the particle's color and alpha
    nointerpolation uint particle;
    nointerpolation uint instance;
};

// The particle drawn by an instance.
uint vfxParticleIndex(uint instance)
{
#if VFX_SORTED
    return vfxSort[instance].y;
#else
    return vfxPush.counts.z == 0 ? vfxAlive0[instance] : vfxAlive1[instance];
#endif
}

float2 vfxFlipbookUV(float2 uv, float frame)
{
#if VFX_FLIPBOOK_COLUMNS > 0
    const float columns = VFX_FLIPBOOK_COLUMNS, rows = VFX_FLIPBOOK_ROWS;
    float count = columns * rows;
    float f = fmod(max(floor(frame), 0.0), count);
    float x = fmod(f, columns), y = floor(f / columns);
    return (float2(x, y) + uv) / float2(columns, rows);
#else
    return uv;
#endif
}

// Texture of an output (Main Texture): the flipbook frame, blended with the next one.
static float4 vfxUv1;
float4 vfxSampleFlipbook(Sampler2D t, MEGraphInput IN)
{
    float4 a = t.Sample(IN.uv0.xy);
#if VFX_FLIPBOOK_COLUMNS > 0 && VFX_FLIPBOOK_BLEND
    float4 b = t.Sample(vfxUv1.xy);
    return lerp(a, b, vfxUv1.z);
#else
    return a;
#endif
}

float vfxShapeMask(float2 quadUV)
{
#if VFX_SHAPE == 1
    float d = length(quadUV * 2.0 - 1.0);
    float m = saturate(1.0 - d);
    return m * m * (3.0 - 2.0 * m);
#elif VFX_SHAPE == 2
    float d = length(quadUV * 2.0 - 1.0);
    return saturate((1.0 - d) / max(fwidth(d), 1e-4));
#else
    return 1.0;
#endif
}

// (what is drawn is relative to the render origin, see me_core.slang)
float3 vfxCenterWS(VfxParticle P)
{
#if VFX_WORLD_SPACE
    return vfxToRender(P.position);
#else
    return vfxToRender(vfxLocalToWorld(P.position));
#endif
}
float3 vfxVelocityWS(VfxParticle P)
{
#if VFX_WORLD_SPACE
    return P.velocity;
#else
    return vfxLocalToWorldDir(P.velocity);
#endif
}
float vfxSpaceScale()
{
#if VFX_WORLD_SPACE
    return 1.0;
#else
    float3 s = vfxEffectScale();
    return (s.x + s.y + s.z) / 3.0;
#endif
}

#if VFX_OUTPUT_STRIP && VFX_TRAIL > 1
// Point k of a particle's trail: 0 = where it is now, then older and older (render space).
// w: how old (s); points past VFX_TRAIL_TIME are pulled onto the last one in time.
float4 vfxTrailPoint(uint index, VfxParticle P, int k)
{
    if (k <= 0)
        return float4(vfxCenterWS(P), 0.0);
    uint newest = vfxCounters[vfxCounterBase() + kVfxTrailSlot];
    uint slot = (newest + VFX_TRAIL - uint(k - 1)) % VFX_TRAIL;
    float4 p = vfxTrail[index * VFX_TRAIL + slot];
    return float4(vfxToRender(p.xyz), max(vfxTotalTime() - p.w, 0.0));
}

[shader("vertex")]
VfxVaryings vsMain(uint vertexId : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    uint index = vfxParticleIndex(instance);
    VfxParticle P = vfxLoad(index);
    vfxOutputParticle(P);

    // segment s joins points s and s + 1: two triangles; x = which point, y = which side
    const uint2 corners[6] = { uint2(0, 0), uint2(1, 0), uint2(1, 1), uint2(0, 0), uint2(1, 1), uint2(0, 1) };
    uint segment = vertexId / 6;
    uint2 c = corners[vertexId % 6];
    int k = int(segment + c.x);
    float4 here = vfxTrailPoint(index, P, k);
    float visible = 1.0;
    // the trail's time limit: the first point past it moves back onto the limit, the ones after
    // it have no width (an empty segment)
#if VFX_TRAIL_TIMED
    if (k > 0 && here.w > VFX_TRAIL_TIME)
    {
        float4 newer = vfxTrailPoint(index, P, k - 1);
        if (newer.w < VFX_TRAIL_TIME)
        {
            float t = (VFX_TRAIL_TIME - newer.w) / max(here.w - newer.w, 1e-6);
            here = float4(lerp(newer.xyz, here.xyz, saturate(t)), VFX_TRAIL_TIME);
        }
        else
        {
            here = newer;
            visible = 0.0;
        }
    }
#endif
    float4 before = vfxTrailPoint(index, P, max(k - 1, 0));
    float4 after = vfxTrailPoint(index, P, min(k + 1, VFX_TRAIL - 1));
    float3 along = before.xyz - after.xyz;
    if (dot(along, along) < 1e-10)
        along = vfxVelocityWS(P);
    along = dot(along, along) > 1e-10 ? normalize(along) : float3(0, 1, 0);
    float3 toCamera = meFrame.cameraPos.w > 0.5 ? -meFrame.cameraDir.xyz : normalize(meFrame.cameraPos.xyz - here.xyz);
    float3 side = cross(along, toCamera);
    side = dot(side, side) > 1e-10 ? normalize(side) : float3(1, 0, 0);

    // 0 at the particle, 1 at the end of the trail (by time when limited, else by points)
#if VFX_TRAIL_TIMED
    float u = saturate(here.w / VFX_TRAIL_TIME);
#else
    float u = float(k) / float(VFX_TRAIL - 1);
#endif
    float width = P.size * P.scale.x * vfxSpaceScale() * lerp(1.0, 1.0 - VFX_TRAIL_TAPER, u) * visible;

    VfxVaryings o;
    o.positionWS = here.xyz + side * (float(c.y) - 0.5) * width;
    o.position = meWorldToClip(o.positionWS);
    o.normalWS = normalize(cross(side, along));
    if (dot(o.normalWS, toCamera) < 0.0)
        o.normalWS = -o.normalWS;
    o.tangentWS = along;
    o.bitangentWS = side;
#if VFX_TRAIL_UV == 1
    float2 uv = float2(float(c.x), float(c.y));
#else
    float2 uv = float2(u, float(c.y));
#endif
    o.uv0 = float4(uv, uv);
    o.uv1 = float4(uv, 0, 0);
    o.color = float4(P.color, P.alpha * lerp(1.0, 1.0 - VFX_TRAIL_FADE, u));
    o.particle = index;
    o.instance = instance;
    return o;
}
#elif VFX_OUTPUT_MESH
struct VfxMeshVertex
{
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float4 color;  // RGBA8 unorm, sRGB
    [[vk::location(3)]] float2 uv;
};

[shader("vertex")]
VfxVaryings vsMain(VfxMeshVertex input, uint vertexId : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    uint index = vfxParticleIndex(instance);
    VfxParticle P = vfxLoad(index);
    vfxOutputParticle(P);
    float3 scale = P.size * P.scale * vfxSpaceScale();
    float3 center = vfxCenterWS(P);
    float3 angles = P.angle;
    float3 local = vfxRotateEuler((input.position + P.pivot) * scale, angles);
    float3 normal = normalize(vfxRotateEuler(input.normal / max(abs(scale), 1e-6) * sign(scale), angles));
#if !VFX_WORLD_SPACE
    local = vfxLocalToWorldDir(local);
    normal = normalize(vfxLocalToWorldDir(normal));
#endif
    VfxVaryings o;
    o.positionWS = center + local;
    o.position = meWorldToClip(o.positionWS);
    o.normalWS = normal;
    vfxBasis(normal, o.tangentWS, o.bitangentWS);
    o.uv0 = float4(vfxFlipbookUV(input.uv, P.texIndex), input.uv);
    o.uv1 = float4(vfxFlipbookUV(input.uv, P.texIndex + 1.0), frac(P.texIndex), 0);
    o.color = float4(P.color * meSRGBToLinear(input.color.rgb), P.alpha * input.color.a);
    o.particle = index;
    o.instance = instance;
    return o;
}
#else
[shader("vertex")]
VfxVaryings vsMain(uint vertexId : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    uint index = vfxParticleIndex(instance);
    VfxParticle P = vfxLoad(index);
    vfxOutputParticle(P);

    // two triangles: corners in 0..1
    const float2 corners[6] = { float2(0, 0), float2(1, 0), float2(1, 1), float2(0, 0), float2(1, 1), float2(0, 1) };
    float2 c = corners[vertexId % 6];

    float3 center = vfxCenterWS(P);
    float3 toCamera = meFrame.cameraPos.w > 0.5 ? -meFrame.cameraDir.xyz : normalize(meFrame.cameraPos.xyz - center);
    float3 right, up, normal;
    float2 size = P.size * P.scale.xy * vfxSpaceScale();
#if VFX_ORIENT == 1
    normal = toCamera;
    right = normalize(cross(float3(0, 1, 0), normal) + float3(1e-5, 0, 0));
    up = cross(normal, right);
#elif VFX_ORIENT == 2
    float3 v = vfxVelocityWS(P);
    float speed = length(v);
    up = speed > 1e-5 ? v / speed : float3(0, 1, 0);
    right = cross(up, toCamera);
    right = dot(right, right) > 1e-8 ? normalize(right) : float3(1, 0, 0);
    normal = cross(right, up);
    size.y *= 1.0 + speed * VFX_STRETCH;
#elif VFX_ORIENT == 3
    right = float3(1, 0, 0);
    up = float3(0, 0, -1);
    normal = float3(0, 1, 0);
#elif VFX_ORIENT == 4
    up = float3(0, 1, 0);
    float3 flat = float3(toCamera.x, 0, toCamera.z);
    normal = dot(flat, flat) > 1e-8 ? normalize(flat) : float3(0, 0, 1);
    right = cross(up, normal);
#elif VFX_ORIENT == 5
    right = vfxRotateEuler(float3(1, 0, 0), P.angle);
    up = vfxRotateEuler(float3(0, 1, 0), P.angle);
    normal = vfxRotateEuler(float3(0, 0, 1), P.angle);
#if !VFX_WORLD_SPACE
    right = normalize(vfxLocalToWorldDir(right));
    up = normalize(vfxLocalToWorldDir(up));
    normal = normalize(vfxLocalToWorldDir(normal));
#endif
#else
    right = meFrame.invView[0].xyz;
    up = meFrame.invView[1].xyz;
    normal = meFrame.invView[2].xyz;
#endif
#if VFX_ORIENT != 5 && VFX_ORIENT != 2
    // the particle's angle (z, degrees) turns the quad in its plane
    float a = radians(P.angle.z);
    float ca = cos(a), sa = sin(a);
    float3 r2 = right * ca + up * sa;
    up = up * ca - right * sa;
    right = r2;
#endif
    float2 offset = (c - 0.5 + P.pivot.xy) * size;

    VfxVaryings o;
    o.positionWS = center + right * offset.x + up * offset.y;
    o.position = meWorldToClip(o.positionWS);
    o.normalWS = normal;
    o.tangentWS = right;
    o.bitangentWS = up;
    float2 uv = float2(c.x, 1.0 - c.y);
    o.uv0 = float4(vfxFlipbookUV(uv, P.texIndex), c);
    o.uv1 = float4(vfxFlipbookUV(uv, P.texIndex + 1.0), frac(P.texIndex), 0);
    o.color = float4(P.color, P.alpha);
    o.particle = index;
    o.instance = instance;
    return o;
}
#endif

[shader("fragment")]
float4 psMain(VfxVaryings v, bool frontFace : SV_IsFrontFace) : SV_Target
{
    // the output's blocks again: the surface sees the same particle as the vertex stage
    VfxParticle P = vfxLoad(v.particle);
    vfxOutputParticle(P);
    vfxUv1 = v.uv1;

    MEGraphInput g;
    g.instance.position = vfxToRender(vfxEffectPosition());
    g.instance.yaw = 0;
    g.instance.scale = vfxEffectScale();
    g.instance.pitch = 0;
    g.instance.tint = v.color;
    g.instance.roll = 0;
    g.instance.highlight = 0;
    g.instance.light = 0;
    g.positionWS = v.positionWS;
    g.positionOS = v.positionWS - vfxCenterWS(P);
    g.normalWS = normalize(frontFace ? v.normalWS : -v.normalWS);
    g.normalOS = g.normalWS;
    g.tangentWS = normalize(v.tangentWS);
    g.bitangentWS = normalize(v.bitangentWS);
    g.tangentOS = g.tangentWS;
    g.bitangentOS = g.bitangentWS;
    g.bindPositionOS = g.positionOS;
    g.bindNormalOS = g.normalOS;
    g.viewVectorWS = meFrame.cameraPos.xyz - g.positionWS;
    g.viewDirWS = meViewDirection(g.positionWS);
    g.uv0 = v.uv0;
    g.lightUv = float2(0, 0);
    g.vertexColor = v.color;
    g.color = v.color;
    g.clipPos = meWorldToClip(g.positionWS);
    g.pixelPos = float4(v.position.xy, v.position.z, 1);
    g.screenPos = float4(v.position.x * meFrame.screen.z, 1.0 - v.position.y * meFrame.screen.w, v.position.z, 1);
    g.frontFace = frontFace;
    g.instanceId = v.instance;
    g.vertexId = 0;

    SGSurface s = sgSurface(g, P);
    float alpha = s.alpha;
#if !VFX_OUTPUT_MESH
    alpha *= vfxShapeMask(v.uv0.zw);
#endif
#if VFX_SOFT_PARTICLES
    {
        float2 screenUV = v.position.xy * meFrame.screen.zw;
        float scene = vfxSceneDepth.SampleLevel(screenUV, 0).r;
        float fade = saturate((vfxLinearDepth(scene) - vfxLinearDepth(v.position.z)) / VFX_SOFT);
        alpha *= fade;
    }
#endif
#if ME_ALPHA_CLIP
    if (alpha < s.alphaClip)
        discard;
#endif

#if ME_UNLIT
    float3 color = s.baseColor + s.emission;
#else
    MESurface surface;
    surface.baseColor = max(s.baseColor, 0.0);
    surface.metallic = s.metallic;
    surface.smoothness = s.smoothness;
    surface.emission = s.emission;
    surface.occlusion = s.occlusion;
    surface.alpha = alpha;
    surface.light = meNoBaseLight();
#if ME_HAS_NORMAL
    surface.normalWS = normalize(g.tangentWS * s.normal.x + g.bitangentWS * s.normal.y + g.normalWS * s.normal.z);
#else
    surface.normalWS = g.normalWS;
#endif
    float3 color = meShadeLit(surface, g.positionWS, g.viewDirWS);
#endif

#if ME_TRANSPARENT
    color = meApplyAtmosphere(color, g.positionWS);
    color = meApplyFog(color, g.positionWS);
    alpha = saturate(alpha);
#if ME_PREMULTIPLY
    color *= alpha;
#endif
#else
    alpha = 1.0;
#endif
    return float4(color, alpha);
}
