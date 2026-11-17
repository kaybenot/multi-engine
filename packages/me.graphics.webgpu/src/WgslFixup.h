#pragma once
// What the WebGPU backend does to the WGSL Slang writes before Dawn sees it, and what it learns from
// it (the resources each shader uses: bind group layouts are made from them, see WebGpuDevice.cpp).
//
// The fixes, all because the engine's shaders are written for Vulkan semantics (docs/design/rhi.md):
//  - bindings: Slang gives the sampler of a combined texture + sampler at RHI binding b the binding
//    b + 1, which collides with the next resource. Every RHI binding b becomes 2b; the sampler of a
//    combined one at b becomes 2b + 1.
//  - push constants: var<immediate> (at most 64 bytes in Dawn, the engine pushes up to 128) becomes a
//    uniform buffer in group 0 at binding kPushBinding, bound with a dynamic offset per draw.
//  - clip space: Vulkan's y points down, WebGPU's up: every @vertex function negates the y of the
//    position it returns (the framebuffer then sees what Vulkan sees, winding included).
//  - @interpolate on members of structs that are not stage inputs / outputs (WGSL refuses them),
//    textureSample in a module without a fragment stage (textureSampleLevel at mip 0), derivatives in
//    non-uniform control flow (allowed in SPIR-V: the WGSL diagnostic is turned off).
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <webgpu/webgpu.h>

namespace me::webgpu {

/// Where push constants are (group 0; outside the 2b / 2b + 1 range of RHI bindings).
inline constexpr uint32_t kPushGroup = 0;
inline constexpr uint32_t kPushBinding = 999;

/// One resource a shader module declares (after the binding fix).
struct WgslResource {
    enum class Kind : uint8_t {
        UniformBuffer,
        StorageBuffer,          // read_write
        ReadOnlyStorageBuffer,
        Sampler,
        ComparisonSampler,
        Texture,                // texture_1d / 2d / 2d_array / 3d / cube / cube_array / multisampled_2d
        DepthTexture,           // texture_depth_*
        StorageTexture,
        Push,                   // the push constant block (uniform, group kPushGroup, binding kPushBinding)
    };
    uint32_t group = 0;
    uint32_t binding = 0;     // WGSL binding (2b, or 2b + 1 for the sampler of a combined one)
    uint32_t rhiBinding = 0;  // the binding of the RHI set layout
    Kind kind = Kind::UniformBuffer;
    bool combinedSampler = false;  // the sampler half of a combined texture + sampler
    bool multisampled = false;
    WGPUTextureViewDimension dimension = WGPUTextureViewDimension_2D;
    WGPUTextureSampleType sampleType = WGPUTextureSampleType_Float;  // f32 / u32 / i32 textures
    WGPUTextureFormat storageFormat = WGPUTextureFormat_Undefined;
    WGPUStorageTextureAccess access = WGPUStorageTextureAccess_WriteOnly;
    std::string name;
};

/// A WGSL module ready for Dawn: the fixed code and the resources it uses.
struct WgslModule {
    std::string code;
    std::vector<WgslResource> resources;
    bool vertex = false, fragment = false, compute = false;  // which stages have entry points
};

/// Applies the fixes above to Slang's WGSL output. False (and `error`) when the code is not what the
/// fixes expect.
bool fixupWgsl(std::string_view slangWgsl, WgslModule& out, std::string* error);

}  // namespace me::webgpu
