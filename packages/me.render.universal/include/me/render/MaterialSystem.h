#pragma once
// The third layer of the scene renderer (me/render/SceneRenderer.h): materials. A material is a shader (the
// layer below), a block of property values and the textures of its slots; the ones of .mat / .shadergraph
// assets are made on first use and dropped when the asset changes, previews make their own. It knows which
// pipeline of its shader a material draws with; it knows nothing about frames.
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/PipelineCache.h"

namespace me::render {

class SurfaceUv;
class SurfaceCamera;

/// What a material looks like to rays through the scene (MaterialSystem::materialLook): its constants and where its textures
/// are, found by the names of its properties; what its graph computes in between is not followed.
struct MaterialLook {
    float baseColor[3] = {1, 1, 1};  // linear, multiplied by baseMap
    float emission[3] = {0, 0, 0};   // as materials add it (display-referred), multiplied by emissionMap
    uint32_t baseMap = 0;            // place in the texture table + 1; 0: none
    uint32_t emissionMap = 0;
    float smoothness = 0.5f;
    float cutoff = 0.5f;             // clip: of baseMap's alpha
    bool vertexColor = false;        // multiplied by the vertices' color
    bool twoSided = false, transparent = false, clip = false;
};

class MaterialSystem : public PipelineCache {
public:
    // The error material (error.slang: a magenta checker, unlit): what materialFor() gives for 0 and for broken
    // assets, and what the error mesh is drawn with.
    MaterialHandle errorMaterial() const { return errorMaterial_; }
    // The ghost material (ghost.slang): a see-through, unlit copy of a mesh in the item's tint, its alpha the
    // opacity, brighter at the silhouette (Animation Studio's onion skin). 0 if its shader did not load.
    MaterialHandle ghostMaterial() const { return ghostMaterial_; }
    // Material of a .mat / .shadergraph asset (loaded on first use). BuiltinMaterial::DefaultLit is the default
    // material (0); 0 and a missing or broken asset give the error material: never a silent default, and a broken
    // material never stops the scene from drawing.
    MaterialHandle materialFor(uint64_t assetId);
    // Why the last attempt to load this material failed ("" if it did not; "no material" for 0).
    std::string materialError(uint64_t assetId) const;

    // Materials that are not assets (shader graph / material previews): `shader` from createShader(), values as
    // in a .mat file.
    void destroyShader(ShaderHandle shader);
    MaterialHandle createMaterial(ShaderHandle shader, const MaterialFile& values);
    void updateMaterial(MaterialHandle material, const MaterialFile& values);  // textures by asset id
    void destroyMaterial(MaterialHandle material);
    // A material of one's own with the shader and values of a .mat / .shadergraph asset (0 if the
    // asset cannot be loaded), and changing one property of it (colors as written in .mat files).
    MaterialHandle createMaterialFrom(uint64_t assetId);
    void setMaterialValue(MaterialHandle material, const std::string& reference, std::array<float, 4> value);
    // Appends the material's block (float4s) with an entity's values (MaterialValues) changed. False (nothing
    // appended) when its shader does not read per-entity values or none of them is a property of it.
    // The material must have been prepared this frame (useMaterial).
    bool appendValueBlock(MaterialHandle material, const MaterialValues& values, std::vector<float>& out) const;

    /// The material an entity is drawn with: the given one, or one like it with the textures of the entity's values
    /// (MaterialValues) in its slots, shared by all entities with the same textures. A texture that is still being read
    /// counts as not set. Made on first use, dropped when nothing used it for a while (dropUnusedTextured).
    MaterialHandle texturedMaterial(MaterialHandle material, const MaterialValues& values);
    size_t texturedMaterials() const { return textured_.size(); }  ///< how many of them there are

    // A built-in full-screen effect as a material (FullScreenPass "effect"), and its shader (for
    // materials of one's own with other values).
    MaterialHandle builtinEffect(BuiltinEffect effect) const;
    ShaderHandle builtinEffectShader(BuiltinEffect effect) const { return builtinShaders_[static_cast<size_t>(effect)]; }
    bool isFullScreen(MaterialHandle material) const;   // a Full Screen shader (renderer features only)
    bool isTransparent(MaterialHandle material) const;  // blends with what is behind it
    bool isTwoSided(MaterialHandle material) const;     // also draws the back of triangles
    // Whether one of the material's texture slots has this texture (its own value or its shader's default).
    // `twoSided`: it also draws the back of triangles.
    bool materialShows(MaterialHandle material, uint64_t textureAsset, bool* twoSided = nullptr) const;
    /// Where the material shows this texture on a mesh drawn with `instance` (world space) and the entity's own `values`
    /// (their textures: pass texturedMaterial()'s). nullptr when it does not have the texture, or its shader cannot be
    /// followed (me/render/SurfaceUv.h).
    std::shared_ptr<const SurfaceUv> surfaceUv(MaterialHandle material, uint64_t texture, const SceneInstance& instance, const MaterialValues* values = nullptr);
    // Pipeline of a material for the given targets (cached). For full-screen materials `depth` is
    // ignored. depthTest / depthWrite / cull: -1 = the material's. samples: of the targets (MSAA).
    rhi::Pipeline pipelineFor(MaterialHandle material, rhi::Format color, rhi::Format depth, int depthTest = -1, int depthWrite = -1, int cull = -1,
                           uint32_t samples = 1);
    /// The depth-only pipeline a material casts shadows with ({}: it casts none, or the pipeline is not there yet).
    rhi::Pipeline shadowPipelineForMaterial(MaterialHandle material) {
        return material < materials_.size() ? shadowPipelineFor(materials_[material].shader) : rhi::Pipeline{};
    }
    /// Set 1 of a material: its textures ({} until a frame that uses the material has prepared it: useMaterial).
    /// Materials with the same textures share one. Shader graphs' mesh materials read their textures from textureTable()
    /// instead, where there is one.
    rhi::ResourceSet materialTextureSet(MaterialHandle material) const {
        return material < materials_.size() ? materials_[material].textures : rhi::ResourceSet{};
    }
    /// Whether the pipelines of a material read textureTable(): bind it as set 3 with them.
    bool usesTextureTable(MaterialHandle material) const {
        return material < materials_.size() && shaders_[materials_[material].shader].meta->textureTable;
    }
    /// Set 3 of pipelineLayout(): the textures of all materials in one array (docs/design/draw-call-batching.md). {} without
    /// rhi::Caps::resourceTables. Another one after it grew: ask while recording.
    rhi::ResourceSet textureTable() const;
    /// What a material looks like to rays (`values`: the entity's own). While recording passes: it prepares the material.
    MaterialLook materialLook(MaterialHandle material, const MaterialValues* values = nullptr);

protected:
    MaterialSystem() = default;
    ~MaterialSystem() = default;

    struct GpuMaterial {
        ShaderHandle shader = 0;          // what it is drawn with: `base`, or its form without silhouettes (chooseForm)
        ShaderHandle base = 0;            // its own shader
        uint8_t missingPipeline = 0;      // MaterialFile::missingPipeline (0: the renderer's policy)
        MaterialFile values;
        std::vector<uint8_t> block;       // property values (texel sizes filled in)
        rhi::ResourceSet textures = {};   // set 1: shared by the materials with these textures (textureSets_)
        uint64_t textureKey = 0;          // of textures
        std::vector<uint32_t> places;     // its textures in the texture table
        uint64_t asset = 0;               // 0: default or transient
        uint64_t version = 0;             // of its values: another number whenever they are set
        bool alive = false;
        bool lookKnown = false;           // materialLook() without values of an entity
        MaterialLook look;
        bool dirty = true;                // descriptor set / block to (re)build
        // ---- texture streaming (TextureWants.cpp)
        std::vector<uint64_t> textureIds;  // the texture of every slot (prepareMaterial)
        // How much of a texture's uvs lie between two places, per slot: that are 1 apart in the mesh's uvs, and 1 m apart.
        struct TextureScale {
            float uv = 1.0f, world = 0.0f;
            bool sharpest = false;  // the shader names the level it reads: it must be the whole texture's
        };
        std::vector<TextureScale> scales;  // empty: not worked out yet
        uint64_t scalesOf = 0;             // the `version` they were worked out for
        float scaledAt = 0.0f;             // s
        bool scaling = false;              // waits for it
        // The smallest steps between two pixels on what is drawn with it, in the mesh's uvs and in meters; of what is in view
        // and of the rest. Two spans of time take turns, so what is no longer there is forgotten.
        struct Seen {
            uint32_t epoch = 0;
            float uv[2] = {INFINITY, INFINITY}, meters[2] = {INFINITY, INFINITY};
        } seen[2];
    };
    MaterialHandle allocMaterial();
    // Reliefs with silhouettes, or without (QualityLevel::reliefSilhouettes): true when it changed, and with it the shaders of materials.
    bool useSilhouettes(bool on);
    void chooseForm(GpuMaterial& material);  // GpuMaterial::shader, after its base or values changed
    void prepareMaterial(GpuMaterial& material);
    const ShaderTrace* traceOf(ShaderHandle shader);  // its fragment stage for the CPU, made on first use (nullptr: it has none)
    std::shared_ptr<SurfaceUv> traceMaterial(MaterialHandle material, const SceneInstance& instance, const MaterialValues* values);
    // GpuMaterial::scales, by running its shader on the CPU (SurfaceUv.cpp).
    void scaleTextures(MaterialHandle material, const SurfaceCamera& camera);
    void dropAssetMaterials();
    void dropTextured();
    void dropUnusedTextured();  // once a frame
    rhi::ResourceSet allocateTextureSet(rhi::ResourceSetPool& pool);
    void freeSetLater(rhi::ResourceSetPool pool, rhi::ResourceSet set);
    void releaseTextures(GpuMaterial& material);
    // One draw can cover several materials when they have the same key: the same shader, reading its values per instance,
    // and the same resource sets (docs/design/draw-call-batching.md). 0: only itself.
    uint64_t batchKey(MaterialHandle material) const;
    // Material pipelines: skipped while compiling (MissingPipelinePolicy::SkipUntilReady)?
    bool skipsMissing(MaterialHandle material) const {
        const uint8_t m = materials_[material].missingPipeline;
        return m == 2 || (m == 0 && missingPolicy_ == MissingPipelinePolicy::SkipUntilReady);
    }
    // A material pipeline is about to be made during gameplay: compiled in the background (skip policy)?
    bool backgroundFor(MaterialHandle material) const;

    struct TextureSet {
        rhi::ResourceSet set;
        rhi::ResourceSetPool pool;
        uint32_t uses = 0;
    };
    // The materials of texturedMaterial(), by what they were made from.
    struct TexturedKey {
        MaterialHandle material = 0;
        std::array<uint32_t, 4> properties{};  // of the shader, + 1 (0: unused)
        std::array<uint64_t, 4> textures{};
        bool operator==(const TexturedKey&) const = default;
    };
    struct TexturedKeyHash {
        size_t operator()(const TexturedKey& k) const;
    };
    struct Textured {
        MaterialHandle material = 0;
        uint64_t version = 0;  // of the original's values
        uint64_t frame = 0;    // when it was used last
    };
    std::unordered_map<TexturedKey, Textured, TexturedKeyHash> textured_;
    uint64_t texturedSwept_ = 0;
    uint64_t materialVersions_ = 0;
    bool silhouettes_ = true;
    std::unordered_map<uint64_t, TextureSet> textureSets_;  // by their textures and samplers
    rhi::ResourceSetLayout textureTableLayout_ = {};
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> texturePools_;  // of textureSets_; shared with deferred frees
    uint32_t setsPerTexturePool_ = 4;
    MaterialHandle errorMaterial_ = 0;
    MaterialHandle ghostMaterial_ = 0;
    std::vector<GpuMaterial> materials_;                 // index = MaterialHandle (0 = default)
    std::unordered_map<uint64_t, MaterialHandle> materialsByAsset_;
    std::unordered_map<uint64_t, std::string> materialErrors_;
    ShaderHandle builtinShaders_[5] = {};
    MaterialHandle builtinMaterials_[5] = {};
};

}  // namespace me::render
