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

#if ME_TIER_COMPAT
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
