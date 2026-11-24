// Multi Engine shader library: what differs between the renderer's tiers (docs/design/rhi.md).
//
// Every engine shader, shader graph and VFX graph is compiled twice: for the Full tier and, with
// ME_TIER_COMPAT=1, for the Compat tier (SPIR-V 1.3, Vulkan 1.1 devices). Code that only works on
// one of them checks ME_TIER_COMPAT:
//   #if ME_TIER_COMPAT
//       ... the Compat form ...
//   #else
//       ... the Full form ...
//   #endif
#pragma once

#ifndef ME_TIER_COMPAT
#define ME_TIER_COMPAT 0
#endif
// WebGPU (WGSL, always the Compat tier): ME_BACKEND_WEBGPU=1.
#ifndef ME_BACKEND_WEBGPU
#define ME_BACKEND_WEBGPU 0
#endif

// A storage texture the shader only writes (with .Store(coord, value), never tex[coord] = value):
// WGSL has read_write storage textures only for a few 32-bit formats, write-only ones for all.
//   [[vk::binding(1, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
#if ME_BACKEND_WEBGPU
#define ME_WRITE_TEXTURE(T) W##T
#else
#define ME_WRITE_TEXTURE(T) RW##T
#endif

// A texel fetch (Load) on a combined texture + sampler (Sampler2D, Sampler2DArray, Sampler3D):
//   ME_LOAD(tex, int3(x, y, mip))       ME_LOAD(tex, int4(x, y, layer or z, mip))
// Slang's WGSL output of Load on a combined sampler is wrong, so WebGPU samples the texel's
// center at that mip instead (the same value: no filtering happens exactly at a texel center).
// The sampling stays at the call (only the coordinate comes from a function): WebGPU pairs every
// texture with every sampler a function samples it with, across all its calls, so one shared
// sampling function would pair a depth texture with the filtering sampler of another texture
// (an invalid pipeline). `c` is evaluated twice.
#if ME_BACKEND_WEBGPU
float2 meLoadCoord(Sampler2D<float4> t, int3 c)
{
    uint w, h, levels;
    t.GetDimensions(uint(c.z), w, h, levels);
    return (float2(c.xy) + 0.5) / float2(w, h);
}
float3 meLoadCoord(Sampler2DArray<float4> t, int4 c)
{
    uint w, h, layers, levels;
    t.GetDimensions(uint(c.w), w, h, layers, levels);
    return float3((float2(c.xy) + 0.5) / float2(w, h), float(c.z));
}
float3 meLoadCoord(Sampler3D<float4> t, int4 c)
{
    uint w, h, d, levels;
    t.GetDimensions(uint(c.w), w, h, d, levels);
    return (float3(c.xyz) + 0.5) / float3(w, h, d);
}
float meLoadLevel(int3 c) { return float(c.z); }
float meLoadLevel(int4 c) { return float(c.w); }
#define ME_LOAD(t, c) (t).SampleLevel(meLoadCoord(t, c), meLoadLevel(c))
#else
#define ME_LOAD(t, c) t.Load(c)
#endif

// A multisampled texture read with Load(pixel, sample): WGSL has no combined multisampled sampler.
#if ME_BACKEND_WEBGPU
#define ME_MS_TEXTURE(T) Texture2DMS<T>
#else
#define ME_MS_TEXTURE(T) Sampler2DMS<T>
#endif

// A depth texture sampled with a comparison sampler (shadow maps): WGSL needs a depth texture type
// there (texture_depth_*), SPIR-V keeps the plain one.
#if ME_BACKEND_WEBGPU
#define ME_DEPTH_TEXTURE(T) Depth##T
#else
#define ME_DEPTH_TEXTURE(T) T<float>
#endif

#if ME_TIER_COMPAT && !ME_BACKEND_WEBGPU
// Screen-space derivatives as the SPIR-V 1.0 instructions: Slang's own ddx / ddy / fwidth raise a
// fragment shader's SPIR-V version to 1.4, which a Vulkan 1.1 device cannot load.
T meDdx<T : __BuiltinFloatingPointType>(T v) { return spirv_asm { result:$$T = OpDPdx $v }; }
vector<T, N> meDdx<T : __BuiltinFloatingPointType, let N : int>(vector<T, N> v) { return spirv_asm { result:$$vector<T, N> = OpDPdx $v }; }
T meDdy<T : __BuiltinFloatingPointType>(T v) { return spirv_asm { result:$$T = OpDPdy $v }; }
vector<T, N> meDdy<T : __BuiltinFloatingPointType, let N : int>(vector<T, N> v) { return spirv_asm { result:$$vector<T, N> = OpDPdy $v }; }
T meFwidth<T : __BuiltinFloatingPointType>(T v) { return spirv_asm { result:$$T = OpFwidth $v }; }
vector<T, N> meFwidth<T : __BuiltinFloatingPointType, let N : int>(vector<T, N> v) { return spirv_asm { result:$$vector<T, N> = OpFwidth $v }; }
#define ddx(x) meDdx(x)
#define ddy(x) meDdy(x)
#define fwidth(x) meFwidth(x)
#endif
