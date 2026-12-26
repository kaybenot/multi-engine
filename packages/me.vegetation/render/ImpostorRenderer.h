#pragma once
// Impostors: plants far away as flat pictures of their model (shaders/impostor.slang), part of the renderer extension
// "me.vegetation". The pictures are taken the first time a plant is seen that far, on the GPU, with the model's own
// materials (SceneRenderer::recordSurfaces), and kept while the plant is drawn. The function that hands the near plants to the
// renderer (VegetationItems.cpp) leaves the far ones to this: whole cells of them are one draw each.
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "PlantBuffers.h"
#include "me/render/PostProcess.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/Shadows.h"
#include "me/vegetation/VegetationStore.h"

namespace me {
class World;
}

namespace me::render {

class ImpostorRenderer {
public:
    // The far plants of one terrain and kind, for the cameras of one collectExtensionItems().
    struct Group {
        uint64_t pictures = 0;           // Pictures::key
        Vec3 origin;                     // the terrain's corner, world space
        float reach = 0.0f, density = 1.0f, wind = 0.0f, shadows = 0.0f;  // m, share, amount, m
        float size = 0.0f;               // m from its foot a plant may reach
        struct Cell {
            std::shared_ptr<const PlantCell> plants;
            uint32_t count = 0;          // of its first plants: the ones that are drawn at its distance
            Vec3 boundsMin, boundsMax;   // from the corner, with the size of the plants
        };
        std::vector<Cell> cells;         // where all of them are far
        std::vector<PlantInstance> single;  // of cells that have near ones too
    };
    struct Scene {
        const World* world = nullptr;
        std::vector<Vec3> cameras;
        std::vector<Group> groups;
    };
    // The pictures of a model, for the caller that has its items; radius 0: none (not made yet, or its materials cannot).
    struct Model {
        uint64_t key = 0;
        Vec3 center;
        float radius = 0.0f;
    };

    ImpostorRenderer();
    ~ImpostorRenderer();
    // The one of a renderer (nullptr: it has none).
    static ImpostorRenderer* of(const SceneRenderer& renderer);

    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error);
    void shutdown();
    // Asks for the pictures of a model: made in one of the next frames, once all of it is loaded.
    Model model(const std::vector<DrawItem>& parts);
    void setScene(Scene scene);
    bool prepare(const ExtensionFrame& f, const World* world);
    void drawPrepass(RGContext& c, const ExtensionDraw& d) { drawCamera(c, d, 1); }
    void drawOpaque(RGContext& c, const ExtensionDraw& d) { drawCamera(c, d, 0); }
    void drawShadows(const ExtensionShadowDraw& d);
    void prewarm(const ExtensionPrewarm& p);
    void addStats(RenderStats& stats) const;
    void invalidate();  // a model, a material or a texture changed: new pictures

    static constexpr uint32_t kViews = 8, kTile = 128, kMips = 5;  // (shaders/impostor.slang, impostorpack.slang)

private:
    struct Pictures {
        std::vector<DrawItem> parts;
        Vec3 center;
        float radius = 0.0f;
        bool ready = false, failed = false;
        uint64_t used = 0;
        GpuResources::Image color, normal;
    };
    struct Draw {
        uint32_t set = 0;
        rhi::Buffer instances = {};
        uint64_t offset = 0;
        uint32_t count = 0;
    };
    struct Frame {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };

    void free(Pictures& p);
    void take(const ExtensionFrame& f, uint64_t key, Pictures& p);  // records the passes that make them
    void pack(RGContext& c, const Pictures& p, const RGTexture (&from)[3], uint32_t frameIndex);
    rhi::ResourceSet allocateSet(uint32_t frameIndex, rhi::ResourceSetLayout layout);
    rhi::Pipeline packPipeline(bool shrink);
    // For this view: without the code of the light probes, decals, ... it has none of (LeanPipelines.h).
    rhi::Pipeline drawPipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples);
    rhi::Pipeline pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp, uint32_t without = 0,
                           rhi::PipelineMode mode = rhi::PipelineMode::Default);  // 0 opaque, 1 prepass, 2 shadow
    void drawCamera(RGContext& c, const ExtensionDraw& d, int kind);
    void draw(rhi::CommandList& cmd, const std::vector<Draw>& draws, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset);

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {}, packSetLayout_ = {};
    rhi::PipelineLayout layout_ = {}, packLayout_ = {};
    std::unordered_map<uint64_t, rhi::Pipeline> pipelines_;
    LeanForms lean_;
    rhi::Pipeline packPipelines_[2] = {};
    std::unordered_map<uint64_t, Pictures> pictures_;
    std::vector<Scene> scenes_;               // the newest last
    PlantBuffers plants_;
    Frame frames_[rhi::Device::kFramesInFlight];
    // this render
    std::vector<rhi::ResourceSet> sets_;
    std::vector<Draw> camera_;
    std::vector<std::vector<Draw>> cascades_;
    uint32_t drawCalls_ = 0, shadowDrawCalls_ = 0;
    uint64_t instances_ = 0, shadowInstances_ = 0;
};

}  // namespace me::render
