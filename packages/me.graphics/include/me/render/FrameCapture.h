#pragma once
// Frame captures (the Frame Debugger): one frame of one or more render graphs, kept for inspection
// (docs/design/profiler-frame-debugger.md §5).
//
//   auto capture = std::make_shared<render::FrameCapture>(device, settings);
//   render::frameCaptureHub().request(capture);   // the next frame is captured
//   ...                                            // frames go on as usual
//   if (capture->complete()) { capture->graphs, capture->snapshots, ... }
//
// What a capture holds, all built from the render graph and the RHI command lists, never from
// knowledge of particular passes:
//
//   - every graph executed in the frame whose label matches the filter ("Scene view", ...),
//   - every pass: type, culled, GPU time, declared uses, and the bytes of its command list (the
//     graph's barriers, labels, render passes, draws, dispatches, copies),
//   - snapshots (GPU copies) of every resource the pass wrote, right after it, of every render pass
//     inside a pass (cascades, atlas tiles) right after its EndRendering, and of every imported
//     resource a pass reads, at the start of the frame,
//   - what the commands refer to (resource sets and their contents, pipelines with their state and
//     shader reflection, names), copied so it outlives the objects.
//
// While a graph records a captured frame its transient textures are not aliased: each has its own
// image, owned by the capture afterwards. Captures are slow (copies after every pass) and take GPU
// memory (Settings::memoryLimit); frames without one cost nothing extra.
#include <atomic>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/RenderGraph.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Debug.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// A copy of a resource (or of one render target) at one moment of the frame.
struct CaptureSnapshot {
    uint32_t resource = 0;  ///< index into CaptureGraph::resources
    rhi::Texture texture;   ///< the copy (textures); owned by the capture
    rhi::TextureView view;  ///< a view of the whole copy (Tex2D / Tex2DArray / Cube / Tex3D)
    rhi::Buffer buffer;     ///< the copy (buffers); owned by the capture
    uint32_t mip = 0, mipCount = 1;
    uint32_t layer = 0, layerCount = 1;
    uint32_t width = 0, height = 0, depth = 1;  ///< of the first copied mip
    uint64_t bytes = 0;
    uint64_t offset = 0;  ///< buffers: where in the buffer the copy starts
    std::string skipped;  ///< not copied: why (memory limit, format, usage); texture / buffer are empty then
};

enum class CaptureEventKind : uint8_t { Draw, Dispatch, Copy, Clear, Barrier, RenderPass, Label, Marker, Tag, State, Timing, Native };
const char* captureEventKindName(CaptureEventKind kind);

/// One command of a pass (draws, dispatches, copies, ...), in the order the GPU runs them.
struct CaptureEvent {
    uint32_t offset = 0;  ///< byte offset of the command's data in CapturePass::commands
    rhi::cmd::Op op = rhi::cmd::Op::Draw;
    CaptureEventKind kind = CaptureEventKind::State;
    uint32_t parent = UINT32_MAX;      ///< the enclosing label or render pass (event index), UINT32_MAX = the pass
    uint32_t renderPass = UINT32_MAX;  ///< index into CapturePass::renderPasses while inside one
    uint32_t end = UINT32_MAX;         ///< labels and render passes: the event that closes them
    uint32_t tag = UINT32_MAX;         ///< draws / dispatches: the ObjectTag event right before them
};

/// A render pass (BeginRendering .. EndRendering) inside a pass.
struct CaptureRenderPass {
    uint32_t begin = 0, end = 0;          ///< event indices
    std::vector<uint32_t> attachments;    ///< resources (CaptureGraph::resources) it renders to
    std::vector<uint32_t> snapshots;      ///< after its EndRendering (Custom passes; raster passes: CapturePass::after)
};

struct CapturePass {
    std::string name;
    RGPassType type = RGPassType::Raster;
    bool culled = false;
    uint32_t group = UINT32_MAX;  ///< innermost group (CaptureGraph::groups), UINT32_MAX = none
    uint32_t occurrence = 0;      ///< earlier passes of the same name in the same group
    float gpuMs = -1.0f;
    uint32_t barriers = 0;
    std::vector<RGResourceUse> uses;        ///< declared in the graph (resources: CaptureGraph::resources)
    std::vector<uint8_t> commands;          ///< the pass's command list (empty when culled)
    std::vector<CaptureEvent> events;
    std::vector<CaptureRenderPass> renderPasses;
    std::vector<uint32_t> written;          ///< resources it wrote: declared, copied / cleared into, rendered to, bound as storage
    std::vector<uint32_t> before;           ///< snapshots taken right before it (imported resources read for the first time)
    std::vector<uint32_t> after;            ///< snapshots taken right after it
    /// The layout of every declared texture it uses when it starts (replay sets them up so).
    std::vector<std::pair<uint32_t, rhi::Layout>> layoutsBefore;
};

struct CaptureResource {
    std::string name;
    bool buffer = false;
    bool imported = false;
    bool declared = true;          ///< in the graph; false: found in the commands (owned outside the graph)
    rhi::TextureDesc desc;         ///< textures (desc.name is not kept)
    rhi::VisualizeHint visualize = rhi::VisualizeHint::None;
    uint64_t size = 0;             ///< buffers: bytes; textures: bytes of every mip and layer
    rhi::Texture texture;          ///< the live resource (may be destroyed since: check `serial`)
    rhi::Buffer bufferHandle;
    uint64_t serial = 0;           ///< the live resource's identity (rhi::DebugRegistry), 0 = not recorded
    uint32_t firstPass = UINT32_MAX, lastPass = 0;
    int pooled = -1;               ///< transient in a normal frame: shares memory with others (aliasing)
    /// Snapshots in frame order: (pass index, snapshot); pass UINT32_MAX = the start of the frame.
    std::vector<std::pair<uint32_t, uint32_t>> history;
};

struct CaptureGraph {
    std::string label;
    std::vector<CapturePass> passes;
    std::vector<RGGroupInfo> groups;  ///< the renderer's groups of passes (RenderGraph::beginGroup)
    std::vector<CaptureResource> resources;
    RGStats stats;
    uint64_t aliasedBytes = 0;  ///< pooled memory of a normal frame (transient textures share it)
};

/// How a replay may run (FrameCapture::replay).
struct ReplayOptions {
    /// Replay even when a buffer the pass only reads or writes as storage / uniform data has no known
    /// content before the pass (it is zeroed then). Buffers used as indices, vertices or indirect
    /// arguments without known content always block the replay: garbage there can hang the GPU.
    bool allowUnknownContent = false;
    /// Read one texel of a resource's copy after the command (pixel history): CaptureReplay::probe.
    uint32_t probeResource = UINT32_MAX;
    uint32_t probeX = 0, probeY = 0, probeLayer = 0;
};

/// A pass replayed up to one of its commands (FrameCapture::replay): the textures it uses, as they
/// are right after that command.
struct CaptureReplay {
    uint32_t graph = UINT32_MAX, pass = UINT32_MAX, event = UINT32_MAX;
    /// (resource, its copy after the event): readable in shaders (ShaderReadOnly), owned by the
    /// capture until the replay slot moves to another pass (copies are reused within a pass).
    std::vector<std::pair<uint32_t, rhi::Texture>> textures;
    std::vector<std::string> notes;  ///< what could not be set up exactly (e.g. a resource's content before the pass)
    std::string error;               ///< empty: done
    /// The error can be overridden with ReplayOptions::allowUnknownContent ("Replay anyway").
    bool overridable = false;
    /// Submitted without waiting (replayAsync): the GPU may still be on it; poll() / wait().
    bool pending = false;
    uint64_t ticket = 0;
    double milliseconds = 0;         ///< CPU time to set it up and record it (+ the GPU wait when synchronous)
    /// ReplayOptions::probeResource: the texel after the command (valid once not pending).
    bool probeValid = false;
    float probe[4] = {};
    bool valid() const { return error.empty() && pass != UINT32_MAX; }
    /// Done and usable: its copies hold the state after the event.
    bool ready() const { return valid() && !pending; }
    rhi::Texture texture(uint32_t resource) const {
        for (const auto& [r, t] : textures)
            if (r == resource) return t;
        return {};
    }
};

/// One step of a pixel's history (FrameCapture::pixelHistory, PixelHistoryJob).
struct PixelHistoryEntry {
    uint32_t pass = 0, event = UINT32_MAX;  ///< event UINT32_MAX: the value at the start of the frame
    float value[4] = {};
    bool changed = false;
    std::string note;  ///< why it may not have changed (depth test, blending off / masked, ...)
};

/// The state the GPU is in at one event of a pass, worked out from the command stream.
struct CaptureState {
    rhi::Pipeline graphicsPipeline, computePipeline;
    struct BoundSet {
        rhi::ResourceSet set;
        rhi::PipelineLayout layout;
        std::vector<uint32_t> offsets;
    };
    BoundSet graphicsSets[8], computeSets[8];
    std::vector<uint8_t> pushConstants;  ///< bytes as pushed (offset 0 .. highest written)
    rhi::Buffer vertexBuffers[8];
    uint64_t vertexOffsets[8] = {};
    rhi::Buffer indexBuffer;
    uint64_t indexOffset = 0;
    rhi::IndexType indexType = rhi::IndexType::Uint32;
    rhi::Viewport viewport;
    rhi::Rect scissor;
    bool inRenderPass = false;
    rhi::RenderingInfo rendering;
    uint32_t tag = UINT32_MAX;  ///< the latest ObjectTag event
};

class FrameCapture {
public:
    struct Settings {
        /// Graphs to capture: their label ("Scene view"); empty = every graph of the frame.
        std::string filter;
        /// GPU memory the snapshots may take; beyond it snapshots are skipped (with a reason).
        uint64_t memoryLimit = 1536ull << 20;
        /// Buffers larger than this are not copied (their name and size are still shown).
        uint64_t bufferLimit = 64ull << 20;
    };

    FrameCapture(rhi::Device& device, const Settings& settings);
    ~FrameCapture();  // releases every copy and owned image (deferred: the GPU may still use them)
    FrameCapture(const FrameCapture&) = delete;
    FrameCapture& operator=(const FrameCapture&) = delete;

    enum class Status : uint8_t { Waiting, Recording, Complete };
    Status status() const { return status_.load(); }
    bool complete() const { return status() == Status::Complete; }
    rhi::Device& device() const { return device_; }
    const Settings& settings() const { return settings_; }

    uint64_t frameNumber = 0;          ///< the device frame captured
    std::string backend, tier, adapter;
    std::vector<CaptureGraph> graphs;
    std::vector<CaptureSnapshot> snapshots;
    std::vector<std::string> warnings;  ///< memory limit reached, formats not copied, ...
    uint64_t snapshotBytes = 0;
    double recordMs = 0;                ///< CPU time the capture added to the frame

    // What the commands refer to, copied when the frame was recorded.
    std::unordered_map<uint64_t, rhi::SetInfo> sets;
    std::unordered_map<uint64_t, rhi::PipelineInfo> pipelines;
    std::unordered_map<uint64_t, rhi::PipelineLayoutInfo> pipelineLayouts;
    std::unordered_map<uint64_t, rhi::SetLayoutInfo> setLayouts;
    std::unordered_map<uint64_t, rhi::ShaderInfo> shaders;
    std::unordered_map<uint64_t, rhi::ViewInfo> views;
    std::unordered_map<uint64_t, rhi::TextureInfo> textures;
    std::unordered_map<uint64_t, rhi::BufferInfo> buffers;
    /// Upload memory (frame data, material blocks, instances) as the frame wrote it: replay, buffers view.
    std::unordered_map<uint64_t, std::vector<uint8_t>> uploads;

    /// The GPU state at an event (walks the pass's commands from its start).
    CaptureState stateAt(const CapturePass& pass, uint32_t event) const;
    /// The same from a known state at an earlier event `from` (the window keeps checkpoints).
    CaptureState stateAt(const CapturePass& pass, uint32_t event, const CaptureState& state, uint32_t from) const;
    /// A command's data (after its header).
    const uint8_t* commandData(const CapturePass& pass, const CaptureEvent& e) const { return pass.commands.data() + e.offset; }
    /// Runs pass `pass` of graph `graph` again from its start up to (and including) command `event`,
    /// on copies of what it uses (resources the graph knows come from the snapshots before the pass,
    /// resource sets are made again from their recorded contents, Upload memory from the capture's
    /// copy): the live renderer is not touched. Devices with Caps::frameCaptureReplay only (Vulkan).
    /// Two slots: e.g. after a command and before it. Copies are made once per pass and slot and
    /// refreshed from the snapshots for every replay of the same pass.
    ///
    /// Safety: objects are checked by identity (handle + serial), so a newer object that got a
    /// destroyed one's handle is never used; content that is not known is zeroed, never garbage;
    /// buffers used as indices, vertices or indirect arguments without known content block the
    /// replay; indirect arguments the CPU can read are checked against sane limits first.
    ///
    /// replay() waits for the GPU; replayAsync() submits without waiting (CaptureReplay::pending,
    /// poll()): the editor does not freeze while the GPU replays.
    const CaptureReplay& replay(uint32_t graph, uint32_t pass, uint32_t event, int slot = 0, const ReplayOptions& options = {});
    const CaptureReplay& replayAsync(uint32_t graph, uint32_t pass, uint32_t event, int slot = 0, const ReplayOptions& options = {});
    /// Whether a slot's replay is done now (updates CaptureReplay::pending; reads the probe).
    bool poll(int slot);
    const CaptureReplay& lastReplay(int slot = 0) const { return replays_[slot & 1]; }
    /// Releases a slot's copies (deferred: the GPU may still use them). `onRelease` (the window's
    /// texture previews) hears about every texture before it goes.
    void releaseReplay(int slot);
    std::function<void(rhi::Texture)> onRelease;
    /// What wrote texel (x, y) of `resource` during the frame: every draw, dispatch, clear or copy of
    /// the passes that write it, with the value after it (replayed one by one; at most `maxEvents`).
    /// Waits for the GPU (tests, MCP tools); the window uses PixelHistoryJob.
    std::vector<PixelHistoryEntry> pixelHistory(uint32_t graph, uint32_t resource, uint32_t x, uint32_t y, uint32_t layer, size_t maxEvents = 256);
    /// One texel of a texture in ShaderReadOnly (not multisampled), decoded to floats; waits for the GPU.
    bool readTexel(rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t x, uint32_t y, uint32_t layer, uint32_t mip, float out[4]);
    /// Every object a capture keeps a record of, checked by identity: true when it still exists.
    bool textureAlive(rhi::Texture t) const;
    bool bufferAlive(rhi::Buffer b) const;

    /// The latest snapshot of a resource at the start of a pass (before it ran) / after it; UINT32_MAX = none.
    uint32_t snapshotBefore(const CaptureGraph& graph, uint32_t resource, uint32_t pass) const;
    uint32_t snapshotAfter(const CaptureGraph& graph, uint32_t resource, uint32_t pass) const;
    /// The resource of a texture / buffer handle in a graph (UINT32_MAX: not part of it).
    uint32_t findTexture(const CaptureGraph& graph, rhi::Texture texture) const;
    uint32_t findBuffer(const CaptureGraph& graph, rhi::Buffer buffer) const;
    std::string textureName(rhi::Texture t) const;
    std::string bufferName(rhi::Buffer b) const;

    // ---- recording (RenderGraph)
    /// A graph begins this frame: the index of the record it fills (graphs), -1 when the graph is
    /// not captured.
    int beginGraph(const std::string& label);
    /// Copies a texture's subresources into a new snapshot (recorded into `cmd`, outside render
    /// passes). `layout` / `stages`: the texture's layout and last stages now; it is left as it was.
    uint32_t snapshotTexture(rhi::CommandList& cmd, uint32_t resource, rhi::Texture texture, const rhi::TextureDesc& desc, rhi::Layout layout,
                             uint32_t mip, uint32_t mipCount, uint32_t layer, uint32_t layerCount);
    uint32_t snapshotBuffer(rhi::CommandList& cmd, uint32_t resource, rhi::Buffer buffer, uint64_t offset, uint64_t size);
    /// Takes ownership of a transient image / buffer the graph made for this frame.
    void own(rhi::Texture texture, rhi::TextureView view, std::span<const rhi::TextureView> layerViews);
    void own(rhi::Buffer buffer);
    /// After a graph executed: events of its passes, what its commands refer to, Upload memory.
    void finishGraph(CaptureGraph& graph);
    /// The frame is over (the hub): completes the capture.
    void finish();

private:
    friend class FrameCaptureHub;
    void buildEvents(CapturePass& pass);
    void collectReferences(const CapturePass& pass);
    // The copies of one pass in a replay slot (made once, refreshed for each replay of the pass).
    struct ReplayObjects {
        uint32_t graph = UINT32_MAX, pass = UINT32_MAX;
        std::vector<rhi::Texture> textures;
        std::vector<rhi::TextureView> views;
        std::vector<rhi::Buffer> buffers;
        rhi::ResourceSetPool pool;
        std::vector<rhi::ResourceSet> tables;  // resource tables have pools of their own
        rhi::Buffer probe;  // Readback: one texel (pixel history)
        // original -> copy
        std::unordered_map<uint64_t, rhi::Texture> texMap;
        std::unordered_map<uint64_t, rhi::Buffer> bufMap;
        std::unordered_map<uint64_t, rhi::TextureView> viewMap;
        std::unordered_map<uint64_t, rhi::ResourceSet> setMap;
        std::unordered_map<uint64_t, rhi::TextureDesc> copyDesc;  // copy -> its description
        // how each copy is filled before the pass runs
        struct TextureFill {
            rhi::Texture copy;
            uint32_t snapshot = UINT32_MAX;  // the snapshot before the pass, or UINT32_MAX: cleared to zero
            rhi::Layout before = rhi::Layout::Undefined;  // the layout the pass expects it in
            uint32_t resource = UINT32_MAX;
        };
        struct BufferFill {
            rhi::Buffer copy;
            uint32_t snapshot = UINT32_MAX;  // the snapshot before the pass
            rhi::Buffer live;                // else: the live buffer's current content (outside the graph)
            const std::vector<uint8_t>* upload = nullptr;  // else: Upload memory as the frame wrote it
            uint64_t size = 0;
        };
        std::vector<TextureFill> textureFills;
        std::vector<BufferFill> bufferFills;
        std::vector<std::string> notes;
        // indirect arguments read back once (buffer -> bytes of the source the copy is filled from)
        std::unordered_map<uint64_t, std::vector<uint8_t>> indirectBytes;
    };
    const CaptureReplay& startReplay(uint32_t graph, uint32_t pass, uint32_t event, int slot, const ReplayOptions& options, bool wait);
    void releaseObjects(int slot);
    bool prepareCopies(int slot, uint32_t graph, uint32_t pass, CaptureReplay& out, const ReplayOptions& options);
    bool readBufferRange(rhi::Buffer source, uint64_t offset, uint64_t size, std::vector<uint8_t>& out);
    friend class PixelHistoryJob;
    rhi::Device& device_;
    Settings settings_;
    CaptureReplay replays_[2];
    ReplayObjects replayObjects_[2];
    ReplayOptions replayOptions_[2];
    std::atomic<Status> status_{Status::Waiting};
    std::vector<rhi::Texture> ownedTextures_;
    std::vector<rhi::TextureView> ownedViews_;
    std::vector<rhi::Buffer> ownedBuffers_;
    bool memoryWarned_ = false;
};

/// The pixel history as work in the background (the window): one replay at a time, each submitted
/// without waiting (a small piece of GPU work: never near the driver's timeout), results as they
/// come, progress, cancel. Uses replay slot 1.
class PixelHistoryJob {
public:
    PixelHistoryJob(FrameCapture& capture, uint32_t graph, uint32_t resource, uint32_t x, uint32_t y, uint32_t layer, size_t maxEvents = 256);
    /// Moves on (call every frame): starts the next replay when the previous one is done. True when finished.
    bool step();
    void cancel() { cancelled_ = true; }
    bool done() const { return done_; }
    float progress() const { return candidates_.empty() ? 1.0f : static_cast<float>(next_) / static_cast<float>(candidates_.size()); }
    size_t total() const { return candidates_.size(); }
    size_t completed() const { return next_; }
    const std::vector<PixelHistoryEntry>& entries() const { return entries_; }
    uint32_t graph() const { return graph_; }
    uint32_t resource() const { return resource_; }
    uint32_t x() const { return x_; }
    uint32_t y() const { return y_; }

private:
    void finishEntry();
    FrameCapture& capture_;
    uint32_t graph_, resource_, x_, y_, layer_;
    std::vector<std::pair<uint32_t, uint32_t>> candidates_;  // (pass, event)
    size_t next_ = 0;
    bool inFlight_ = false, done_ = false, cancelled_ = false;
    PixelHistoryEntry stopEntry_;  // "stopped after N commands" (more candidates than allowed)
    bool hasStop_ = false;
    float prev_[4] = {};
    bool havePrev_ = false;
    std::vector<PixelHistoryEntry> entries_;
};

/// Where requested captures wait for their frame (one per process; the render graphs ask it).
class FrameCaptureHub {
public:
    /// Captures the next frame of the capture's device (graphs whose label matches its filter).
    void request(std::shared_ptr<FrameCapture> capture);
    /// Cancels a waiting or recording capture.
    void cancel(const std::shared_ptr<FrameCapture>& capture);
    bool pending() const { return active_.load(std::memory_order_relaxed); }
    /// A graph begins on `device` in device frame `frame` (RenderGraph::begin): the capture to
    /// record into, or null. Cheap when nothing is requested (one atomic load).
    FrameCapture* graphBegins(rhi::Device& device, uint64_t frame);
    /// A frame boundary seen without a graph (the editor calls it every frame): completes a capture
    /// whose frame is over even when no graph runs any more.
    void update(rhi::Device& device, uint64_t frame);

private:
    std::mutex mutex_;
    std::atomic<bool> active_{false};
    std::shared_ptr<FrameCapture> capture_;
};

FrameCaptureHub& frameCaptureHub();

}  // namespace me::render
