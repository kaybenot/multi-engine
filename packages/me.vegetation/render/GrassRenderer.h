#pragma once
// Grass of package me.vegetation drawn by the Universal Render Pipeline (shaders/grass.slang), part of its renderer
// extension "me.vegetation". The plants of a cell (VegetationStore) are a buffer on the GPU, 28 bytes a place, ordered by
// PlantInstance::order: a cell further away draws the first part of its buffer, with simpler blades. Nothing is written
// while the camera stands still.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "PlantBuffers.h"
#include "me/render/PostProcess.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/Shadows.h"
#include "me/vegetation/PlantGrids.h"

namespace me::render {

class GrassRenderer {
public:
    GrassRenderer();
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error);
    void shutdown();
    // Chooses the cells of the camera and the cascades, uploads new ones. False: nothing to draw.
    bool prepare(const ExtensionFrame& f, const PlantsOfWorld& plants);
    void drawPrepass(RGContext& c, const ExtensionDraw& d) { drawCamera(c, d, 1); }
    void drawOpaque(RGContext& c, const ExtensionDraw& d) { drawCamera(c, d, 0); }
    void drawShadows(const ExtensionShadowDraw& d);
    void prewarm(const ExtensionPrewarm& p);
    void addStats(RenderStats& stats) const;

private:
    static constexpr uint32_t kDetails = 3;    // blades of 5, 3 and 1 triangles
    static constexpr uint32_t kMaxBlades = 64;  // per place (more: more places)
    struct Buffer {
        rhi::Buffer buffer = {};
        uint8_t* mapped = nullptr;
        uint64_t size = 0;
    };
    struct Draw {
        uint32_t plant = 0;    // index into sets_
        rhi::Buffer instances = {};
        uint32_t count = 0, detail = 0, blades = 1;
    };
    struct Frame {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };

    bool createBuffer(Buffer& out, const char* name, uint64_t bytes, rhi::BufferUsage usage);
    rhi::ResourceSet allocateSet(Frame& frame);
    // For this view: without the code of the light probes, decals, ... it has none of (LeanPipelines.h).
    rhi::Pipeline drawPipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples);
    rhi::Pipeline pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp, uint32_t without = 0,
                           rhi::PipelineMode mode = rhi::PipelineMode::Default);  // 0 opaque, 1 prepass, 2 shadow
    void drawCamera(RGContext& c, const ExtensionDraw& d, int kind);
    uint64_t draw(rhi::CommandList& cmd, const std::vector<Draw>& draws, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);

    rhi::Device* device_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    std::unordered_map<uint64_t, rhi::Pipeline> pipelines_;
    LeanForms lean_;
    Buffer indices_;
    uint32_t firstIndex_[kDetails] = {};
    PlantBuffers plants_;
    Frame frames_[rhi::Device::kFramesInFlight];
    // this render
    std::vector<rhi::ResourceSet> sets_;
    std::vector<Draw> camera_;
    std::vector<std::vector<Draw>> cascades_;
    uint32_t drawCalls_ = 0, shadowDrawCalls_ = 0;
    uint64_t triangles_ = 0, shadowTriangles_ = 0;
};

}  // namespace me::render
