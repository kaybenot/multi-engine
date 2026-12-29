#pragma once
// The light probes' light of what the camera sees, asked once for every block of 2 x 2 pixels after the prepass
// (shaders/probescreen.slang, docs/design/light-probes.md): opaque surfaces read it from there (frame set binding 21, where
// screen-space GI has its light otherwise).
#include <cstdint>
#include <functional>
#include <unordered_map>

#include "me/render/RenderGraph.h"
#include "me/render/ScreenEffects.h"

namespace me::render {

class ProbeScreen {
public:
    // Without it (a missing shader, the Compat tier) surfaces ask the probes themselves.
    void init(rhi::Device& device, ScreenEffects* effects, rhi::ResourceSetLayout frameSetLayout);
    void shutdown();
    void dropTarget(uint32_t target);
    bool ready() const { return static_cast<bool>(pipeline_); }

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        RGTexture depth, normals;  // of every opaque surface, one sample per pixel
        const rhi::ResourceSet* frameSet = nullptr;
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;  // what the frame set reads (the sky's harmonics)
    };
    // Starts a view: nothing was asked for it yet.
    void beginView() { frame_ = {}; }
    void record(const Inputs& in);
    RGTexture texture() const { return frame_; }        // of this view (none: surfaces ask themselves)
    rhi::TextureView view(uint32_t target) const;

private:
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
        uint32_t width = 0, height = 0;
    };
    void destroy(Image& image);

    rhi::Device* device_ = nullptr;
    ScreenEffects* effects_ = nullptr;
    rhi::PipelineLayout layout_ = {};  // set 0: the frame set, set 1: the screen passes' layout
    rhi::Pipeline pipeline_ = {};
    std::unordered_map<uint32_t, Image> targets_;
    RGTexture frame_;
};

}  // namespace me::render
