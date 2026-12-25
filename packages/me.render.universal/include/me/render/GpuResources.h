#pragma once
// The bottom layer of the scene renderer (me/render/SceneRenderer.h): what lives on the device. Buffers and
// images, the meshes and textures made from assets, and how their files get there - on first use inside the
// frame, or read in the background (setAsyncLoading) and uploaded a few milliseconds per frame. It knows
// nothing about materials, pipelines or what a frame draws; the layers above use its handles.
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/SceneTypes.h"

namespace me::render {

class MeshArena;
class TextureTable;

class GpuResources {
public:
    GpuResources(const GpuResources&) = delete;
    GpuResources& operator=(const GpuResources&) = delete;

    // Loads mesh data for an asset id (e.g. from Library/Imported/<id>.mesh). Return false if missing.
    using MeshLoader = std::function<bool(uint64_t assetId, MeshData& out)>;

    void setMeshLoader(MeshLoader loader) { loader_ = std::move(loader); }
    void setAssetLoader(AssetLoader loader) { assetLoader_ = std::move(loader); }
    const AssetLoader& assetLoader() const { return assetLoader_; }
    rhi::Device& device() { return *ctx_; }
    rhi::Device* devicePtr() const { return ctx_; }  // null before init()
    // Meshes and textures read on a worker thread instead of inside the frame (the editor turns it
    // on; the loaders must then be safe to call from that thread). Until a mesh is there, meshFor()
    // returns kMeshLoading and items with it are not drawn (the scene appears object by object
    // instead of a frame stalling); a texture that is not there yet shows its property's default.
    // What the worker read reaches the GPU in render(), a few milliseconds per frame. Off (the
    // default): everything loads on first use, inside the frame.
    void setAsyncLoading(bool on);
    // How many meshes and textures are on their way (0: everything asked for is there).
    size_t loadingAssets() const;
    static constexpr MeshHandle kMeshLoading = 0xFFFFFFFEu;
    // meshFor(0): a Model without a mesh. Items with it are not drawn.
    static constexpr MeshHandle kMeshNone = 0xFFFFFFFDu;
    // What a Model shows when its mesh could not be loaded: a cube (drawn with the error material).
    bool isErrorMesh(MeshHandle mesh) const { return mesh == errorMesh_; }
    // Why a mesh is the error mesh ("" when it is not; "no mesh" for 0).
    std::string meshError(uint64_t assetId) const;

    // GPU mesh for an asset (loaded on first use; built-in meshes are made on the fly; kMeshNone for 0; the error
    // mesh when the file is missing or broken; kMeshLoading while it is read in the background, see setAsyncLoading()).
    MeshHandle meshFor(uint64_t assetId);
    // A mesh that is not an asset (previews). Stays until shutdown.
    MeshHandle addMesh(const MeshData& mesh);
    // Drop a cached mesh (after re-import) so the next meshFor() loads it again. Not needed for meshes made by code: the
    // renderer notices when they change or go.
    void invalidateMesh(uint64_t assetId);
    void invalidateAllMeshes();
    /// Static meshes in shared buffers (the mesh arena, docs/design/mesh-arena.md; Project Settings > Rendering): one
    /// multi-draw covers different meshes of a material. `megabytes`: how big a shared buffer gets before another
    /// one is added (vertices and indices each); 0: every mesh has buffers of its own. Cheap to call every frame;
    /// switching it on or off loads the meshes again. Only used where the GPU can cull (setGpuCulling).
    void setMeshArena(uint32_t megabytes);
    static constexpr uint32_t kMeshArenaMegabytes = 128;
    /// What the mesh arena holds now (tests, statistics): shared buffer pairs, bytes of meshes and of the buffers,
    /// how often a buffer was replaced by a bigger one.
    struct MeshArenaStats {
        uint32_t pages = 0;
        uint64_t usedBytes = 0, bytes = 0;
        uint32_t grown = 0;
    };
    MeshArenaStats meshArenaStats() const;
    // Local-space bounds of a mesh (for picking / framing).
    void meshBounds(MeshHandle mesh, Vec3& min, Vec3& max) const;
    // The parts of a mesh with their own materials (empty: one part, the default material).
    const std::vector<SubMesh>& submeshes(MeshHandle mesh) const;
    // A texture asset as loaded for drawing ({} if missing), e.g. for UI previews. Render textures too.
    rhi::TextureView textureView(uint64_t assetId, uint32_t* width = nullptr, uint32_t* height = nullptr);
    // Which image textureView() gives now (0: none). A texture that is read again or changes its size gets a new number, while
    // the handle of its view can be one that was used before.
    uint64_t textureSerial(uint64_t assetId);

    // ---- render textures: what cameras draw into (Camera::targetTexture, .rendertexture assets)
    // A render texture is a texture like the others for materials and UI images (textureFor(), textureView()): an
    // RGBA8 sRGB image, black until a camera draws. A frame's camera draws into a render target of its own and
    // copies the picture into it (SceneRenderer::copyToRenderTexture), so a material that shows the texture to the
    // same camera (a mirror that sees itself) reads the last picture and never the one being drawn.
    /// The size of a render texture: of its .rendertexture asset, or what defineRenderTexture() said. False: no
    /// render texture.
    bool renderTextureSize(uint64_t assetId, uint32_t& width, uint32_t& height) const;
    /// A render texture that is no asset (tests, tools): `assetId` is one of this size from now on.
    void defineRenderTexture(uint64_t assetId, uint32_t width, uint32_t height);
    /// The image of a texture loaded for drawing ({} if it is not loaded), e.g. to read a render texture back
    /// (SHADER_READ_ONLY between frames).
    rhi::Texture textureImage(uint64_t assetId) const {
        const auto it = texturesByAsset_.find(assetId);
        return it != texturesByAsset_.end() && it->second < textures_.size() ? textures_[it->second].image.image : rhi::Texture{};
    }

    // ---- for renderer extensions (me/render/RendererExtension.h) and other code that draws with this renderer
    /// The GPU side of a mesh: MeshVertex vertices and 32-bit indices (counted from the mesh's first vertex). The
    /// buffers may be shared by many meshes: this one starts at firstVertex / firstIndex. Ask again every frame: a
    /// shared buffer that grows is replaced.
    struct MeshBuffers {
        rhi::Buffer vertices = {}, indices = {};
        uint32_t vertexCount = 0, indexCount = 0;
        uint32_t firstVertex = 0, firstIndex = 0;
        uint64_t vertexOffset() const { return uint64_t{firstVertex} * sizeof(MeshVertex); }  // bytes
        uint64_t indexOffset() const { return uint64_t{firstIndex} * sizeof(uint32_t); }
    };
    /// False for a handle that is no mesh on the GPU (kMeshLoading, kMeshNone, out of range).
    bool meshBuffers(MeshHandle mesh, MeshBuffers& out) const;
    /// An image with one view of the whole of it; destroyImageLater() frees it once the GPU is done with it.
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
    bool createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, rhi::Aspect aspect, uint32_t width, uint32_t height,
                     uint32_t mips = 1, uint32_t layers = 1, bool arrayView = false);
    void destroyImageLater(Image& image);
    /// The renderer's samplers (what materials sample their textures with).
    rhi::Sampler samplerFor(SamplerFilter filter, SamplerWrap wrap) const;

protected:
    GpuResources();
    ~GpuResources();

    struct AsyncLoads;  // SceneRendererInternal.h: loaders given from outside, one file at a time
    std::unique_ptr<AsyncLoads> async_;
    struct ManagedLoads;  // meshes and textures the AssetManager is reading (AssetLoader::project)
    std::unique_ptr<ManagedLoads> managedLoads_;
    ManagedLoads& managedLoads();
    bool managedAssets() const;
    // Main thread: what the background loads finished, within a time budget. Says what arrived: the layers above
    // drop what they made while the placeholders stood in (cached shadows, texture sets of materials).
    void uploadLoaded(bool& meshes, bool& textures);

    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        size_t capacity = 0;  // bytes
    };
    static constexpr uint32_t kNoArenaPage = UINT32_MAX;
    struct IndexRange {
        uint32_t first = 0, count = 0;
    };
    struct GpuMesh {
        // where it is: in a page of the mesh arena, or (skinned meshes, no arena) in buffers of its own, from 0
        uint32_t arenaPage = kNoArenaPage;
        uint32_t firstVertex = 0, firstIndex = 0;
        Buffer vertices;
        Buffer indices;
        uint32_t indexCount = 0;     // of the full mesh, which comes first
        uint32_t allIndices = 0;     // with its simplified copies, which follow it
        uint32_t vertexCount = 0;
        uint64_t asset = 0;
        Vec3 boundsMin, boundsMax;
        std::vector<SubMesh> submeshes;
        struct Lod {                 // MeshData::lods; ranges counted from firstIndex
            float error = 0.0f;
            IndexRange indices;
            std::vector<IndexRange> parts;
        };
        std::vector<Lod> lods;
        // skinned meshes
        Buffer skin;                                // SkinVertex per vertex
        uint32_t boneCount = 0;
        rhi::ResourceSet skinSet = {};   // the skinning pass's set 1: vertices + skin
        rhi::ResourceSetPool skinPool = {};  // where skinSet came from
    };
    struct GpuTexture {
        Image image;
        uint32_t width = 1, height = 1;
        uint64_t asset = 0;
        bool renderTexture = false;  // what cameras draw into (a copy destination), not a file
        uint64_t serial = 0;         // which image this is (handles of views are used again, serials are not)
    };
    void destroyBufferLater(Buffer& buffer);
    bool createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible);
    MeshHandle upload(const MeshData& mesh);
    void freeMesh(GpuMesh& mesh);  // what it has on the GPU (once the GPU is done)
    // Meshes that code makes and replaces while the game runs (me/assets/RuntimeMeshes.h, addRuntimeMesh). Changed ones are
    // read again and take the place of the old content under the same handle; those that are gone are freed a moment later,
    // when no list of items made before names them.
    void followRuntimeMeshes();
    void placeMesh(uint64_t assetId, const MeshData* mesh);  // read in the background (null: it could not be)
    rhi::Buffer meshVertices(const GpuMesh& mesh) const;
    rhi::Buffer meshIndices(const GpuMesh& mesh) const;
    /// The indices an item is drawn with, counted from its mesh's firstIndex: the whole mesh or a part of it, of the full
    /// mesh or of the simplified copy DrawItem::lod names. Items without a mesh: those of the placeholder (mesh 0).
    IndexRange itemIndices(const DrawItem& item) const { return itemIndices(item, item.lod); }
    IndexRange itemIndices(const DrawItem& item, uint32_t lod) const;
    void releaseMeshBuffers(GpuMesh& mesh);  // its own ones and its room in the arena (once the GPU is done)
    std::unique_ptr<MeshArena> arena_;       // null until the first static mesh
    uint32_t arenaMegabytes_ = kMeshArenaMegabytes;
    bool useArena() const;
    MeshHandle meshFailed(uint64_t assetId);  // remembers why, warns once, gives the error mesh
    TextureHandle textureFor(uint64_t assetId);
    TextureHandle uploadTexture(const TextureData& data, uint64_t asset);
    TextureHandle storeTexture(const TextureData& data, uint64_t assetId);  // upload into a free slot
    // A render texture's image (black) in a free slot, or in `slot` (its size changed).
    TextureHandle createRenderTexture(uint64_t assetId, uint32_t width, uint32_t height, TextureHandle slot = 0);
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> definedRenderTextures_;
    void destroyTexture(GpuTexture& texture);
    static uint64_t firstTextureSerial();                // each renderer counts from a number of its own
    uint64_t textureSerial_ = firstTextureSerial();      // the last one given to a texture
    std::unique_ptr<TextureTable> textureTable_;  // the textures of all materials (null: the device has no resource tables)

    rhi::Device* ctx_ = nullptr;
    MeshLoader loader_;
    AssetLoader assetLoader_;
    rhi::Sampler samplers_[3][3] = {};  // [filter][wrap]
    MeshHandle errorMesh_ = 0;
    std::unordered_map<uint64_t, std::string> meshErrors_;
    std::vector<GpuMesh> meshes_;                        // index = MeshHandle (0 = cube)
    std::unordered_map<uint64_t, MeshHandle> byAsset_;   // asset id -> handle (0 when missing)
    std::vector<GpuTexture> textures_;                   // index = TextureHandle (0..3 built-in)
    std::unordered_map<uint64_t, TextureHandle> texturesByAsset_;
    // GPU skinning: what uploading a skinned mesh needs (the pass itself is the renderer's)
    rhi::ResourceSetLayout skinMeshLayout_ = {};   // set 1: a mesh's vertices + skin
    rhi::Pipeline skinPipeline_ = {};                // null: skinning unavailable (bind poses)
    // one set per loaded skinned mesh; another pool is added when they are full
    static constexpr uint32_t kSkinSetsPerPool = 256;
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> skinMeshPools_;  // (shared with the deferred frees of sets)
    rhi::ResourceSet allocateSkinSet(rhi::ResourceSetPool& pool);
};

}  // namespace me::render
