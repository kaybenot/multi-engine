#pragma once
// Where a material samples a texture, worked out on the CPU: runs the compiled fragment shader of a shader graph for one
// point of a surface until it reads the texture, and tells the UV it reads there. So whatever moves the UVs (tiling,
// scrolling, twirls, a curved screen, code of a Custom Function) is followed without a second description of it.
// Used for the pointer on UI drawn into render textures (package me.ui, docs/design/game-ui-stage6.md).
//
// What runs is the SPIR-V of the Compat tier (CompiledShader::compatFragmentSpirv), which every compiled graph has.
// Not known here: the neighboring pixels (derivatives are 0) and the pictures of the other textures (the caller says what
// they read as). No GPU, no renderer: me.render.universal's MaterialSystem::surfaceUv puts the inputs together.
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "me/core/Export.h"

namespace me {

// What the shader gets at the point: the varyings by location (MEVaryings in shaders/lib/me_graph_main.slang) and the two
// uniform blocks it may read. Other buffers (lights, shadows) read as zeros.
struct ShaderTraceInput {
    static constexpr size_t kLocations = 16;
    std::array<std::array<float, 4>, kLocations> varyings{};
    std::array<float, 4> fragCoord{};
    bool frontFace = true;
    std::span<const uint8_t> frame;     // set 0, binding 0 (MEFrame)
    std::span<const uint8_t> material;  // set 0, binding 1 (the material's block)
    std::span<const std::array<float, 4>> textures;  // per slot: the color every sample of it gives (missing: 0.5)
};

class ME_EXPORT ShaderTrace {
public:
    // nullptr (and why): not SPIR-V, or something this does not run (64-bit numbers, several fragment entry points).
    static std::shared_ptr<const ShaderTrace> make(std::span<const uint32_t> spirv, std::string* error = nullptr);

    // The UV of the first sample of one of the material's textures in `slots` (bit k: slot k), and its slot. False when the
    // point is discarded before, the shader samples none of them there, or the UV hangs on something not known here.
    bool sampledAt(uint32_t slots, const ShaderTraceInput& in, float uv[2], uint32_t* slot = nullptr) const;

private:
    ShaderTrace() = default;
    struct Type {
        enum Kind : uint8_t { None, Void, Bool, Int, Float, Vector, Matrix, Array, RuntimeArray, Struct, Pointer, Image } kind = None;
        uint32_t words = 0;        // of a value: components one after another
        uint32_t element = 0;      // vector, matrix, arrays: the type of one; pointer: what it points to
        uint32_t count = 0;
        uint32_t stride = 0;       // arrays in buffers: bytes
        std::vector<uint32_t> members, offsets;  // struct; offsets in buffers: bytes
    };
    struct Input {  // a variable the pipeline fills
        uint32_t at = 0, words = 0;
        int32_t location = -1, builtin = -1;
    };
    class Run;

    std::vector<uint32_t> code_;
    std::vector<Type> types_;        // by id
    std::vector<uint32_t> typeOf_;   // by id: the type of a result
    std::vector<uint32_t> place_;    // by id: its first word in the values
    std::vector<uint32_t> labels_;   // by id: where a block or a function starts
    std::vector<uint32_t> start_;    // the values before the shader runs: constants, addresses of variables
    std::vector<Input> inputs_;
    uint32_t memory_ = 0;            // words of the shader's variables
    uint32_t glsl_ = 0;              // id of the GLSL.std.450 instructions
    uint32_t entry_ = 0;             // the entry point's function
};

/// The textures of a material (set 1; bit k: slot k) that a shader reads at a level of detail of its own choice, or texel by
/// texel, not at the one the size on the screen asks for. SPIR-V of any stage.
ME_EXPORT uint32_t texturesAtNamedLevels(std::span<const uint32_t> spirv);

}  // namespace me
