#pragma once
// The renderer extension "me.livelight": keeps the light of places in the world (the cache), and answers the renderer with it
// and with rays. Two ways to find the light from the surroundings:
//   live light         rays from the pixels, lit by the cache where they hit; reflections, the sun's shadows. Needs ray tracing
//                      units (docs/design/live-light.md, shaders/livelight.slang)
//   the surface cache  the surfaces in view have places too, and pixels only look them up. On every graphics card of the Full
//                      tier (docs/design/surface-cache-gi.md, shaders/surfacecache.slang, surfacecachetree.slang)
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
    ExtensionHome tracedHome(const ExtensionTraceInputs& in, uint32_t was) override;
    bool recordTracedMemory(const ExtensionTraceInputs& in, RGTexture probes, RGTexture distances, bool all) override;

    /// Why nothing is traced on this device ("": it is). Without ray tracing units only the surface cache runs.
    static std::string unavailable(const rhi::Caps& caps);

private:
    enum Pass { Sweep, Arguments, Update, Trace, Reflect, Sun, PatchSweep, PatchArguments, PatchAsk, PatchPlan, PatchStart, PatchShoot, PatchUpdate, PatchFilter, PatchGather, PatchReflect, Memory, PassCount };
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
    bool createPipelines(Pass first, Pass end);
    bool pipelinesReady(Pass first, Pass end) const;
    bool prepareCache(uint32_t places, uint32_t updates, bool patches);
    std::shared_ptr<View> prepareView(const ExtensionTraceInputs& in);
    void beginCache(rhi::CommandList& cmd, View& view);
    bool recordPatches(const ExtensionTraceInputs& in, const std::shared_ptr<View>& view, RGTexture lightA, RGTexture lightB);
    void dispatch(rhi::CommandList& cmd, const View& v, Pass pass, std::span<const rhi::ResourceWrite> own, uint32_t x, uint32_t y, bool indirect = false);
    void dispatchMemory(RGContext& c, const View& v, RGTexture probes, RGTexture distances);

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler sampler_ = {};
    rhi::Pipeline pipelines_[PassCount] = {};
    std::string shaderDirectory_;
    bool ownTree_ = false;       // no ray tracing units: rays walk a tree of our own
    bool patchPipelines_ = false;  // asked for (when a view first wants the surface cache)
    bool memoryPipeline_ = false;  // asked for (when a view first has screen-space GI)
    bool cached_ = false;          // this view asks the cache
    bool traces_ = false, patches_ = false;  // this view: live light's rays from the pixels, the surface cache
    uint64_t alignment_ = 256;
    LiveScene scene_;
    LiveCarriers carriers_;
    std::vector<LiveCarriers::Body> bodies_;  // for them, in the cache's space
    Frame frames_[rhi::Device::kFramesInFlight];
    uint32_t frameIndex_ = 0;
    std::vector<std::pair<std::shared_ptr<LiveGround>, uint64_t>> grounds_;  // kept while views show them

    // the cache
    Buffer keys_, places_, requests_, arguments_;
    Buffer patchData_, patchGuides_, patchWork_, patchFound_;  // what the surface cache knows besides (else a few bytes, to have something bound)
    bool withPatches_ = false;
    uint32_t placeCount_ = 0, listSize_ = 0;
    bool clear_ = true;          // its content is no one's
    bool placed_ = false;
    Vec3 cacheOrigin_;           // world position its space counts from
    uint32_t tick_ = 0;          // frames it was used
    struct Lamp {  // as the averages in the cache know it
        Vec3 position;       // the cache's space
        float light = 0.0f;  // follows the lamp in about 12 frames
        float range = 0.0f;
        uint32_t seen = 0;
    };
    std::unordered_map<uint64_t, Lamp> lamps_;
    bool lampsKnown_ = false;
    struct Wake {  // around what changed lately, no patch rests
        Vec3 position;  // the cache's space
        float radius = 0.0f;
        uint32_t until = 0;
    };
    std::vector<Wake> wakes_;
    Vec3 sun_;  // direction times brightness, some frames behind
    uint32_t sunUntil_ = 0;
    void wake(Vec3 position, float radius);
    void wakePatches(const SceneLighting& lighting, Vec3 shift, float (&out)[8][4]);
    void switchedLamps(const std::vector<SceneLight>& lights, Vec3 shift, float (&out)[8][4]);
    uint32_t sweepAt_ = 0;
    uint64_t updated_ = UINT64_MAX;  // device frame of the last update
    uint32_t freshUntil_ = 0;        // tick_
    bool half_ = false;              // the rays of the last frame wait for what follows them (PatchQuality::frames)
    bool shot_ = false;              // (they were really shot: known while the passes run)
    bool wasComplete_ = false;       // the scene, then
    std::vector<Guide> guides_;
    size_t nextGuide_ = 0;
    std::shared_ptr<View> view_;     // of the render() that is recording
};

}  // namespace me::render
