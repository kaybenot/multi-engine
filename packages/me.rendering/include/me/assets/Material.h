#pragma once
// Materials, compiled shaders and textures as the game loads them.
//
//   Assets/Foo.shadergraph   shader graph (JSON, edited in the editor's Shader Graph window)
//      -> Library/Imported/<id>.shader   CompiledShader: SPIR-V + property list + render state
//   Assets/Foo.mat           MaterialFile (JSON): a shader graph + values for its properties
//   Assets/Foo.png           texture source
//      -> Library/Imported/<id>.tex      TextureData: compressed blocks (or plain texels) with mipmaps (Texture.h)
//
// Like meshes, shader graphs and textures are converted in the editor only: games never compile
// shaders or decode PNGs at run time. A Model component points at a .mat (or directly at a
// .shadergraph, which then uses its default values).
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Texture.h"

namespace me {

// ------------------------------------------------------------------------------------------------
// Compiled shader

enum class ShaderPropertyType : uint8_t { Float, Vector2, Vector3, Vector4, Color, Int, Bool, Texture2D };
// What an unassigned texture property samples.
enum class TextureDefault : uint8_t { White, Black, Gray, Normal };
enum class SamplerFilter : uint8_t { Point, Linear, Trilinear };
enum class SamplerWrap : uint8_t { Repeat, Clamp, Mirror };

struct ShaderProperty {
    std::string name;       // shown in the material inspector
    std::string reference;  // identifier in the shader and key in .mat files (e.g. "_BaseColor")
    ShaderPropertyType type = ShaderPropertyType::Float;
    std::array<float, 4> value{0, 0, 0, 0};  // default (colors: sRGB unless hdr)
    bool hdr = false;                        // Color: stored linear, may exceed 1
    bool slider = false;                     // Float: shown as a slider in [rangeMin, rangeMax]
    float rangeMin = 0.0f;
    float rangeMax = 1.0f;
    bool exposed = true;  // false: internal (e.g. a texture picked directly on a graph node)
    // Texture2D
    AssetId texture = 0;
    TextureDefault textureDefault = TextureDefault::White;
    SamplerFilter filter = SamplerFilter::Trilinear;
    SamplerWrap wrap = SamplerWrap::Repeat;
    // Layout: every property owns one float4 of the material block at `offset` (textures put
    // their texel size there: 1/width, 1/height, width, height). Textures are bound at `slot`.
    uint32_t offset = 0;
    int32_t slot = -1;
};

enum class BlendMode : uint8_t { Alpha, Premultiply, Additive, Multiply };
enum class CullMode : uint8_t { Back, Front, Off };
enum class DepthTest : uint8_t { LessEqual, Less, Equal, GreaterEqual, Greater, NotEqual, Always, Never };

// What a lit surface is made of beyond the standard metallic material (me_surface_types.slang, docs/design/material-types.md).
enum class SurfaceType : uint8_t {
    Standard = 0,
    Skin = 1,       // light spreads under the surface and shines through thin parts
    Leaves = 2,     // light shines through from the other side: leaves, grass, paper, curtains
    ClearCoat = 3,  // a layer of lacquer over the surface: car paint, varnished wood
    Cloth = 4,      // fibers catch the light at the edges: velvet, wool, felt
    Glass = 5,      // shows what is behind it, bent, blurred and colored; always transparent
};
inline constexpr int kSurfaceTypeCount = 6;

struct ShaderRenderState {
    bool transparent = false;  // drawn after opaque geometry, sorted back to front, blended
    BlendMode blend = BlendMode::Alpha;
    CullMode cull = CullMode::Back;
    bool depthWrite = true;
    DepthTest depthTest = DepthTest::LessEqual;
    bool alphaClip = false;
    int32_t queue = 0;  // draw order inside opaque / transparent (lower first)
    bool vertexOffset = false;  // the graph moves vertices (wind, waves): cached shadows of it are re-rendered
    // A full-screen shader (Shader Graph material "Full Screen"): no mesh, it draws one triangle
    // over the whole target and reads the pass's Blit Source / Scene Depth (renderer features).
    bool fullScreen = false;
    // Where the vertices come from (ShaderVertexSource): meshes, or particles of a visual effect
    // (package me.vfx: the VFX Graph compiles its outputs into shaders like this one).
    uint8_t vertexSource = 0;
    // The shader takes its property values from the material block its instance points to, so one draw can cover
    // several materials of it (docs/design/draw-call-batching.md). False in files compiled before that.
    bool instancedMaterials = false;
    // The shader reads the vertex before skinning (the Position and Normal nodes in bind pose). True when not known.
    bool bindPose = true;
    SurfaceType surface = SurfaceType::Standard;
    // A relief from a height map cuts the surface at its outline (the Shader Graph node Parallax Occlusion Mapping,
    // docs/design/parallax-relief.md). The renderer drops it where the quality level or the material (kSilhouettesReference) says so.
    bool silhouettes = false;

    // Pixels are left out, by the alpha or by the outline of a relief: psShadow does it in shadow maps and the depth prepass.
    bool clips() const { return alphaClip || silhouettes; }
};

// ShaderRenderState::vertexSource
enum class ShaderVertexSource : uint8_t {
    Mesh = 0,           // mesh vertices + one SceneInstance per instance (shader graphs)
    ParticleQuad = 1,   // no vertex buffers: 6 vertices (a quad) per particle, read from the effect's buffers
    ParticleMesh = 2,   // a mesh's vertices, one instance per particle
    ParticleStrip = 3,  // no vertex buffers: a ribbon (6 vertices per segment) through each particle's trail
};

struct CompiledShader {
    std::string name;
    ShaderRenderState state;
    std::vector<ShaderProperty> properties;
    uint32_t uniformBytes = 16;  // size of the material block (multiple of 16)
    uint32_t textureCount = 0;
    std::vector<uint32_t> vertexSpirv;    // entry point "vsMain"
    std::vector<uint32_t> fragmentSpirv;  // entry point "psMain"
    std::vector<uint32_t> shadowSpirv;    // entry point "psShadow": the clip in shadow maps (graphs that clip only: ShaderRenderState::clips)
    /// The same stages for the renderer's Compat tier (SPIR-V 1.3, compiled with ME_TIER_COMPAT=1,
    /// docs/design/rhi.md). Empty in files compiled before the tier existed: reimport them.
    std::vector<uint32_t> compatVertexSpirv, compatFragmentSpirv, compatShadowSpirv;
    /// The same stages for WebGPU: WGSL text in 32-bit words, zero-padded (compiled with
    /// ME_TIER_COMPAT=1 and ME_BACKEND_WEBGPU=1). Empty in files compiled before WebGPU existed.
    std::vector<uint32_t> wgslVertex, wgslFragment, wgslShadow;
    /// Entry point "psGBuffer": the lit surface written into a G-buffer instead of being lit (lit opaque mesh graphs
    /// only; what a deferred lighting path draws them with, shaders/lib/me_gbuffer.slang). Empty: the shader is always
    /// lit forward. Per tier and backend like the stages above; files compiled before it have none (reimport them).
    std::vector<uint32_t> gbufferSpirv, compatGBufferSpirv, wgslGBuffer;

    /// The Full tier's stages with the textures taken from the renderer's table of all materials' textures instead of
    /// a set per material (compiled with ME_TEXTURE_TABLE=1; mesh graphs with textures only). What a device with
    /// rhi::Caps::resourceTables draws with: materials with different textures then share a draw.
    std::vector<uint32_t> tableVertexSpirv, tableFragmentSpirv, tableShadowSpirv, tableGBufferSpirv;
    bool textureTable = false;  ///< useTextureTable() was called: the stages in use read the table (not stored)

    /// Makes the stages that read the texture table the ones the renderer uses. False when there are none.
    bool useTextureTable() {
        if (tableVertexSpirv.empty() || tableFragmentSpirv.empty()) return false;
        vertexSpirv = std::move(tableVertexSpirv);
        fragmentSpirv = std::move(tableFragmentSpirv);
        shadowSpirv = std::move(tableShadowSpirv);
        gbufferSpirv = std::move(tableGBufferSpirv);
        tableVertexSpirv.clear();
        tableFragmentSpirv.clear();
        tableShadowSpirv.clear();
        tableGBufferSpirv.clear();
        textureTable = true;
        return true;
    }

    /// Makes the WebGPU stages the ones the renderer uses (on a WebGPU device). False when there are none.
    bool useWebGpuStages() {
        if (wgslVertex.empty() || wgslFragment.empty()) return false;
        vertexSpirv = std::move(wgslVertex);
        fragmentSpirv = std::move(wgslFragment);
        shadowSpirv = std::move(wgslShadow);
        gbufferSpirv = std::move(wgslGBuffer);
        wgslVertex.clear();
        wgslFragment.clear();
        wgslShadow.clear();
        wgslGBuffer.clear();
        return true;
    }

    /// Makes the Compat stages the ones the renderer uses (on a Compat device). False when there are
    /// none (the shader then cannot be drawn there).
    bool useCompatStages() {
        if (compatVertexSpirv.empty() || compatFragmentSpirv.empty()) return false;
        vertexSpirv = std::move(compatVertexSpirv);
        fragmentSpirv = std::move(compatFragmentSpirv);
        shadowSpirv = std::move(compatShadowSpirv);
        gbufferSpirv = std::move(compatGBufferSpirv);
        compatVertexSpirv.clear();
        compatFragmentSpirv.clear();
        compatShadowSpirv.clear();
        compatGBufferSpirv.clear();
        return true;
    }

    const ShaderProperty* find(const std::string& reference) const {
        for (const ShaderProperty& p : properties)
            if (p.reference == reference) return &p;
        return nullptr;
    }
};

inline constexpr uint32_t kMaxMaterialTextures = 16;
inline constexpr uint32_t kMaxMaterialBytes = 2048;  // 128 properties
// Hidden property of shader graphs (not full-screen ones) that the renderer fills with the material's
// handle: per-entity values (component MaterialValues) are used only by the material they were made for.
inline constexpr const char* kMaterialIdReference = "_MEMaterialId";
// Hidden properties of shader graphs with textures: where the textures of slots 0-3, 4-7, ... are in the renderer's
// texture table (CompiledShader::tableVertexSpirv; the reference is this + the number of the group of four).
inline constexpr const char* kTextureIndicesReference = "_METextures";

// The property of a relief's silhouettes (Bool), linked to the node's input: a material that has 0 there is drawn with a shader
// without them.
inline constexpr const char* kSilhouettesReference = "_Silhouettes";

bool writeCompiledShader(const std::filesystem::path& path, const CompiledShader& shader, std::string* error = nullptr);
bool readCompiledShader(const std::filesystem::path& path, CompiledShader& shader, std::string* error = nullptr);
// The same in memory (a compiled shader inside another file, e.g. a visual effect's outputs).
std::vector<uint8_t> serializeCompiledShader(const CompiledShader& shader);
bool deserializeCompiledShader(const uint8_t* data, size_t size, CompiledShader& shader, std::string* error = nullptr);

// ------------------------------------------------------------------------------------------------
// Material (.mat): a shader graph and values for some of its properties (the rest keep the
// graph's defaults). Values are keyed by the property's reference name, so they survive
// reordering properties in the graph.

struct MaterialFile {
    AssetId shader = 0;
    std::map<std::string, std::array<float, 4>> values;
    std::map<std::string, AssetId> textures;
    /// When its pipeline is not compiled yet during gameplay (docs/design/pipeline-cache.md): 0 the
    /// project's policy, 1 wait (compile now), 2 skip (not drawn until compiled). .mat "missingPipeline".
    uint8_t missingPipeline = 0;
};

// Built-in materials: reserved asset ids (never files), shown in material pickers like read-only assets.
//   DefaultLit: what a new Model has. Every part of an imported model is drawn with the material its importer made
//               for it; parts without one, built-in meshes and meshes without parts get the engine's default lit
//               material (vertex colors x tint).
// A Model's material of 0 means "none": it is drawn with the error material (a magenta checker).
enum class BuiltinMaterial : uint64_t {
    DefaultLit = 0x4D45'0001'0000'0001ull,
};
const char* builtinMaterialName(uint64_t assetId);  // "Default Lit", ...; nullptr when it is not one

bool readMaterialFile(const std::filesystem::path& path, MaterialFile& out, std::string* error = nullptr);
bool writeMaterialFile(const std::filesystem::path& path, const MaterialFile& material, std::string* error = nullptr);

// The material block for `shader`: defaults, overridden by `material` (may be null). Colors are
// converted from sRGB to linear here; texture texel sizes are left at zero (the renderer
// writes them when it binds the textures).
void buildMaterialBlock(const CompiledShader& shader, const MaterialFile* material, std::vector<uint8_t>& out);
// A value as written in a .mat file -> as the shader reads it (colors to linear, booleans 0/1, integers rounded).
std::array<float, 4> shaderValue(const ShaderProperty& property, std::array<float, 4> value);
// The texture each slot uses (0 = the property's default texture).
void materialTextures(const CompiledShader& shader, const MaterialFile* material, std::vector<AssetId>& outBySlot);

const char* propertyTypeName(ShaderPropertyType type);

}  // namespace me
