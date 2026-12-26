#pragma once
// The bottom layer of the scene renderer (me/render/SceneRenderer.h): what lives on the device. Buffers and
// images, the meshes and textures made from assets, and how their files get there - on first use inside the
// frame, or read in the background (setAsyncLoading) and uploaded a few milliseconds per frame. It knows
// nothing about materials, pipelines or what a frame draws; the layers above use its handles.
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "me/assets/TextureFile.h"
#include "me/render/SceneTypes.h"

namespace me::render {

class MeshArena;
class TextureTable;
class TextureStreamer;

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
    /// How much GPU memory meshes may take before unused ones are dropped (MB, 0: no limit; Project Settings > Rendering >
    /// Mesh memory). Used is what meshFor() was asked for or what an item was drawn with in the last `keepSeconds` of
    /// drawing; the rest goes, least recently used first, and is loaded again when meshFor() is asked for it. Meshes of
    /// addMesh() stay. So a handle kept from an earlier frame may be gone: ask meshFor() every frame. Cheap to call every frame.
    void setMeshMemory(uint32_t megabytes, float keepSeconds = kMeshKeepSeconds) {
        meshMemory_ = uint64_t{megabytes} << 20;
        meshKeepSeconds_ = keepSeconds;
    }
    static constexpr uint32_t kMeshMemoryMegabytes = 512;
    static constexpr float kMeshKeepSeconds = 5.0f;
    struct MeshMemoryStats {
        uint32_t meshes = 0;  // on the GPU
        uint64_t bytes = 0;   // of their vertices, indices and skin weights
        uint64_t dropped = 0;  // meshes dropped because they took more than setMeshMemory() allows
    };
    MeshMemoryStats meshMemoryStats() const { return {meshCount_, meshBytes_, meshesDropped_}; }
    /// Which mesh a handle shows now (0: none): another number when the mesh was loaded again or the handle is another
    /// mesh's. For what is kept of a mesh (a picture, a shadow) and must notice that.
    uint32_t meshSerial(MeshHandle mesh) const { return mesh < meshes_.size() ? meshes_[mesh].serial : 0; }
    // Local-space bounds of a mesh (for picking / framing).
    void meshBounds(MeshHandle mesh, Vec3& min, Vec3& max) const;
    /// The blend shapes of a mesh and how far each one reaches (null: it has none, or is not loaded yet).
    struct MeshShapes {
        std::shared_ptr<const BlendShapeSet> set;
        struct Reach {
            Vec3 min, max;        // the deltas' bounds
            float length = 0.0f;  // of the longest
        };
        std::vector<Reach> reach;
    };
    const MeshShapes* meshShapes(MeshHandle mesh) const { return mesh < meshes_.size() ? meshes_[mesh].shapes.get() : nullptr; }
    // The parts of a mesh with their own materials (empty: one part, the default material).
    const std::vector<SubMesh>& submeshes(MeshHandle mesh) const;
    /// Texture streaming (docs/design/texture-streaming.md; Project Settings > Rendering): the project's textures start with
    /// their small levels, and get the sharp ones when something near or large on the screen shows them, read in the background
    /// whatever setAsyncLoading() says. Off (the default, for tools that draw single pictures): textures are loaded whole.
    struct TextureStreaming {
        bool enabled = false;
        uint32_t memoryMB = 2048;  // of all textures read from files (0: no limit). Never more than the graphics card has room for.
        uint32_t uploadMB = 8;     // copied to the graphics card in a frame at most
        bool operator==(const TextureStreaming&) const = default;
    };
    const TextureStreaming& textureStreaming() const { return textureStreaming_; }
    struct TextureStreamingStats {
        uint32_t textures = 0;   // that are streamed
        uint32_t waiting = 0;    // get sharper now
        uint64_t bytes = 0;      // of all textures read from files
        uint64_t wanted = 0;     // what the picture would need without the limit
        uint64_t uploaded = 0;   // copied to the graphics card since the start
        float loss = 0.0f;       // levels everything loses to stay within the limit
    };
    TextureStreamingStats textureStreamingStats() const;
    /// The sharpest level of a texture that is on the GPU now (0: the whole texture).
    uint32_t textureLevel(uint64_t assetId) const;

    // A texture asset as loaded for drawing ({} if missing), e.g. for UI previews. Render textures too. A streamed one is
    // loaded whole from then on ({} until it is, with async loading).
    rhi::TextureView textureView(uint64_t assetId, uint32_t* width = nullptr, uint32_t* height = nullptr);
    /// The same for something that shows it no larger than `side` texels, asked for in every frame it is needed: `width` and
    /// `height` are those of the image. Never waits: {} until the levels are there (textureLoading()).
    rhi::TextureView textureAtLeast(uint64_t assetId, uint32_t side, uint32_t* width = nullptr, uint32_t* height = nullptr);
    /// The texture is on its way: textureView() or textureAtLeast() gave nothing, but will.
    bool textureLoading(uint64_t assetId) const;
    // Which image textureView() gives now (0: none). A texture that is read again or changes its size gets a new number, while
    // the handle of its view can be one that was used before.
    uint64_t textureSerial(uint64_t assetId);
    // The texture is the light profile of an IES file (TextureData::lightProfile).
    bool lightProfile(uint64_t assetId);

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
        uint32_t allVertices = 0;    // with those only its simplified copies use, which follow (MeshData::lodVertices)
        uint32_t serial = 0;         // meshSerial()
        uint64_t bytes = 0;
        uint64_t asset = 0;
        Vec3 boundsMin, boundsMax;
        std::vector<SubMesh> submeshes;
        float uvDensity = 0.0f;              // how much of its uvs a meter of the surface covers (where they are stretched most; 0: none)
        std::vector<float> partUvDensity;    // of the submeshes
        struct Lod {                 // MeshData::lods; ranges counted from firstIndex
            float error = 0.0f;
            IndexRange indices;
            std::vector<IndexRange> parts;
            bool ownVertices = false;  // some of its triangles use vertices after vertexCount
        };
        std::vector<Lod> lods;
        // skinned meshes and those with blend shapes
        Buffer skin;                                // SkinVertex per vertex, then the shapes (skinning.slang)
        uint32_t shapeTable = 0;                    // where those start, bytes
        std::shared_ptr<const MeshShapes> shapes;   // null: none
        uint32_t boneCount = 0;
        rhi::ResourceSet skinSet = {};   // the skinning pass's set 1: vertices + skin
        rhi::ResourceSetPool skinPool = {};  // where skinSet came from
    };
    struct GpuTexture {
        Image image;
        uint32_t width = 1, height = 1;
        uint64_t asset = 0;
        bool lightProfile = false;   // TextureData::lightProfile
        bool renderTexture = false;  // what cameras draw into (a copy destination), not a file
        uint64_t serial = 0;         // which image this is (handles of views are used again, serials are not)
        uint64_t bytes = 0;          // of its texels (streamed: the streamer counts them)
    };
    void destroyBufferLater(Buffer& buffer);
    bool createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible);
    MeshHandle upload(const MeshData& mesh);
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
    void dropMesh(MeshHandle mesh);          // the mesh is gone; its handle is given to another one some frames later
    void useMesh(MeshHandle mesh) {
        if (mesh < meshUsed_.size()) meshUsed_[mesh] = meshClock_;
    }
    // At the start of a render(), before anything looks at its items: they are used, and unused meshes beyond the memory
    // limit are dropped.
    void freeUnusedMeshes(std::span<const DrawItem> items);
    uint64_t meshMemory_ = uint64_t{kMeshMemoryMegabytes} << 20;
    float meshKeepSeconds_ = kMeshKeepSeconds;
    uint64_t meshBytes_ = 0, meshesDropped_ = 0;
    uint32_t meshCount_ = 0, meshSerial_ = 0;
    static constexpr float kMeshTick = 0.1f;  // s
    std::vector<uint32_t> meshUsed_;          // index = MeshHandle: meshClock_ when it was last used
    uint32_t meshClock_ = 0, meshesSwept_ = 0;  // ticks of drawing (a pause does not count: nothing was used in it)
    float meshTime_ = 0.0f;                     // s of the tick that runs
    std::chrono::steady_clock::time_point meshFrame_;
    struct FreeMesh {
        MeshHandle mesh = 0;
        uint64_t frame = 0;  // Device::frameNumber() when it was dropped
    };
    std::deque<FreeMesh> freeMeshes_;  // the oldest first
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
    // ---- streaming
    TextureHandle placeTextureFile(uint64_t assetId, const std::shared_ptr<const TextureFile>& file);  // its small levels are uploaded
    TextureHandle loadWholeTexture(uint64_t assetId);     // through the AssetManager (0 while it is read)
    void loadRestNow(uint64_t assetId, TextureHandle texture);  // a streamed texture gets all its levels, this thread waits
    void streamTextures(rhi::CommandList& cmd);           // once per render(): sharper and smaller images take their places
    TextureStreaming textureStreaming_;
    std::unique_ptr<TextureStreamer> streamer_;           // null: off
    std::vector<uint64_t> changedTextures_;               // assets whose image is another one now: materials take it
    bool texturesArrived_ = false;                        // a texture is there for the first time: what it needs is not known yet
    uint64_t textureBytes_ = 0;                           // of the textures from files that are not streamed
    static uint64_t firstTextureSerial();                // each renderer counts from a number of its own
    uint64_t textureSerial_ = firstTextureSerial();      // the last one given to a texture
    std::unique_ptr<TextureTable> textureTable_;  // the textures of all materials (null: the device has no resource tables)

    rhi::Device* ctx_ = nullptr;
    MeshLoader loader_;
    AssetLoader assetLoader_;
    rhi::Sampler samplers_[3][3] = {};  // [filter][wrap], with mipBias_
    bool createSamplers(float mipBias);  // samplers_ for a mip bias (made once per bias)
    std::vector<std::pair<float, std::array<rhi::Sampler, 9>>> samplerSets_;
    float mipBias_ = 0.0f;
    MeshHandle errorMesh_ = 0;
    std::unordered_map<uint64_t, std::string> meshErrors_;
    std::vector<GpuMesh> meshes_;                        // index = MeshHandle (0 = cube)
    std::unordered_map<uint64_t, MeshHandle> byAsset_;   // asset id -> handle (0 when missing)
    std::vector<GpuTexture> textures_;                   // index = TextureHandle (0..3 built-in)
    std::unordered_map<uint64_t, TextureHandle> texturesByAsset_;
    // GPU skinning: what uploading a skinned mesh needs (the pass itself is the renderer's)
    rhi::ResourceSetLayout skinMeshLayout_ = {};   // set 1: a mesh's vertices + skin
    rhi::Pipeline skinPipeline_ = {};                // null: skinning unavailable (bind poses)
    rhi::Pipeline skinShapesPipeline_ = {};          // the same with blend shapes (null: meshes are drawn without)
    // one set per loaded skinned mesh; another pool is added when they are full
    static constexpr uint32_t kSkinSetsPerPool = 256;
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> skinMeshPools_;  // (shared with the deferred frees of sets)
    rhi::ResourceSet allocateSkinSet(rhi::ResourceSetPool& pool);
};

}  // namespace me::render
