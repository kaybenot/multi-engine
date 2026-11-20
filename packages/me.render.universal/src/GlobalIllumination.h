#pragma once
// Global illumination from probes (shaders/gi.slang, lib/me_gi.slang; docs/design/shadows-gi.md §4).
//
//   Scene        clipmap levels of voxels around the camera (64^3 each, voxel = probe spacing / 4):
//                albedo + occupancy, filled in compute straight from the meshes' triangles (one level
//                per frame, in turn: moving objects show up within a few frames), terrains from their
//                height maps (RendererExtension::giHeightfields); then the exact distance to the
//                nearest occupied voxel (up to 4 voxels) for sphere tracing. Skinned meshes do not
//                cast bounce light (they still receive it).
//   Probes       cascades of 16 x 8 x 16 probes around the camera (spacing doubling per cascade),
//                moved in whole cells by toroidal addressing. Per probe: irradiance (octahedral
//                6 x 6) and visibility (mean distance and its square, 8 x 8). A budget of probes per
//                frame is traced (new ones first, then in turn); probes inside geometry move out of
//                it or are switched off.
//   Lighting     materials read the probes through frame set bindings 21-23 and MEFrame::gi0 /
//                giCascade (meShadeLit: instead of the sky's ambient light; GTAO still multiplies).
//
// Zero cost when off (no passes; placeholders bound). Everything is compute, 3D textures and buffer
// atomics: the same code on Full, Compat and WebGPU, with smaller budgets on Compat (tierLimits).
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class GlobalIllumination {
public:
    static constexpr uint32_t kGridX = 16, kGridY = 12, kGridZ = 16;
    static constexpr uint32_t kProbesPerCascade = kGridX * kGridY * kGridZ;
    static constexpr uint32_t kMaxCascades = 4;
    static constexpr uint32_t kVox = 64;  // voxels per level side
    static constexpr uint32_t kIrradianceTile = 8, kVisibilityTile = 10;
    static constexpr uint32_t kMaxRays = 64;
    static constexpr uint32_t kMaxListed = 2048;  // probes traced in one frame at most

    bool init(rhi::Device& device, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error);
    void shutdown();

    // One instance of a mesh for the voxelization (render space, like SceneInstance).
    struct MeshSource {
        rhi::Buffer vertices, indices;  // the mesh's buffers (MeshVertex, uint32); usage Storage
        uint32_t firstIndex = 0, indexCount = 0;
        const SceneInstance* instance = nullptr;
        Vec3 center;
        float radius = 0.0f;
        uint32_t mesh = 0;  // groups the instances of one mesh part into one dispatch
        Vec3 boundsMin, boundsMax;  // the mesh's local bounds (a box stands in for dense meshes on coarse levels)
    };
    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        Vec3 cameraWorld;   // absolute world position of the camera
        Vec3 renderOrigin;  // render space = world - renderOrigin
        float preExposure = 1.0f;
        bool cut = false;   // a new picture (map change, teleport): history and scene start again
        const std::vector<MeshSource>* meshes = nullptr;
        std::vector<GiHeightfield> heightfields;
        // a unit cube (MeshVertex, y 0..1, x and z -0.5..0.5): what dense meshes become on coarse levels
        rhi::Buffer cubeVertices, cubeIndices;
        uint32_t cubeIndexCount = 0;
        bool shadowRays = true;  // shadow rays through the distance field beyond the cascades (Full)
        // read when the passes execute (the frame set is written after the passes are declared)
        const rhi::ResourceSet* frameSet = nullptr;
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;  // what the trace reads through the frame set (shadow maps, sky)
    };
    // Plans and declares this frame's passes (false: off - the frame data says so, placeholders bound).
    bool record(const Inputs& in);
    // MEFrame::gi0 (4 floats) and giCascade (16 floats) of this frame.
    const float* frameData() const { return frameData_; }
    // Frame set bindings 21 (irradiance), 22 (visibility), 23 (probe states): placeholders when off.
    rhi::TextureView irradianceView() const;
    rhi::TextureView visibilityView() const;
    rhi::Buffer probeBuffer() const;
    // Graph handles of this frame (passes that shade read them), invalid when off.
    RGTexture irradianceTexture() const { return frameIrradiance_; }
    RGTexture visibilityTexture() const { return frameVisibility_; }
    RGBuffer probesBuffer() const { return frameProbes_; }

    struct Stats {
        uint32_t cascades = 0, probesTraced = 0, rays = 0, voxelizedLevel = UINT32_MAX, voxelizedTriangles = 0, voxelDispatches = 0;
    };
    const Stats& stats() const { return stats_; }
    // The renderer fills this with the frame's mesh instances (kept: no allocations per frame).
    std::vector<MeshSource>& meshScratch() { return meshes_; }

private:
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
        bool valid = false;  // written by an earlier frame
    };
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        uint64_t size = 0;
    };
    struct FrameResources {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        Buffer upload;   // instances + the trace list (host visible)
        uint64_t used = 0;
    };
    bool createImage(Image& out, rhi::TextureType type, rhi::Format format, uint32_t w, uint32_t h, uint32_t d, uint32_t layers,
                     rhi::TextureUsage usage);
    void destroyImage(Image& image);
    bool createBuffer(Buffer& out, uint64_t bytes, rhi::BufferUsage usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    rhi::ResourceSet allocateSet(uint32_t frameIndex);
    // A copy of `bytes` in this frame's upload buffer (offset, or UINT64_MAX when full).
    uint64_t upload(uint32_t frameIndex, const void* data, uint64_t bytes);
    void resetHistory();

    struct Bindings {
        rhi::Buffer uniform = {};
        uint64_t uniformOffset = 0;
        rhi::TextureView outVoxels, outDistance, voxels, distance, outIrradiance, outVisibility, irradianceHistory, visibilityHistory, heightfield;
        rhi::Buffer rays = {}, list = {}, instances = {}, vertices = {}, indices = {}, probes = {};
        uint64_t listOffset = 0, listSize = 0, instanceOffset = 0, instanceSize = 0;
    };
    void writeSet(rhi::ResourceSet set, const Bindings& b);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Pipeline clear_ = {}, voxelize_ = {}, heightfield_ = {}, distance_[3] = {}, probeState_ = {}, trace_ = {}, blendIrradiance_ = {},
                  blendVisibility_ = {};
    rhi::Sampler sampler_ = {};
    Image voxels_, distance_A_, distanceTmp_[2], irradiance_, visibility_, irradianceHistory_, visibilityHistory_;
    Image dummy3D_, dummyR32_, dummyArray_, dummyStorage3D_, dummyStorageR32_, dummyStorageArray_, dummy2D_;
    Buffer probes_, rays_, dummyBuffer_;
    FrameResources frames_[rhi::Device::kFramesInFlight];
    bool ready_ = false;

    // the clipmaps (absolute world, integer cells / voxels)
    struct Cascade {
        int32_t first[3] = {};      // probe grid: first cell
        float spacing = 1.0f;
        int32_t levelFirst[3] = {};  // voxel level: first voxel
        float voxel = 0.25f;
        bool placed = false;
    };
    std::array<Cascade, kMaxCascades> cascades_{};
    uint32_t cascadeCount_ = 0;
    float baseSpacing_ = 0.0f;
    std::vector<uint8_t> fresh_;    // per probe: entered its grid and not traced yet
    std::vector<uint32_t> list_;    // this frame's trace list (scratch)
    std::vector<uint8_t> levelDone_;  // per level: voxelized since the last cut
    uint32_t cursor_ = 0;          // round robin over all probes
    uint32_t nextLevel_ = 0;       // the level voxelized next
    uint64_t frame_ = 0;
    bool historyValid_ = false;
    bool probesValid_ = false;
    bool clearAtlas_ = true;  // empty every probe tile before the next trace (after a reset)
    // scratch for the voxelization (kept: no allocations per frame after warm-up)
    std::vector<uint32_t> order_;
    std::vector<SceneInstance> instances_;
    std::vector<MeshSource> meshes_;

    float frameData_[20] = {};
    RGTexture frameIrradiance_, frameVisibility_;
    RGBuffer frameProbes_;
    Stats stats_;
};

}  // namespace me::render
