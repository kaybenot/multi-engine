#pragma once
// Render graph: a frame described as passes and the textures / buffers they use, instead of a
// hard-coded sequence of GPU commands. Every frame a render pipeline (me.render.universal)
// declares its passes, renderer features (from any package, in C++ or C#) add theirs at
// injection points, and the graph then
//
//   - drops passes whose results nobody uses (culling),
//   - creates the temporary textures passes asked for and reuses their memory: a texture is
//     only alive between its first and last use, after that the next one with the same size and
//     format gets the same image (and the images are kept between frames),
//   - puts every barrier and layout transition between passes (nothing to synchronize by hand),
//   - begins and ends rendering for raster passes (their render targets declared up front:
//     load / clear / store decided by the graph),
//   - measures each pass on the GPU (Profiler, Frame Debugger): every graph of every frame,
//   - puts a debug label around every pass (graphics debuggers, the Frame Debugger's tree),
//   - keeps the groups the renderer declares around its passes (beginGroup / RGGroup: "Shadows",
//     "Post-processing" > "Bloom"): the Frame Debugger's tree, the profiler's GPU track and the
//     labels in graphics debuggers show them; a group's GPU time is the span of its passes.
//
// Building a graph is cheap (a few microseconds for a few dozen passes): it is rebuilt every
// frame, so passes can come and go with settings, cameras and features. Commands go through the
// RHI (me/rhi/Rhi.h), so the same passes run on every backend.
//
//   RGTexture color = graph.importTexture("CameraColor", desc, state);
//   graph.addPass("Blur", RGPassType::Raster, [&](RGBuilder& b) {
//       RGTexture blurred = b.create("Blurred", {w / 2, h / 2, rhi::Format::RGBA8Unorm});
//       b.read(color);                        // sampled in the shader
//       b.setColor(0, blurred, RGLoad::DontCare);
//       return [=](RGContext& ctx) {          // records commands, inside the render pass
//           ctx.cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline); ... ctx.view(color) ...; ctx.cmd.draw(3, 1, 0, 0);
//       };
//   });
//   graph.compile();
//   graph.execute(cmd);
//
// Pass types:
//   Raster    the graph begins rendering into the declared color / depth targets (viewport and
//             scissor = their size) and ends it after the pass.
//   Compute   storage images / buffers, dispatch.
//   Transfer  copies and blits (TransferSrc / TransferDst).
//   Custom    anything else (e.g. several render passes into layers of an array): the graph only
//             puts barriers before it, the pass records the rest itself.
//
// Handles (RGTexture / RGBuffer) are only valid in the frame they were created in.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <span>
#include <string_view>
#include <vector>

#include "me/render/GpuCosts.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class RenderGraph;
class FrameCapture;

struct RGTexture {
    static constexpr uint32_t kNone = UINT32_MAX;
    uint32_t id = kNone;
    bool valid() const { return id != kNone; }
    explicit operator bool() const { return valid(); }
    bool operator==(const RGTexture&) const = default;
};

struct RGBuffer {
    static constexpr uint32_t kNone = UINT32_MAX;
    uint32_t id = kNone;
    bool valid() const { return id != kNone; }
    explicit operator bool() const { return valid(); }
    bool operator==(const RGBuffer&) const = default;
};

struct RGTextureDesc {
    uint32_t width = 1;
    uint32_t height = 1;
    rhi::Format format = rhi::Format::RGBA8Unorm;
    uint32_t layers = 1;  // > 1: a 2D array (sampled as an array, layerView() for each layer)
    uint32_t mips = 1;
    uint32_t samples = 1;  // > 1: a multisampled render target (MSAA)
    /// How the Frame Debugger shows the texture (normals, motion vectors, an atlas, ...). Not part
    /// of the texture itself: two textures differing only in this share pooled memory.
    rhi::VisualizeHint visualize = rhi::VisualizeHint::None;
    /// What a library outside the graph does with the texture besides the uses the passes declare.
    rhi::TextureUsage extraUsage = 0;
    bool operator==(const RGTextureDesc&) const = default;
    /// The same image (everything but the visualization hint).
    bool sameImage(const RGTextureDesc& o) const {
        return width == o.width && height == o.height && format == o.format && layers == o.layers && mips == o.mips && samples == o.samples;
    }
};

enum class RGPassType : uint8_t { Raster, Compute, Transfer, Custom };

// What happens to a render target's old content when a raster pass begins.
enum class RGLoad : uint8_t {
    Load,      // keep it (draw on top)
    Clear,     // clear to a color / depth
    DontCare,  // the pass overwrites every pixel
};

// How a pass uses a texture or buffer (decides layouts and barriers).
enum class RGUsage : uint8_t {
    Sampled,           // read in shaders (any stage)
    StorageRead,       // storage image / buffer (compute, fragment)
    StorageWrite,
    StorageReadWrite,
    ColorAttachment,   // render target (raster passes: setColor)
    DepthAttachment,   // depth test + write (setDepth)
    DepthRead,         // depth test only; may also be sampled in the same pass
    TransferSrc,
    TransferDst,
    // buffers only
    Uniform,
    Vertex,
    Index,
    Indirect,
};

// The state of an imported resource when the graph gets it, and (optionally) the state it must
// be left in after the frame.
struct RGImportedTexture {
    rhi::Texture image;
    rhi::TextureView view;                        // whole texture (2D, or 2D array when layers > 1)
    std::vector<rhi::TextureView> layerViews;     // arrays: one 2D view per layer (render targets)
    rhi::Layout layout = rhi::Layout::Undefined;  // Undefined: content not needed
    rhi::Stages stages = rhi::stage::AllCommands;  // last used by
    rhi::Access access = rhi::access::None;        // last writes
    // After the frame: transitioned to this layout (Undefined = left as the last pass used it).
    rhi::Layout finalLayout = rhi::Layout::Undefined;
    rhi::Stages finalStages = rhi::stage::FragmentShader;
    rhi::Access finalAccess = rhi::access::ShaderSampledRead;
};

struct RGImportedBuffer {
    rhi::Buffer buffer;
    uint64_t offset = 0;
    uint64_t size = UINT64_MAX;  // UINT64_MAX: to the end
    rhi::Stages stages = rhi::stage::None;
    rhi::Access access = rhi::access::None;
};

// Where an imported texture ended up (RenderGraph::finalState), for owners that keep textures
// between frames (shadow maps, history buffers).
struct RGTextureState {
    rhi::Layout layout = rhi::Layout::Undefined;
    rhi::Stages stages = rhi::stage::None;
    rhi::Access access = rhi::access::None;
};

// What a pass gets while it records.
struct RGContext {
    explicit RGContext(rhi::CommandList& list) : cmd(list) {}

    rhi::CommandList& cmd;
    uint32_t frameIndex = 0;          // 0..kFramesInFlight-1
    rhi::Extent extent{};             // raster passes: size of the render targets
    uint32_t colorCount = 0;          // raster passes: bound color targets
    rhi::Format colorFormats[8] = {};
    rhi::Format depthFormat = rhi::Format::Undefined;
    uint32_t samples = 1;             // raster passes: sample count of the render targets
    RenderGraph* graph = nullptr;

    rhi::Texture image(RGTexture t) const;
    rhi::TextureView view(RGTexture t) const;
    rhi::TextureView layerView(RGTexture t, uint32_t layer) const;
    const RGTextureDesc& desc(RGTexture t) const;
    rhi::Buffer buffer(RGBuffer b) const;
    uint64_t bufferOffset(RGBuffer b) const;
    uint64_t bufferSize(RGBuffer b) const;
};

using RGExecute = std::function<void(RGContext&)>;

// Declares what a pass uses (inside addPass's setup function).
class RGBuilder {
public:
    // A temporary texture, alive from the first pass that uses it to the last one.
    RGTexture create(std::string_view name, const RGTextureDesc& desc);
    RGBuffer createBuffer(std::string_view name, uint64_t size);

    RGTexture read(RGTexture t, RGUsage usage = RGUsage::Sampled);
    RGTexture write(RGTexture t, RGUsage usage = RGUsage::StorageWrite);
    RGTexture readWrite(RGTexture t, RGUsage usage = RGUsage::StorageReadWrite);
    RGBuffer read(RGBuffer b, RGUsage usage = RGUsage::StorageRead);
    RGBuffer write(RGBuffer b, RGUsage usage = RGUsage::StorageWrite);

    // Raster passes: render targets. `layer`: one layer of an array texture.
    void setColor(uint32_t slot, RGTexture t, RGLoad load = RGLoad::Load, std::array<float, 4> clear = {0, 0, 0, 0}, uint32_t layer = 0);
    void setDepth(RGTexture t, RGLoad load = RGLoad::Load, float clear = 1.0f, bool write = true, uint32_t layer = 0);

    // The pass has effects outside the graph (e.g. it reads back data): never culled.
    void sideEffects();
    // The label groups in its commands are different things (the sun's shadows, the lamps'): the GPU costs list each.
    void costPerLabel();

    const RGTextureDesc& desc(RGTexture t) const;

private:
    friend class RenderGraph;
    RGBuilder(RenderGraph& graph, uint32_t pass) : graph_(graph), pass_(pass) {}
    RenderGraph& graph_;
    uint32_t pass_;
};

// What the graph did last frame (Frame Debugger, Profiler).
struct RGResourceUse {
    uint32_t resource = 0;  // index into RGExecutionInfo::resources
    RGUsage usage = RGUsage::Sampled;
    bool write = false;
};
struct RGPassInfo {
    std::string name;
    RGPassType type = RGPassType::Raster;
    bool culled = false;
    uint32_t group = UINT32_MAX;  // innermost group (RGExecutionInfo::groups), UINT32_MAX = none
    uint32_t occurrence = 0;      // earlier passes of the same name in the same group (0 = the first)
    // What the pass added to the frame: from the end of the passes before it (or its begin, when that is later) to its own
    // end. The GPU begins a pass while the ones before still run, so a pass's own begin to its end would count their work
    // again, and the times of all passes would add up to more than the frame.
    float gpuMs = -1.0f;  // a few frames old; -1 = not measured
    // These two moments (ns in the device's timestamp domain; 0 = not measured)
    uint64_t gpuBeginNs = 0, gpuEndNs = 0;
    std::vector<std::string> reads, writes;  // resource names
    std::vector<RGResourceUse> uses;         // every declared use
    uint32_t barriers = 0;                   // barriers the graph put before it
};
// A texture or buffer of one execution of the graph.
struct RGResourceInfo {
    std::string name;
    bool buffer = false;
    bool imported = false;
    RGTextureDesc desc;        // textures
    uint64_t size = 0;         // buffers: bytes; textures: bytes of mip 0 of all layers
    uint32_t firstPass = UINT32_MAX, lastPass = 0;  // kept passes that use it
    rhi::Texture texture;      // the image it was placed in (transient: a pooled image)
    rhi::Buffer bufferHandle;
    int pooled = -1;           // transient: index of the pooled image / buffer (shared by aliases)
};
// A group of passes (RenderGraph::beginGroup).
struct RGGroupInfo {
    std::string name;
    uint32_t parent = UINT32_MAX;  // the enclosing group, UINT32_MAX = top level
    uint32_t depth = 0;            // 0 = top level
};
// One execution (compile + execute) of the graph: a camera, a view, a preview.
struct RGExecutionInfo {
    std::string label;  // RenderGraph::setLabel ("Scene view", "Game view", ...)
    std::vector<RGPassInfo> passes;
    std::vector<RGGroupInfo> groups;  // in the order they were opened
    std::vector<RGResourceInfo> resources;  // textures first, then buffers (RGBuffer id + texture count)
    uint32_t textureCount = 0;
    float gpuMs = -1.0f;  // sum of the measured passes
};
struct RGStats {
    uint32_t passes = 0, culled = 0;
    uint32_t textures = 0;       // transient textures used this frame
    uint32_t pooledImages = 0;   // images in the pool (several textures may share one)
    uint64_t pooledBytes = 0;
    uint32_t barriers = 0;
};

class RenderGraph {
public:

    RenderGraph();
    ~RenderGraph();
    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    void init(rhi::Device& device);
    void shutdown();  // destroys pooled images (deferred: the GPU may still use them)

    // ---- building (every frame)
    // Forgets the previous frame's passes. frameIndex: the frame in flight being recorded.
    void begin(uint32_t frameIndex);
    /// Names the next execution (the Frame Debugger's tree, the profiler's GPU track): "Scene view",
    /// "Game view", "Preview". Kept until changed.
    void setLabel(std::string_view label) { label_.assign(label); }
    const std::string& label() const { return label_; }
    RGTexture importTexture(std::string_view name, const RGTextureDesc& desc, const RGImportedTexture& state);
    RGBuffer importBuffer(std::string_view name, const RGImportedBuffer& state);
    RGTexture createTexture(std::string_view name, const RGTextureDesc& desc);  // same as RGBuilder::create

    // setup() declares the pass's resources and returns what records its commands (may be empty).
    void addPass(std::string_view name, RGPassType type, const std::function<RGExecute(RGBuilder&)>& setup);

    // Groups of passes: every pass added between beginGroup and its endGroup belongs to the group;
    // groups nest. Only names and indices (no work in the frame); a group left open is an error
    // (logged in debug builds, closed at compile()). Use RGGroup for a scope:
    //   RGGroup bloom(graph, "Bloom");
    //   graph.addPass("Bloom Down", ...);  // "Bloom Down #1", "#2", ... in the Frame Debugger
    void beginGroup(std::string_view name);
    void endGroup();

    // Named handles passes share ("CameraColor", "CameraDepth", ...): set by whoever creates a
    // texture, found by the passes that use it (invalid handle when unknown).
    void setTexture(std::string_view key, RGTexture t);
    RGTexture texture(std::string_view key) const;
    void setBuffer(std::string_view key, RGBuffer b);
    RGBuffer buffer(std::string_view key) const;

    const RGTextureDesc& desc(RGTexture t) const;
    const std::string& name(RGTexture t) const;
    bool isImported(RGTexture t) const;

    // ---- running
    // Culls, places textures in the pool, plans barriers. After this the graph cannot change.
    void compile();
    // Records every pass that survived culling into `cmd`.
    void execute(rhi::CommandList& cmd);
    // After execute(): the state an imported texture was left in.
    RGTextureState finalState(RGTexture t) const;

    // ---- information about the last executed frame
    /// The passes of the latest execution.
    const std::vector<RGPassInfo>& passInfo() const;
    const RGStats& stats() const { return stats_; }
    rhi::Device& device() const { return *device_; }
    /// Every execution of the previous complete frame (scene view, game view, ...), with GPU times
    /// a few frames old.
    std::span<const RGExecutionInfo> lastFrame() const { return {last_.data(), lastCount_}; }
    /// The executions of the frame being recorded so far.
    std::span<const RGExecutionInfo> currentFrame() const { return {current_.data(), currentCount_}; }

private:
    friend class RGBuilder;
    friend struct RGContext;

    struct Access {
        uint32_t resource;
        bool buffer;
        RGUsage usage;
        bool write;
    };
    struct Attachment {
        RGTexture texture;
        RGLoad load = RGLoad::Load;
        std::array<float, 4> clear{};
        uint32_t layer = 0;
        bool depthWrite = true;
    };
    struct Pass {
        std::string name;
        RGPassType type = RGPassType::Raster;
        uint32_t group = UINT32_MAX;
        uint32_t occurrence = 0;
        RGExecute execute;
        std::vector<Access> accesses;
        Attachment colors[8];
        uint32_t colorCount = 0;
        Attachment depth;
        bool hasDepth = false;
        bool sideEffects = false;
        bool costPerLabel = false;
        bool culled = false;
        // planned by compile()
        std::vector<rhi::TextureBarrier> imageBarriers;
        std::vector<rhi::BufferBarrier> bufferBarriers;
        std::vector<uint32_t> imageBarrierTargets, bufferBarrierTargets;  // texture / buffer of each barrier
        std::vector<std::pair<uint32_t, rhi::Layout>> endLayouts;  // frame captures: textures' layouts after it
    };
    struct PooledImage;
    struct Texture {
        std::string name;
        RGTextureDesc desc;
        bool imported = false;
        RGImportedTexture import;
        rhi::TextureUsage usage = 0;  // transient: everything the frame does with it
        int pooled = -1;              // index into pool_ (transient)
        uint32_t firstUse = UINT32_MAX, lastUse = 0;
        // barrier tracking
        rhi::Layout layout = rhi::Layout::Undefined;
        rhi::Stages writeStages = 0, readStages = 0, visibleStages = 0;
        rhi::Access writeAccess = 0;
        bool content = false;         // holds data worth keeping (else transitions may discard)
    };
    struct Buffer {
        std::string name;
        bool imported = false;
        RGImportedBuffer import;
        uint64_t size = 0;
        int pooled = -1;
        uint32_t firstUse = UINT32_MAX, lastUse = 0;
        rhi::Stages writeStages = 0, readStages = 0, visibleStages = 0;
        rhi::Access writeAccess = 0;
    };
    struct PooledImage {
        RGTextureDesc desc;
        rhi::TextureUsage usage = 0;
        rhi::Texture image;
        rhi::TextureView view;
        std::vector<rhi::TextureView> layerViews;
        uint64_t bytes = 0;
        uint64_t lastFrame = 0;
        bool busy = false;
        // state at the end of its last use (the next user's barrier starts here)
        rhi::Stages stages = rhi::stage::None;
        rhi::Access access = 0;
        bool captureOwned = false;  // made for a captured frame: handed to the capture afterwards
    };
    struct PooledBuffer {
        uint64_t size = 0;
        rhi::Buffer buffer;
        uint64_t lastFrame = 0;
        bool busy = false;
        rhi::Stages stages = rhi::stage::None;
        rhi::Access access = 0;
        bool captureOwned = false;
    };

    uint32_t addTexture(std::string_view name, const RGTextureDesc& desc);
    void use(uint32_t pass, uint32_t resource, bool buffer, RGUsage usage, bool write);
    int acquireImage(const Texture& t);
    int acquireBuffer(const Buffer& b);
    void destroyPooled(PooledImage& image);
    void planBuffer(Pass& pass, Buffer& b, RGUsage usage, bool write);
    void readTimings(uint32_t slot);
    void fillInfo(RGExecutionInfo& info);
    // frame captures (FrameCapture.h): only while a captured frame is recorded
    void captureStart(const RGExecutionInfo& info);
    void captureBefore(rhi::CommandList& cmd, uint32_t pass);
    void captureAfter(rhi::CommandList& cmd, uint32_t pass);
    void captureFinish();

    rhi::Device* device_ = nullptr;
    uint32_t frameIndex_ = 0;
    uint64_t frame_ = 0;
    bool compiled_ = false;
    std::vector<Pass> passes_;
    std::vector<Texture> textures_;
    std::vector<Buffer> buffers_;
    std::vector<std::pair<std::string, RGTexture>> namedTextures_;
    // groups of this execution (names kept between frames: no allocation once warmed up)
    std::vector<RGGroupInfo> groups_;
    size_t groupCount_ = 0;
    std::vector<uint32_t> groupStack_;
    std::vector<uint32_t> openLabels_;  // execute(): the groups whose debug label is open
    std::string groupScratch_;
    void groupLabels(rhi::CommandList& cmd, uint32_t group);
    std::vector<std::pair<std::string, RGBuffer>> namedBuffers_;
    std::vector<PooledImage> pool_;
    std::vector<PooledBuffer> bufferPool_;
    RGStats stats_;
    std::string label_ = "Render graph";
    // executions: this device frame's and the previous one's (vectors reused between frames)
    std::vector<RGExecutionInfo> current_, last_;
    size_t currentCount_ = 0, lastCount_ = 0;
    uint64_t currentFrame_ = UINT64_MAX;
    // GPU timing: two timestamps per measured pass, a range of the pool per frame in flight; every
    // execution of a frame is measured, the pool grows when a frame has more passes
    rhi::QueryPool timestamps_;
    float timestampPeriodNs_ = 0.0f;
    uint32_t timedCapacity_ = 0;  // passes per frame slot
    uint32_t timedNeeded_ = 0;    // the most passes a frame wanted
    struct TimedPass {
        std::string label, name;  // execution label, pass name (or a label group's text)
        std::string groups;       // the pass's groups, outermost first, separated by '\x1f' ("" = none)
        uint32_t execution = 0;   // earlier executions of the frame with the same label
        uint32_t occurrence = 0;  // the same name earlier in the same execution
        uint16_t depth = 0;       // 0: a pass; 1..: a label group inside it (profiler recording, RGBuilder::costPerLabel)
        bool cost = false;        // a label group with a cost of its own
    };
    struct TimedSlot {
        uint64_t frame = 0;  // device frame number + 1 (0 = never)
        uint64_t statistics = 0;  // the same frame's number in the performance statistics (perf::frames())
        bool costs = false;       // GpuCosts wants them
        std::vector<TimedPass> passes;
        size_t count = 0;
        bool reset = false;  // its queries were reset this frame
    };
    TimedSlot timed_[rhi::Device::kFramesInFlight];
    struct Measured {
        std::string label, name, groups;
        uint32_t execution = 0;
        uint32_t occurrence = 0;
        uint16_t depth = 0;
        bool cost = false;
        float ms = 0;
        uint64_t beginNs = 0, endNs = 0;
    };
    // the profiler's GPU track: a pass's label groups get timestamps of their own
    void spliceTimedLabels(rhi::CommandList& from, rhi::CommandList& to, TimedSlot& slot, uint32_t queryBase, const std::string& groups, bool cost);
    void groupPath(uint32_t group, std::string& out) const;
    void sendGpuZones(uint32_t slot);
    void sendCosts(uint64_t frame);
    GpuCostSource costs_;
    rhi::CommandList labelList_;
    std::vector<int> labelStack_;
    std::vector<Measured> lastTimes_;  // the latest results (a few frames old)
    std::vector<uint64_t> timestampScratch_;
    // frame capture of this execution (null: a normal frame)
    FrameCapture* capture_ = nullptr;
    size_t captureGraph_ = 0;
    rhi::CommandList passList_;  // a captured pass records here first
    // execute(): barrier lists reused between passes
    std::vector<rhi::TextureBarrier> images_;
    std::vector<rhi::BufferBarrier> buffersScratch_;
};

// A group of passes for the scope of a block (RenderGraph::beginGroup / endGroup).
class RGGroup {
public:
    RGGroup(RenderGraph& graph, std::string_view name) : graph_(graph) { graph_.beginGroup(name); }
    ~RGGroup() { graph_.endGroup(); }
    RGGroup(const RGGroup&) = delete;
    RGGroup& operator=(const RGGroup&) = delete;

private:
    RenderGraph& graph_;
};

}  // namespace me::render
