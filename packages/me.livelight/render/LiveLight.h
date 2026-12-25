#pragma once
// The renderer extension "me.livelight" (docs/design/live-light.md): keeps the light of places in the world (the cache), and
// answers the renderer with rays: light from the surroundings, reflections, the sun's shadows (shaders/livelight.slang).
#include <memory>
#include <unordered_map>
#include <vector>

#include "LiveScene.h"
#include "me/render/RendererExtension.h"

namespace me::render {

class LiveLight final : public RendererExtension {
public:
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) override;
    void shutdown() override;
    ExtensionTracing tracesLight(const ExtensionFrame& frame) override;
    bool recordTracedLight(const ExtensionTraceInputs& in, RGTexture lightA, RGTexture lightB) override;
    bool recordTracedReflections(const ExtensionTraceInputs& in, RGTexture screen, RGTexture out) override;
    bool recordTracedShadows(const ExtensionTraceInputs& in, RGTexture out) override;

    /// Why nothing is traced on this device ("": it is).
    static std::string unavailable(const rhi::Caps& caps);

private:
    enum Pass { Sweep, Arguments, Update, Trace, Reflect, Sun, PassCount };
    struct Buffer {
        rhi::Buffer buffer = {};
        uint8_t* mapped = nullptr;
        uint64_t size = 0;
    };
    // Memory the CPU writes for one frame in flight, and the sets of its passes.
    struct Frame {
        std::vector<Buffer> blocks;
        size_t block = 0;
        uint64_t used = 0;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        uint64_t number = UINT64_MAX;
    };
    // Where a view's light came from in its last frame (LIVE_BINS directions for every 8 x 8 pixels), by its turn in the frame.
    struct Guide {
        Buffer buffers[2];
        uint32_t width = 0, height = 0;  // pixels
        uint32_t now = 0;
        uint64_t used = UINT64_MAX;      // device frame
    };
    struct View;  // what the passes of a view share
    void destroy(Buffer& b);
    uint8_t* upload(uint64_t bytes, rhi::Buffer& buffer, uint64_t& offset);
    rhi::ResourceSet allocateSet();
    bool prepareCache(uint32_t places, uint32_t updates);
    std::shared_ptr<View> prepareView(const ExtensionTraceInputs& in);
    void dispatch(rhi::CommandList& cmd, const View& v, Pass pass, std::span<const rhi::ResourceWrite> own, uint32_t x, uint32_t y, bool indirect = false);

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler sampler_ = {};
    rhi::Pipeline pipelines_[PassCount] = {};
    uint64_t alignment_ = 256;
    LiveScene scene_;
    Frame frames_[rhi::Device::kFramesInFlight];
    uint32_t frameIndex_ = 0;
    std::vector<std::pair<std::shared_ptr<LiveGround>, uint64_t>> grounds_;  // kept while views show them

    // the cache
    Buffer keys_, places_, requests_, arguments_;
    uint32_t placeCount_ = 0, listSize_ = 0;
    bool clear_ = true;          // its content is no one's
    bool placed_ = false;
    Vec3 cacheOrigin_;           // world position its space counts from
    uint32_t tick_ = 0;          // frames it was used
    uint32_t sweepAt_ = 0;
    uint64_t updated_ = UINT64_MAX;  // device frame of the last update
    std::vector<Guide> guides_;
    size_t nextGuide_ = 0;
    std::shared_ptr<View> view_;     // of the render() that is recording
};

}  // namespace me::render
