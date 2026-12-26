#pragma once
// Terrains of package me.terrain drawn by the Universal Render Pipeline (shaders/terrain.slang), as
// its renderer extension "me.terrain" (me/render/RendererExtension.h, TerrainExtension.cpp).
//
// Level of detail: CDLOD (F. Strugar, "Continuous Distance-Dependent Level of Detail for
// Rendering Heightmaps"). The terrain's min / max quadtree (TerrainData) is walked from the root
// every view: a node is drawn at its level where the next finer level's range does not reach it,
// otherwise its children are visited (the parts of it they do not cover are drawn as quarters).
// Every patch is the same 32 x 32 grid (instanced: one draw per quarter kind and terrain); its
// vertices morph to the next level's grid near the end of their range, so levels meet without
// cracks. Ranges double per level and scale with the view's resolution and field of view (the
// same detail on screen whatever the camera) and Terrain::detail. The shadow cascades draw the
// patches the camera chose that fall inside them.
//
// Patches hidden behind hills and buildings: the camera's patches go to the renderer's occlusion culling with their
// bounds (ExtensionCulling), and the GPU draws those the camera can see. The cascades draw theirs directly.
//
// Far away a terrain is drawn from a coarser copy of its data (TerrainStore::lod: half the samples a side per
// level): what is on the GPU depends on what is near, not on how large the world is. The copies have the same
// heights where they have samples and are used only where the geometry's level of detail is at least as coarse,
// so terrains meet without cracks whatever copy each one uses. Copies are read in the background and go to the
// GPU in slices (TerrainSettings::uploadMegabytes per frame); until one is there the next best is drawn.
//
// Data on the GPU per terrain and copy: heights (R32F, read exactly in the vertex stage), the derived map
// (normal, curvature, holes), the paint planes (a 4-layer array). Brush strokes only upload what
// changed (TerrainData::changesSince), in a transfer pass at the start of the frame; whole maps
// (a terrain seen the first time) are uploaded at once. Per material: the layers' textures
// resampled into two texture arrays (albedo + height, normal + occlusion + smoothness), rebuilt
// when its textures change; its rules go up as a uniform block every frame (cheap to tweak).
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/PostProcess.h"
#include "me/render/RendererExtension.h"
#include "me/render/Shadows.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneRenderer.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainStore.h"

namespace me::render {

// A terrain in the world (what the extension collects for a view, in world space).
struct SceneTerrain {
    Terrain terrain;
    WorldPosition position;  // the Transform's: the heightmap's corner
    uint32_t entity = 0;
};

class TerrainRenderer {
public:
    static constexpr uint32_t kGridQuads = 32;  // per patch side (= TerrainData::kLeafCells)

    bool init(SceneRenderer& renderer, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error);
    void shutdown();

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t frameIndex = 0;
        const std::vector<SceneTerrain>* terrains = nullptr;  // render space
        Vec3 camera;
        Mat4 viewProj;                                     // culling (without jitter)
        float lodScale = 1.0f;                             // view resolution / field of view
        float farPlane = 1000.0f;
        const std::vector<ShadowCascade>* cascades = nullptr;  // main light cascades drawn this frame
        ExtensionCulling* culling = nullptr;                   // takes the camera's patches (null: all of them are drawn)
    };
    // Uploads what changed, chooses the patches of the camera and the cascades. False: nothing to draw.
    bool prepare(const Inputs& in);
    bool visible() const { return !draws_.empty(); }

    // Inside the renderer's passes (set 0 bound by these with the given dynamic offsets).
    void drawOpaque(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);
    void drawPrepass(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);
    // The patches of the camera that were found visible after the first draw (ExtensionCulling).
    void drawDisoccluded(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, bool prepass);
    void drawShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, uint32_t frameOffset, uint32_t materialOffset, int cascade, rhi::Format depth,
                     bool depthClamp);

    void invalidateTexture(uint64_t asset);  // a texture changed: rebuild the materials using it
    // The shader warm-up (inside rhi::AsyncPipelines): the pipelines of these targets.
    void prewarm(const ExtensionPrewarm& p);

    struct Stats {
        uint32_t terrains = 0, patches = 0, drawCalls = 0, shadowDrawCalls = 0;
        uint64_t triangles = 0, shadowTriangles = 0;
        uint32_t waiting = 0;      // terrains drawn from another copy than they should (still loading)
        uint32_t skipped = 0;      // terrains in view with nothing to draw yet
        uint32_t copies = 0;       // on the GPU
        uint64_t gpuBytes = 0;     // of their maps
    };
    const Stats& stats() const { return stats_; }

private:
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        uint64_t size = 0;
    };
    struct GpuData {
        std::shared_ptr<const TerrainData> data;  // null while the terrain is not seen
        std::weak_ptr<const TerrainData> copied;  // the one the images were made from ...
        uint64_t generation = 0;                  // ... and TerrainStore::generation() then
        uint64_t version = 0;  // TerrainData::version() uploaded
        uint32_t resolution = 0, paintResolution = 0, planes = 0;
        Image heights, derived, paint;
        bool written[3] = {};  // heights, derived, paint: the image has been copied into (its layout)
        bool complete = false;  // everything is there: it can be drawn
        uint32_t part = 0, row = 0;  // while it goes up in slices: heights, derived, the paint planes; rows done
        uint64_t lastUsed = 0, slicedFrame = UINT64_MAX;
        uint64_t bytes() const { return uint64_t{resolution} * resolution * 8 + uint64_t{paintResolution} * paintResolution * 4 * planes; }
    };
    static constexpr uint32_t kMaxCopies = 8;  // TerrainData::lodCount(kMaxResolution) = 7
    struct GpuTile {
        std::unique_ptr<GpuData> copies[kMaxCopies];
    };
    struct GpuMaterial {
        uint64_t textureKey = 0;  // textures and their size the arrays were built from
        Image albedo, normal;
        uint32_t layers = 0;
        bool dirty = true;
        uint64_t lastUsed = 0;
    };
    // One patch: a node (or a quarter of it) at a level.
    struct Patch {
        float x, z, size, level;
    };
    struct PatchBounds {
        Vec3 min, max;  // render space
    };
    // The draws of one terrain in one view: instances per quarter kind (0 = whole, 1..4 = quarters).
    struct ViewDraw {
        uint32_t first[5] = {}, count[5] = {};
    };
    struct Draw {
        GpuData* data = nullptr;
        GpuMaterial* material = nullptr;
        rhi::ResourceSet set = {};
        bool castShadows = true;
        ViewDraw camera;
        uint32_t firstBatch = 0;  // of the camera's patches in the occlusion culling, a batch per quarter kind that has any
        std::vector<ViewDraw> cascades;
    };
    struct Upload {
        rhi::Texture image;
        rhi::Buffer from;
        std::vector<rhi::BufferTextureCopy> copies;
        uint32_t layers = 1;
        bool fresh = false;  // never written before (no layout yet)
    };

    bool createImage(Image& out, const char* name, rhi::Format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, bool array);
    void destroyImage(Image& image);
    bool createBuffer(Buffer& out, const char* name, uint64_t bytes, rhi::BufferUsage usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    // The copy of a terrain to draw now (nullptr: none yet), asking for the one it should be.
    GpuData* residentCopy(const SceneTerrain& t, const TerrainInfo& info, float distance, float lodScale);
    // A copy on the GPU with this data; slices: over several frames (complete says when it can be drawn).
    void takeOver(uint64_t asset);
    GpuData* copyFor(uint64_t asset, uint32_t level, const std::shared_ptr<const TerrainData>& data, bool slices);
    bool createImages(GpuData& g);
    void destroyImages(GpuData& g);
    bool upload(GpuData& g);
    void uploadSlices(GpuData& g);
    GpuMaterial* materialFor(uint64_t asset, const TerrainMaterial& m);
    bool buildArrays(GpuMaterial& g, const TerrainMaterial& m);
    void select(const TerrainData& data, Vec3 origin, const float* ranges, uint32_t levels, const float planes[6][4], bool skipNear,
                std::vector<Patch> (&out)[5], std::vector<PatchBounds> (*bounds)[5] = nullptr) const;
    ViewDraw emit(std::vector<Patch> (&lists)[5]);
    // For this view: without the code of the light probes, decals, ... it has none of (LeanPipelines.h).
    rhi::Pipeline drawPipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples);
    rhi::Pipeline pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp, uint32_t without = 0,
                           rhi::PipelineMode mode = rhi::PipelineMode::Default);
    void drawView(rhi::CommandList& cmd, const Draw& d, const ViewDraw& v, bool shadow);
    void drawCamera(RGContext& c, rhi::Pipeline p, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, bool count, bool disoccluded);
    void bindCommon(rhi::CommandList& cmd, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, const Draw& d);

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler clamp_ = {}, repeat_ = {};
    Buffer gridVertices_, gridIndices_;
    uint32_t quarterIndices_ = 0;  // indices of one quarter (the whole grid has four times as many)
    std::unordered_map<uint64_t, rhi::Pipeline> pipelines_;
    LeanForms lean_;
    std::unordered_map<uint64_t, GpuTile> data_;
    std::unordered_map<uint64_t, std::unique_ptr<GpuMaterial>> materials_;
    Image whiteArray_;  // 1x1, 4 layers: paint planes / layer arrays of nothing
    uint64_t generation_ = 0;
    struct Frame {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        Buffer instances, staging, slices;
        uint64_t instancesUsed = 0, stagingUsed = 0, slicesUsed = 0;  // several renders a frame (thumbnails) append
    } frames_[rhi::Device::kFramesInFlight];
    // this render
    std::vector<Draw> draws_;
    std::vector<Patch> instances_;
    std::vector<Upload> uploads_;
    std::vector<ExtensionCulling::Batch> batches_;  // the camera's patches for the occlusion culling
    std::vector<ExtensionCulling::Part> parts_;
    std::vector<Patch> partInstances_;
    ExtensionCulling* culling_ = nullptr;
    uint32_t culled_ = ExtensionCulling::kNone;
    uint32_t frameIndex_ = 0;
    uint64_t instanceBase_ = 0;  // where this render's instances start in the frame's buffer
    TerrainSettings settings_;
    std::chrono::steady_clock::time_point waitUntil_;  // how long this frame may still read files itself
    Vec3 frameCamera_;
    Stats stats_;
    bool ready_ = false;
};

}  // namespace me::render
