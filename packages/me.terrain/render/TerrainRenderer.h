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
// Data on the GPU per terrain: heights (R32F, read exactly in the vertex stage), the derived map
// (normal, curvature, holes), the paint planes (a 4-layer array). Brush strokes only upload what
// changed (TerrainData::changesSince), in a transfer pass at the start of the frame; whole maps
// (a terrain seen the first time) are uploaded at once. Per material: the layers' textures
// resampled into two texture arrays (albedo + height, normal + occlusion + smoothness), rebuilt
// when its textures change; its rules go up as a uniform block every frame (cheap to tweak).
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "PostProcess.h"
#include "Shadows.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneRenderer.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"

namespace me::render {

// A terrain in the world (what the extension collects for a view, in world space).
struct SceneTerrain {
    Terrain terrain;
    Vec3 position;  // the Transform's: the heightmap's corner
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
        const std::vector<ShadowCascade>* cascades = nullptr;  // main light cascades drawn this frame
    };
    // Uploads what changed, chooses the patches of the camera and the cascades. False: nothing to draw.
    bool prepare(const Inputs& in);
    bool visible() const { return !draws_.empty(); }

    // Inside the renderer's passes (set 0 bound by these with the given dynamic offsets).
    void drawOpaque(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);
    void drawPrepass(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);
    void drawShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, uint32_t frameOffset, uint32_t materialOffset, int cascade, rhi::Format depth,
                     bool depthClamp);

    void invalidateTexture(uint64_t asset);  // a texture changed: rebuild the materials using it
    // The height maps of the terrains prepare() chose, for global illumination (origin: render space -> world).
    void giHeightfields(Vec3 origin, std::vector<GiHeightfield>& out) const;

    struct Stats {
        uint32_t terrains = 0, patches = 0, drawCalls = 0, shadowDrawCalls = 0;
        uint64_t triangles = 0, shadowTriangles = 0;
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
        std::shared_ptr<TerrainData> data;
        uint64_t version = 0;  // TerrainData::version() uploaded
        uint32_t resolution = 0, paintResolution = 0;
        Image heights, derived, paint;
        uint64_t lastUsed = 0;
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
    // The draws of one terrain in one view: instances per quarter kind (0 = whole, 1..4 = quarters).
    struct ViewDraw {
        uint32_t first[5] = {}, count[5] = {};
    };
    struct Draw {
        GpuData* data = nullptr;
        GpuMaterial* material = nullptr;
        rhi::ResourceSet set = {};
        bool castShadows = true;
        Vec3 position;            // render space: the height map's corner (global illumination)
        float size = 0.0f;
        uint32_t resolution = 0;
        ViewDraw camera;
        std::vector<ViewDraw> cascades;
    };
    struct Upload {
        rhi::Texture image;
        std::vector<rhi::BufferTextureCopy> copies;
        uint32_t layers = 1;
    };

    bool createImage(Image& out, rhi::Format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, bool array);
    void destroyImage(Image& image);
    bool createBuffer(Buffer& out, uint64_t bytes, rhi::BufferUsage usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    GpuData* dataFor(uint64_t asset, const std::shared_ptr<TerrainData>& data);
    bool upload(GpuData& g);
    GpuMaterial* materialFor(uint64_t asset, const TerrainMaterial& m);
    bool buildArrays(GpuMaterial& g, const TerrainMaterial& m);
    void select(const TerrainData& data, Vec3 origin, const float* ranges, uint32_t levels, const float planes[6][4], bool skipNear,
                std::vector<Patch> (&out)[5]) const;
    ViewDraw emit(std::vector<Patch> (&lists)[5]);
    rhi::Pipeline pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp);
    void drawView(rhi::CommandList& cmd, const Draw& d, const ViewDraw& v, bool shadow);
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
    std::unordered_map<uint64_t, std::unique_ptr<GpuData>> data_;
    std::unordered_map<uint64_t, std::unique_ptr<GpuMaterial>> materials_;
    Image whiteArray_;  // 1x1, 4 layers: paint planes / layer arrays of nothing
    uint64_t generation_ = 0;
    struct Frame {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        Buffer instances, staging;
        uint64_t instancesUsed = 0, stagingUsed = 0;  // several renders a frame (thumbnails) append
    } frames_[rhi::Device::kFramesInFlight];
    // this render
    std::vector<Draw> draws_;
    std::vector<Patch> instances_;
    std::vector<Upload> uploads_;
    uint32_t frameIndex_ = 0;
    uint64_t instanceBase_ = 0;  // where this render's instances start in the frame's buffer
    Vec3 frameCamera_;
    Stats stats_;
    bool ready_ = false;
};

}  // namespace me::render
