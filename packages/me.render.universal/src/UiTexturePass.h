#pragma once
// Rasterizes UI triangles (me/render/UiTexture.h) into RGBA8 pictures, one per render texture: shaders/uitexture.slang.
// Layers (soft-edged and image masks) share pages: the layers of a frame are placed next to each other in a page and
// drawn in one pass over transparent black, then a second pass writes each through its mask into the page's result, which
// the UI samples (shaders/uimask.slang). A layer that shows another layer goes into a later page.
// SceneRenderer owns one (made the first time a UI is drawn into a texture) and copies each picture into its render
// texture (SceneRenderer::drawUiTextures).
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/UiTexture.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class UiTexturePass {
public:
    UiTexturePass() = default;
    ~UiTexturePass() { shutdown(); }
    UiTexturePass(const UiTexturePass&) = delete;
    UiTexturePass& operator=(const UiTexturePass&) = delete;

    bool init(rhi::Device& device, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    bool ready() const { return device_ != nullptr; }

    // Records `draw` into a picture of width x height (outside render passes). Returns the picture, in TransferSrc
    // layout, to be copied (nothing when there was nothing to draw into).
    rhi::Texture record(rhi::CommandList& cmd, uint32_t frameIndex, const UiTextureDraw& draw, uint32_t width, uint32_t height);

    // A masked layer: its place in a page this frame. `image`: the mask image's view (UiMaskKind::Image).
    bool queueLayer(UiLayerDraw draw, rhi::TextureView image, bool srgbImage, uint64_t uiFrame, UiLayer& out);
    rhi::TextureView layerView(uint64_t uiTexture) const;
    // Draws the queued layers (outside render passes); their pages are readable afterwards.
    void drawLayers(rhi::CommandList& cmd, uint32_t frameIndex);

    // Once a frame after the records: forgets pictures and images not used for a while.
    void endFrame();

private:
    struct Picture {
        rhi::Texture image;
        rhi::TextureView view;
        uint32_t width = 0, height = 0;
        uint64_t lastUse = 0;  // frame number
    };
    struct CpuImage {
        rhi::Texture image;
        rhi::TextureView view;
        uint32_t width = 0, height = 0;
        uint64_t lastUse = 0;
    };
    struct Layer {
        UiLayerDraw draw;
        rhi::TextureView image;
        bool srgbImage = false;
        uint32_t x = 0, y = 0;  // in its page
    };
    struct Page {
        rhi::Texture content, result;
        rhi::TextureView contentView, resultView;
        uint64_t uiTexture = 0;  // the result as an ImTextureID
        uint32_t size = 0;
        uint32_t depth = 0;      // this frame: pages are drawn in this order (0: its layers show no other layer)
        uint32_t x = 0, y = 0, row = 0;  // where the next layer goes: rows of layers, the row's height
        std::vector<Layer> layers;
        uint64_t lastUse = 0;
    };
    // Resource sets of a frame: another pool whenever one is full.
    struct SetPools {
        std::vector<rhi::ResourceSetPool> pools;
        uint32_t used = 0;  // sets this frame
    };
    struct FrameData {
        rhi::Buffer vertices, indices, points;
        uint64_t vertexBytes = 0, indexBytes = 0, pointBytes = 0;  // capacity
        uint64_t vertexUsed = 0, indexUsed = 0, pointUsed = 0;     // this frame
        SetPools sets;
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::Buffer> staging;  // uploads of this frame (destroyed when the slot comes round again)
    };
    // A draw's triangles in the frame's buffers and the views its commands sample (uploaded before a pass begins).
    struct Prepared {
        bool geometry = false;
        uint64_t vertexOffset = 0, indexOffset = 0;
        std::vector<rhi::TextureView> views;
    };
    FrameData& frameData(uint32_t frameIndex);
    rhi::ResourceSet allocateSet(FrameData& f, rhi::ResourceSetLayout layout);
    Prepared prepare(rhi::CommandList& cmd, FrameData& f, const UiTextureDraw& draw);
    // Draws inside a pass: the draw's pixel (0, 0) at (x, y) of a target of targetWidth x targetHeight, cut to width x height.
    void drawTriangles(rhi::CommandList& cmd, FrameData& f, const UiTextureDraw& draw, const Prepared& p, uint32_t x, uint32_t y, uint32_t width,
                       uint32_t height, uint32_t targetWidth, uint32_t targetHeight);
    rhi::TextureView imageView(rhi::CommandList& cmd, FrameData& f, const UiImage& image);
    bool grow(rhi::Buffer& buffer, uint64_t& capacity, uint64_t needed, rhi::BufferUsage usage, const char* name);
    void destroyPicture(Picture& p);
    bool createPage(Page& p, uint32_t size);
    void destroyPage(Page& p);
    bool createMaskPipeline(const std::string& shaderDirectory);

    rhi::Device* device_ = nullptr;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    rhi::Pipeline pipeline_;
    rhi::Sampler sampler_;
    // masks (none: queueLayer refuses, the rest works)
    rhi::ResourceSetLayout maskSetLayout_;
    rhi::PipelineLayout maskLayout_;
    rhi::Pipeline maskPipeline_;
    rhi::Sampler imageSampler_;  // mask images: with their mip levels
    std::vector<Page> pages_;
    uint64_t layerFrame_ = UINT64_MAX;  // the UI frame that queued the layers
    rhi::Texture white_;
    rhi::TextureView whiteView_;
    FrameData frames_[rhi::Device::kFramesInFlight];
    std::unordered_map<uint64_t, Picture> pictures_;  // by render texture
    std::unordered_map<uint64_t, CpuImage> images_;   // by UiImage::key
};

}  // namespace me::render
