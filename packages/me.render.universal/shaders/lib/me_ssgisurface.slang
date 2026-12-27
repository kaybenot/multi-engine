// What the trace of screen-space global illumination asks about the surface of a sample, packed into 8 bytes: written by
// csSsgiSurfaces, read by csSsgiTrace (ssgi.slang) and by the memory of light (ssgimemory.slang).
#pragma once
#include "me_screen.slang"

static const int SSGI_SURFACE_MIPS = 4;  // = kSurfaceMips in ScreenSpaceGI.cpp

struct SsgiSurface
{
    float3 normal;  // view space; 0: unknown
    float2 moved;   // where it was last frame, against where it is now (uv)
    float valid;    // 0..1: how sure its light in last frame's color is
    bool moving;    // it lies on a moving object
    bool complete;  // its base light is complete (a lightmap)
};

// Two half floats in one number. Slang's f32tof16 and f16tof32 make SPIR-V that needs 16-bit types, which not every card has.
uint ssgiPackHalves(float2 v)
{
    __target_switch
    {
    case spirv: return spirv_asm { result: $$uint = OpExtInst glsl450 PackHalf2x16 $v };
    default: return (f32tof16(v.x) & 0xFFFFu) | (f32tof16(v.y) << 16);
    }
}
float2 ssgiUnpackHalves(uint v)
{
    __target_switch
    {
    case spirv: return spirv_asm { result: $$float2 = OpExtInst glsl450 UnpackHalf2x16 $v };
    default: return float2(f16tof32(v & 0xFFFFu), f16tof32(v >> 16));
    }
}

uint4 ssgiPackSurface(SsgiSurface s)
{
    const bool hasNormal = dot(s.normal, s.normal) > 0.5;
    const uint2 oct = uint2(round((hasNormal ? meOctEncode(s.normal) : float2(0.5, 0.5)) * 4094.0));  // (even: the axes are exact)
    const uint flags = (s.moving ? 1u : 0u) | (hasNormal ? 2u : 0u) | (s.complete ? 4u : 0u);
    const uint moved = ssgiPackHalves(clamp(s.moved, -4.0, 4.0));
    return uint4(moved & 0xFFFFu, moved >> 16, (oct.x << 4) | uint(round(s.valid * 15.0)),
                 (oct.y << 4) | flags);
}

SsgiSurface ssgiUnpackSurface(uint4 p)
{
    SsgiSurface s;
    s.moved = ssgiUnpackHalves(p.x | (p.y << 16));
    s.valid = float(p.z & 15u) / 15.0;
    s.moving = (p.w & 1u) != 0u;
    s.complete = (p.w & 4u) != 0u;
    s.normal = (p.w & 2u) != 0u ? meOctDecode(float2(uint2(p.z, p.w) >> 4) / 4094.0) : float3(0, 0, 0);
    return s;
}
