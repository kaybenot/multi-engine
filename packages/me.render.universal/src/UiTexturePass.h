#pragma once
// Rasterizes UI triangles (me/render/UiTexture.h) into RGBA8 pictures, one per render texture: shaders/uitexture.slang.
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
    struct FrameData {
        rhi::Buffer vertices, indices;
        uint64_t vertexBytes = 0, indexBytes = 0;  // capacity
        uint64_t vertexUsed = 0, indexUsed = 0;    // this frame
        rhi::ResourceSetPool pool;
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::Buffer> staging;  // uploads of this frame (destroyed when the slot comes round again)
    };
    rhi::TextureView imageView(rhi::CommandList& cmd, FrameData& f, const UiImage& image);
    bool reserve(FrameData& f, uint64_t vertexBytes, uint64_t indexBytes);
    void destroyPicture(Picture& p);

    rhi::Device* device_ = nullptr;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    rhi::Pipeline pipeline_;
    rhi::Sampler sampler_;
    rhi::Texture white_;
    rhi::TextureView whiteView_;
    FrameData frames_[rhi::Device::kFramesInFlight];
    std::unordered_map<uint64_t, Picture> pictures_;  // by render texture
    std::unordered_map<uint64_t, CpuImage> images_;   // by UiImage::key
};

}  // namespace me::render
