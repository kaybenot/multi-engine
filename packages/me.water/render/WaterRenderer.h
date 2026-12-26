#pragma once
// Water surfaces of package me.water drawn by the Universal Render Pipeline (shaders/water.slang,
// waterfft.slang), as its renderer extension "me.water" (me/render/RendererExtension.h,
// WaterExtension.cpp): the waves of every spectrum in view evolved on the GPU from the amplitudes of
// me::WaterSimulation (the CPU / server simulation: the same waves), the surfaces drawn after the
// opaque objects and the sky with refraction of a copy of the camera color and depth, and the
// water between the camera and everything when the camera is under water.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderingSettings.h"
#include "me/water/WaterComponents.h"
#include "me/water/WaterSimulation.h"

namespace me::render {

// A water surface in the world.
struct SceneWater {
    WaterSurface surface;
    WorldPosition position;  // the Transform's (y = rest height)
    float yaw = 0.0f;
    uint32_t entity = 0;
};

// What the extension collects for a view (world space).
struct SceneWaters {
    std::vector<SceneWater> waters;
    double time = -1.0;  // the waves' clock (the server's time); < 0: the view's time
};

class Water {
public:
    bool init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error);
    void shutdown();

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t frameIndex = 0;
        const std::vector<SceneWater>* waters = nullptr;  // render space
        double time = 0.0;
        const QualityLevel* quality = nullptr;
        float farPlane = 1000.0f;
        bool reflections = false;  // screen-space reflections of what is above the water
        Vec3 cameraPosition;  // render space
        Vec3 origin;          // world space = render space + origin
        uint32_t width = 0, height = 0;  // render resolution
        const rhi::ResourceSet* frameSet = nullptr;
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;  // what the surfaces read through the frame set
    };
    // The waves of this frame (before the opaque pass). False without water.
    bool record(const Inputs& in);
    // Whether the camera is under the water (valid after record()).
    bool cameraUnderwater() const { return underwater_ >= 0; }
    // The surfaces, into the camera color and depth (after the sky and the clouds).
    void recordSurfaces(RenderGraph& graph, RGTexture color, RGTexture depth);
    // The camera under water: the water in front of everything (after recordSurfaces()).
    void recordUnderwater(RenderGraph& graph, RGTexture color, RGTexture depth);
    // The shader warm-up (inside rhi::AsyncPipelines): the surface pipelines of these targets.
    void prewarm(rhi::Format color, rhi::Format depth) {
        surfacePipeline(color, depth);
        underwaterPipeline(color);
    }

private:
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
    };
    struct ImageArray {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
    struct Spectrum {
        WaterSpectrum key;
        std::shared_ptr<WaterSimulation> simulation;
        Buffer amplitudes;                                  // static: h0(k), h0(-k)
        Buffer rows;                                        // the first sum
        ImageArray displacement, derivatives;               // one layer per band
        bool valid = false;                                 // the maps hold something (SHADER_READ_ONLY)
        uint64_t lastUsed = 0;
        RGTexture frameDisplacement, frameDerivatives;  // this render's (handles of its graph)
    };
    struct Grid {
        Buffer vertices, indices;
        uint32_t indexCount = 0;
        uint32_t resolution = 0;
    };

    bool createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    bool createArray(ImageArray& out, const char* name, uint32_t layers);
    void destroyArray(ImageArray& a);
    Spectrum* spectrumFor(const WaterSpectrum& key);
    bool createGrid(Grid& grid, uint32_t resolution);
    rhi::ResourceSet writeSet(uint32_t frameIndex, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::Buffer amplitudes, rhi::Buffer rows,
                             rhi::TextureView displacement, rhi::TextureView derivatives, rhi::TextureView color, rhi::TextureView depth, rhi::Buffer phases);
    rhi::Pipeline surfacePipeline(rhi::Format color, rhi::Format depth, uint32_t without = 0, rhi::PipelineMode mode = rhi::PipelineMode::Default);
    rhi::Pipeline underwaterPipeline(rhi::Format color);
    void beginFrame(uint32_t frameIndex);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler repeat_ = {}, clamp_ = {};
    rhi::Pipeline rows_ = {}, columns_ = {}, derivatives_ = {};
    std::unordered_map<uint64_t, rhi::Pipeline> graphics_;
    LeanForms leanSurface_;  // of the surface's pipelines
    std::vector<std::unique_ptr<Spectrum>> spectra_;
    Grid oceanGrid_[2], localGrid_;  // ocean: 128 / 256 cells per side
    struct FramePools {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        std::vector<Buffer> phases;  // e^{i w t} of one spectrum each (several views per frame: one each)
        size_t phase = 0;
    } frames_[rhi::Device::kFramesInFlight];
    // this frame
    struct Draw {
        Spectrum* spectrum = nullptr;
        rhi::Buffer uniform = {};
        uint64_t offset = 0;
        bool ocean = false;
    };
    std::vector<Draw> draws_;
    int underwater_ = -1;  // index into draws_
    uint32_t frameIndex_ = 0;
    const rhi::ResourceSet* frameSet_ = nullptr;
    const size_t* frameOffset_ = nullptr;
    std::function<void(RGBuilder&)> reads_;
    uint32_t gridLevel_ = 1;
    bool ready_ = false;
};

}  // namespace me::render
