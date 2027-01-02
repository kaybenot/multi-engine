// Multi Engine shader library: what every material shader shares with the renderer.
// The C++ side of this contract is packages/me.render.universal/src/SceneRenderer.cpp (FrameData,
// pipeline layout, vertex inputs). Shader graphs are compiled against these files; you can
// #include them in your own .slang files too (custom function nodes).
#pragma once
#include "me_tier.slang"
#include "me_depth.slang"

// ------------------------------------------------------------------------------ what a frame uses
// Code a pixel does not run costs it too: a graphics card sets registers aside for the longest way through a shader. So the
// renderer also makes "lean" pipelines from the same code, with these switched off, for frames that have none of it
// (kLeanConstants in SceneRendererInternal.h, docs/design/lean-pipelines.md). Ask them where the frame data is asked, never
// instead: a full pipeline draws such a frame too.
#if !ME_BACKEND_WEBGPU
[[vk::constant_id(65)]] const bool meUsesProbes = true;            // light probes
[[vk::constant_id(66)]] const bool meUsesLightRecords = true;      // objects with baked light (lightmaps, prefab bakes)
[[vk::constant_id(67)]] const bool meUsesDecals = true;
[[vk::constant_id(68)]] const bool meUsesLightPatterns = true;     // cookies and light profiles
[[vk::constant_id(69)]] const bool meUsesReflectionProbes = true;
#else
static const bool meUsesProbes = true, meUsesLightRecords = true, meUsesDecals = true, meUsesLightPatterns = true, meUsesReflectionProbes = true;
#endif

// ------------------------------------------------------------------------------ frame data
// set 0, binding 0. Everything is float4, matrices are 4 columns.
struct MEFrame
{
    float4 view[4];
    float4 proj[4];
    float4 viewProj[4];
    float4 invView[4];
    float4 invProj[4];
    float4 invViewProj[4];
    float4 cameraPos;     // xyz, w = 1 orthographic / 0 perspective
    float4 cameraDir;     // xyz = forward, w = vertical field of view (radians)
    float4 cameraParams;  // near, far, 1 / far, aspect
    float4 screen;        // width, height, 1 / width, 1 / height (pixels)
    float4 time;          // time, sin(time), cos(time), delta time
    float4 sunDir;        // xyz = towards the light, w = intensity
    float4 sunColor;      // linear rgb, w = its channel in the shadow masks of lightmaps (1-4, 0: none)
    float4 ambientSky;    // linear rgb (intensity applied)
    float4 ambientEquator;
    float4 ambientGround;
    float4 clusterGrid;   // clusters x, y, z, global lights (extra directional lights, first in meLights)
    float4 clusterDepth;  // slice = log(view depth) * x + y; z = lights in total
    // shadows (me_shadows.slang)
    float4 shadowCaster;  // shadow pass only: x = 0 camera / 1 main light cascade / 2 local light;
                          // y = depth bias (texels); w = texel size (cascade: world, local: 1 m from the light)
    float4 shadowMain;    // x = cascades (0 = no main light shadows), y = strength, z = filter (0 PCF, 1 PCSS; + the frame, 0..63, when frames are averaged), w = PCF kernel
    float4 shadowFade;    // x = shadow distance, y = 1 / fade length, z = tan(sun angle / 2) (PCSS), w = cascade resolution
    float4 shadowAtlas;   // x = normal bias (texels), y = atlas size, z = 1 / atlas size, w = PCF kernel of local lights
    float4 cascadeSplits; // camera view depth where each cascade ends
    float4 cascadeTexel;  // world size of one texel, per cascade
    float4 cascadeDepth;  // world depth covered by each cascade (PCSS)
    float4 cascades[16];  // world -> cascade clip space, 4 columns per cascade
    float4 exposure;      // x = pre-exposure (lights, sky and fog are multiplied by it), y = 1 / x, z = its EV100
    // temporal anti-aliasing / motion vectors: view and proj above are jittered (sub-pixel offsets)
    float4 prevViewProj[4];      // last frame's world -> clip, without jitter
    float4 viewProjNoJitter[4];  // this frame's world -> clip, without jitter
    float4 jitter;               // xy = this frame's offset in clip space (NDC), zw = last frame's
    // the sky (me_lighting.slang: meAmbient, meReflection, meApplyAtmosphere)
    float4 sky;         // x = 1: ambient + reflections from the sky, y = reflection multiplier, z = cube mips for roughness 0..1, w = ambient multiplier
    float4 atmosphere;  // x = aerial perspective slices (0 = off), y = km covered, z = in-scattering multiplier, w = distance scale
    // fog (me_fog.slang)
    float4 fog0;        // x = 1 on, y = extinction at the base height (1/m), z = base height, w = scale height (m)
    float4 fog1;        // rgb = constant color (pre-exposed) or the sky color's tint, w = 1 constant / 0 sky color
    float4 fog2;        // x = max distance, y = volumetric distance (0 = analytic only), z = slice exponent, w = slices
    float4 fog3;        // xy = screen uv -> froxel grid uv
    // cloud shadows (me_lighting.slang: meCloudShadow)
    float4 cloudShadow;  // x = 1 on, yz = world xz of the map's center, w = 1 / its size (m)
    float4 cloudShadow2; // x = world y of the clouds' base
    // screen-space effects (me_lighting.slang)
    float4 ao;           // x = 1 ambient occlusion (binding 16), y = how much it also darkens direct light,
                         // z = 1 the pass Surface Lights was drawn (me_baselight.slang),
                         // w = 1 the main light is in the base light of surfaces already (LightMode::Baked)
    float4 ssr;          // x = 1 screen-space reflections (bindings 17, 24), y = min smoothness, z = history exposure ratio, w = its last mip
    // lights of renderer extensions, e.g. particle lights (me_lighting.slang)
    float4 extensionLights; // x = 1 lights of renderer extensions in the cluster bins (bindings 18, 19), y = lights per cluster;
                            // z = 1 opaque surfaces write their smoothness into the color's alpha (meOpaqueAlpha)
    // camera-relative rendering: positions here (positionWS, cameraPos, lights, ...) are relative to a
    // render origin near the camera; the world position is position + origin (meAbsoluteWorld)
    float4 origin;       // xyz = the render origin in the world
    // main light shadows from the screen (me_lighting.slang: meShadeLit)
    float4 screenShadows; // x = 1 contact shadows (binding 20: r = 1 lit, 0 shadowed), multiplied into opaque surfaces; 2: the main light's whole shadow there
    float4 reserved0;     // always 0: shaders compiled with the removed probe GI read their "GI on" flag here
    // screen-space global illumination (me_lighting.slang: meIndirectDiffuse; bindings 21-23)
    float4 ssgi;          // x = 1 on, 2 also the grid for transparent surfaces (binding 38), y = intensity, zw = its (low) resolution
    // the wind (me_wind.slang)
    float4 wind;          // xy = where it blows to (x, z; unit length), z = m/s, w = gusts 0..1
    float4 wind2;         // x = 2 pi / size of the gusts (1/m), y = how far they have come (radians)
    // light probes (me_probes.slang): [0] xyz = render space -> the table's space, w = 1 / size of a cell of the coarse grid;
    // [1] xyz = the coarse grid's corner, w = its cells (x + 256 y + 65536 z); [2] x = 1 on, y = bricks a side of the textures'
    // layers, z = 1 / (4 y), w = 1 / depth of the light's texture; [3] x = 1 / (52 y), y = the table's row of the coarse grid's first cell,
    // z = 1: they were asked for the screen (me_probescreen.slang; binding 21)
    float4 probes[4];
    // reflection probes (me_reflectionprobes.slang; binding 29)
    float4 reflectionProbes; // x = 1 there are some, y = from the cubes' values to pre-exposed luminance, z = their last mip; w = 1 there are decals
    // patterns cast by lights (me_lightpatterns.slang): layers of the decals' maps, binding 30
    float4 sunPattern[3];    // the main light's: right (w = its layer + 1, 0: none), up (w = 1 / its size in m), the light's position
    float4 lightPatterns;    // x = pixels along a side of the decals' maps, y = their last mip
    // the memory of light of screen-space global illumination (me_lightmemory.slang; binding 39), for leaves
    float4 lightMemory;      // xyz = its grid space - render space, w = from probe to probe in the first level (m; 0: there is none)
    float4 lightMemoryCorner[3]; // xyz = each level's first probe; [0].w = 1: only for what shines through (rays find the light in front)
    // the level that rides along with what the camera is in or beside, a car or a train: [0..2] = render space -> its own space (rows, m),
    // [3] xyz = lower end of what is in it, w = how much it counts, [4] xyz = upper end, w = from probe to probe (0: there is none),
    // [5] xyz = its first probe
    float4 lightMemoryHome[6];
    // relief from height maps (me_relief.slang)
    float4 relief;           // x = steps of a ray at most (0: none, surfaces are flat), y = 1 silhouettes, z = 1 the relief's own shadow from the main light
};

[[vk::binding(0, 0)]] ConstantBuffer<MEFrame> meFrame;

// The alpha an opaque surface writes: 2 + its smoothness for the reflections of the next frame (smoothness.slang), else 1. (Without a G-buffer
// nothing knows it before the surface is drawn. Every alpha from 1 on is opaque to what comes later.)
float meOpaqueAlpha(float smoothness) { return meFrame.extensionLights.z > 0.5 ? 2.0 + saturate(smoothness) : 1.0; }

// Data of materials and objects, one after another: the values of every material drawn this frame, entities' own values
// (component MaterialValues, meProperty in generated shaders) and the objects' light records (me_baselight.slang).
[[vk::binding(25, 0)]] StructuredBuffer<float4> meObjectData;

static const float ME_PI = 3.14159265358979;

// A float4x4 from four columns (HLSL constructors take rows).
float4x4 meColumns(float4 c0, float4 c1, float4 c2, float4 c3)
{
    return float4x4(c0.x, c1.x, c2.x, c3.x,
                    c0.y, c1.y, c2.y, c3.y,
                    c0.z, c1.z, c2.z, c3.z,
                    c0.w, c1.w, c2.w, c3.w);
}
float4x4 meViewMatrix() { return meColumns(meFrame.view[0], meFrame.view[1], meFrame.view[2], meFrame.view[3]); }
float4x4 meProjMatrix() { return meColumns(meFrame.proj[0], meFrame.proj[1], meFrame.proj[2], meFrame.proj[3]); }
float4x4 meViewProjMatrix() { return meColumns(meFrame.viewProj[0], meFrame.viewProj[1], meFrame.viewProj[2], meFrame.viewProj[3]); }
float4x4 meInvViewMatrix() { return meColumns(meFrame.invView[0], meFrame.invView[1], meFrame.invView[2], meFrame.invView[3]); }
float4x4 meInvProjMatrix() { return meColumns(meFrame.invProj[0], meFrame.invProj[1], meFrame.invProj[2], meFrame.invProj[3]); }
float4x4 meInvViewProjMatrix() { return meColumns(meFrame.invViewProj[0], meFrame.invViewProj[1], meFrame.invViewProj[2], meFrame.invViewProj[3]); }
float4x4 mePrevViewProjMatrix() { return meColumns(meFrame.prevViewProj[0], meFrame.prevViewProj[1], meFrame.prevViewProj[2], meFrame.prevViewProj[3]); }
float4x4 meViewProjNoJitterMatrix()
{
    return meColumns(meFrame.viewProjNoJitter[0], meFrame.viewProjNoJitter[1], meFrame.viewProjNoJitter[2], meFrame.viewProjNoJitter[3]);
}

// The camera image is HDR, linear and pre-exposed: lights reach shaders already multiplied by
// meFrame.exposure.x. Emission and unlit colors are not (an emission of 1 shows as white whatever
// the exposure); meExposed() turns a physical luminance (nits) into the image's scale.
float3 meExposed(float3 nits) { return nits * meFrame.exposure.x; }
float meCurrentExposure() { return meFrame.exposure.x; }

// ------------------------------------------------------------------------------ color spaces
float3 meSRGBToLinear(float3 c)
{
    float3 lo = c / 12.92;
    float3 hi = pow((max(c, 0.0) + 0.055) / 1.055, float3(2.4, 2.4, 2.4));
    return select(c <= 0.04045, lo, hi);
}
float3 meLinearToSRGB(float3 c)
{
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055;
    return select(c <= 0.0031308, lo, hi);
}

// ------------------------------------------------------------------------------ the drawn object
// One per instance (SceneInstance in C++). R = Ry(yaw) * Rx(pitch) * Rz(roll), then scale.
struct MEInstance
{
    float3 position;
    float yaw;
    float3 scale;
    float pitch;
    float4 tint;      // linear rgba
    float roll;
    float highlight;  // editor selection glow 0..1
    uint light;       // the light it brings along (me_baselight.slang: MEBaseLight::object)
};

// A normal at length 1; up where there is none: zero, or no number (made in code from a triangle without area). One pixel of such a surface
// would pass it on to everything that gathers normals or light from the picture.
float3 meUnitNormal(float3 n)
{
    const float size2 = dot(n, n);
    return size2 > 0.0 && isfinite(size2) ? n * rsqrt(size2) : float3(0, 1, 0);
}

float3 meRotate(float3 v, float yaw, float pitch, float roll)
{
    float sr = sin(roll), cr = cos(roll);
    v = float3(v.x * cr - v.y * sr, v.x * sr + v.y * cr, v.z);
    float sp = sin(pitch), cp = cos(pitch);
    v = float3(v.x, v.y * cp - v.z * sp, v.y * sp + v.z * cp);
    float sy = sin(yaw), cy = cos(yaw);
    return float3(v.x * cy + v.z * sy, v.y, -v.x * sy + v.z * cy);
}
float3 meUnrotate(float3 v, float yaw, float pitch, float roll)
{
    float sy = sin(yaw), cy = cos(yaw);
    v = float3(v.x * cy - v.z * sy, v.y, v.x * sy + v.z * cy);
    float sp = sin(pitch), cp = cos(pitch);
    v = float3(v.x, v.y * cp + v.z * sp, -v.y * sp + v.z * cp);
    float sr = sin(roll), cr = cos(roll);
    return float3(v.x * cr + v.y * sr, -v.x * sr + v.y * cr, v.z);
}
float3 meSafeScale(float3 s) { return select(abs(s) < 1e-6, float3(1e-6, 1e-6, 1e-6), s); }

// Object <-> world (positions, directions, normals).
float3 meObjectToWorld(MEInstance o, float3 p) { return o.position + meRotate(p * o.scale, o.yaw, o.pitch, o.roll); }
float3 meWorldToObject(MEInstance o, float3 p) { return meUnrotate(p - o.position, o.yaw, o.pitch, o.roll) / meSafeScale(o.scale); }
float3 meObjectToWorldDir(MEInstance o, float3 d) { return meRotate(d * o.scale, o.yaw, o.pitch, o.roll); }
float3 meWorldToObjectDir(MEInstance o, float3 d) { return meUnrotate(d, o.yaw, o.pitch, o.roll) / meSafeScale(o.scale); }
float3 meObjectToWorldNormal(MEInstance o, float3 n) { return meUnitNormal(meRotate(n / meSafeScale(o.scale), o.yaw, o.pitch, o.roll)); }
float3 meWorldToObjectNormal(MEInstance o, float3 n) { return normalize(meUnrotate(n, o.yaw, o.pitch, o.roll) * o.scale); }

float4x4 meModelMatrix(MEInstance o)
{
    float3 x = meRotate(float3(o.scale.x, 0, 0), o.yaw, o.pitch, o.roll);
    float3 y = meRotate(float3(0, o.scale.y, 0), o.yaw, o.pitch, o.roll);
    float3 z = meRotate(float3(0, 0, o.scale.z), o.yaw, o.pitch, o.roll);
    return meColumns(float4(x, 0), float4(y, 0), float4(z, 0), float4(o.position, 1));
}
float4x4 meInverseModelMatrix(MEInstance o)
{
    float3 s = meSafeScale(o.scale);
    // rows of the inverse = rotated axes / scale
    float3 x = meRotate(float3(1, 0, 0), o.yaw, o.pitch, o.roll) / s.x;
    float3 y = meRotate(float3(0, 1, 0), o.yaw, o.pitch, o.roll) / s.y;
    float3 z = meRotate(float3(0, 0, 1), o.yaw, o.pitch, o.roll) / s.z;
    return float4x4(float4(x, -dot(x, o.position)),
                    float4(y, -dot(y, o.position)),
                    float4(z, -dot(z, o.position)),
                    float4(0, 0, 0, 1));
}

// World <-> view <-> clip.
float4 meWorldToClip(float3 p) { return mul(meViewProjMatrix(), float4(p, 1)); }
float3 meWorldToView(float3 p) { return mul(meViewMatrix(), float4(p, 1)).xyz; }
float3 meViewToWorld(float3 p) { return mul(meInvViewMatrix(), float4(p, 1)).xyz; }
float3 meWorldToViewDir(float3 d) { return mul((float3x3)meViewMatrix(), d); }
float3 meViewToWorldDir(float3 d) { return mul((float3x3)meInvViewMatrix(), d); }
float4 meViewToClip(float3 p) { return mul(meProjMatrix(), float4(p, 1)); }
float3 meCameraPosition() { return meFrame.cameraPos.xyz; }
// A position of the render space (what positionWS is: relative to a render origin near the camera)
// in the world, e.g. for textures or noise that must not move when the render origin does.
float3 meAbsoluteWorld(float3 positionWS) { return positionWS + meFrame.origin.xyz; }

// Depth buffer values (1 = near plane, 0 = far plane: me_depth.slang) -> distance from the camera plane in world units for a raw depth.
float meLinearEyeDepth(float rawDepth)
{
    float4 v = mul(meInvProjMatrix(), float4(0, 0, rawDepth, 1));
    return abs(v.z / v.w);
}

// World position of the pixel at uv with a raw depth (reconstructed from the camera matrices).
float3 meWorldPositionFromDepth(float2 uv, float rawDepth)
{
    float4 clip = float4(uv.x * 2.0 - 1.0, uv.y * 2.0 - 1.0, rawDepth, 1.0);
    float4 world = mul(meInvViewProjMatrix(), clip);
    return world.xyz / world.w;
}
// Direction from a world position towards the camera (normalized).
float3 meViewDirection(float3 positionWS)
{
    return meFrame.cameraPos.w > 0.5 ? -meFrame.cameraDir.xyz : normalize(meFrame.cameraPos.xyz - positionWS);
}

// ------------------------------------------------------------------------------ graph inputs
// Everything a shader graph can read about the current vertex / pixel (both stages; in the
// vertex stage the screen position comes from the clip position, tangents are approximate).
struct MEGraphInput
{
    float3 positionOS;
    float3 positionWS;
    float3 normalOS;
    float3 normalWS;
    float3 tangentOS;
    float3 tangentWS;
    float3 bitangentOS;
    float3 bitangentWS;
    float3 bindPositionOS; // the vertex before skinning (object space; = positionOS for static meshes)
    float3 bindNormalOS;
    float3 viewDirWS;    // normalized, towards the camera
    float3 viewVectorWS; // camera position - position (not normalized)
    float4 uv0;
    float2 lightUv;      // the mesh's second uv: the place in the object's lightmap (0..1)
    float4 vertexColor;  // the mesh's vertex color (linear)
    float4 color;        // vertex color * the entity's tint (linear): what the default material shows
    float4 clipPos;
    float4 screenPos;    // xy = 0..1 (0,0 = bottom left), z = depth, w = 1
    float4 pixelPos;     // xy = pixel coordinates (0,0 = top left)
    bool frontFace;
    uint instanceId;
    uint vertexId;
    MEInstance instance;
};

// A tangent frame without mesh tangents: any vector perpendicular to the normal.
float3 meFallbackTangent(float3 n)
{
    float3 t = abs(n.y) < 0.999 ? cross(float3(0, 1, 0), n) : cross(n, float3(1, 0, 0));
    return normalize(t);
}

// Per-pixel tangent frame from screen-space derivatives of position and uv
// (C. Schueler, "Followup: Normal Mapping Without Precomputed Tangents"). Fragment stage only.
// t: where U grows; b: towards the top of the image, where V falls (normal maps have green up).
void meCotangentFrame(float3 n, float3 p, float2 uv, out float3 t, out float3 b)
{
    float3 dp1 = ddx(p);
    float3 dp2 = ddy(p);
    float2 duv1 = ddx(uv);
    float2 duv2 = ddy(uv);
    float3 dp2perp = cross(dp2, n);
    float3 dp1perp = cross(n, dp1);
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    // T and B are the gradients of U and V times dot(dp1, dp2perp), which is negative where the screen's y goes down
    float side = dot(dp1, dp2perp) < 0.0 ? -1.0 : 1.0;
    float invmax = side * rsqrt(max(max(dot(T, T), dot(B, B)), 1e-20));
    t = T * invmax;
    b = B * -invmax;
    if (dot(t, t) < 1e-8)
    {
        t = meFallbackTangent(n);
        b = cross(n, t);
    }
}
