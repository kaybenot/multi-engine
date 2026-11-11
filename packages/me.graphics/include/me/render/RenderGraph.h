#pragma once
// Render graph: a frame described as passes and the textures / buffers they use, instead of a
// hard-coded sequence of Vulkan calls. Every frame a render pipeline (me.render.universal)
// declares its passes, renderer features (from any package, in C++ or C#) add theirs at
// injection points, and the graph then
//
//   - drops passes whose results nobody uses (culling),
//   - creates the temporary textures passes asked for and reuses their memory: a texture is
//     only alive between its first and last use, after that the next one with the same size and
//     format gets the same image (and the images are kept between frames),
//   - puts every barrier and layout transition between passes (nothing to synchronize by hand),
//   - begins and ends dynamic rendering for raster passes (their render targets declared up
//     front: load / clear / store decided by the graph),
//   - measures each pass on the GPU (Profiler, Frame Debugger).
//
// Building a graph is cheap (a few microseconds for a few dozen passes): it is rebuilt every
// frame, so passes can come and go with settings, cameras and features.
//
//   RGTexture color = graph.importTexture("CameraColor", desc, state);
//   graph.addPass("Blur", RGPassType::Raster, [&](RGBuilder& b) {
//       RGTexture blurred = b.create("Blurred", {w / 2, h / 2, VK_FORMAT_R8G8B8A8_UNORM});
//       b.read(color);                        // sampled in the shader
//       b.setColor(0, blurred, RGLoad::DontCare);
//       return [=](RGContext& ctx) {          // records commands, inside vkCmdBeginRendering
//           vkCmdBindPipeline(ctx.cmd, ...); ... ctx.view(color) ...; vkCmdDraw(ctx.cmd, 3, 1, 0, 0);
//       };
//   });
//   graph.compile();
//   graph.execute(cmd);
//
// Pass types:
//   Raster    the graph begins rendering into the declared color / depth targets (viewport and
//             scissor = their size) and ends it after the pass.
//   Compute   storage images / buffers, vkCmdDispatch.
//   Transfer  copies and blits (TransferSrc / TransferDst).
//   Custom    anything else (e.g. several render passes into layers of an array): the graph only
//             puts barriers before it, the pass records the rest itself.
//
// Handles (RGTexture / RGBuffer) are only valid in the frame they were created in.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <volk.h>
#include <vk_mem_alloc.h>

#include "me/render/VulkanContext.h"

namespace me::render {

class RenderGraph;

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
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t layers = 1;  // > 1: a 2D array (sampled as an array, layerView() for each layer)
    uint32_t mips = 1;
    uint32_t samples = 1;  // > 1: a multisampled render target (MSAA)
    bool operator==(const RGTextureDesc&) const = default;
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
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;           // whole texture (2D, or 2D array when layers > 1)
    std::vector<VkImageView> layerViews;         // arrays: one 2D view per layer (render targets)
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;  // UNDEFINED: content not needed
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;  // last used by
    VkAccessFlags2 access = 0;                   // last writes
    // After the frame: transitioned to this layout (UNDEFINED = left as the last pass used it).
    VkImageLayout finalLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 finalStages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkAccessFlags2 finalAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
};

struct RGImportedBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceSize size = VK_WHOLE_SIZE;
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 access = 0;
};

// Where an imported texture ended up (RenderGraph::finalState), for owners that keep textures
// between frames (shadow maps, history buffers).
struct RGTextureState {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 access = 0;
};

// What a pass gets while it records.
struct RGContext {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint32_t frameIndex = 0;          // 0..kFramesInFlight-1
    VkExtent2D extent{};              // raster passes: size of the render targets
    uint32_t colorCount = 0;          // raster passes: bound color targets
    VkFormat colorFormats[8] = {};
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    uint32_t samples = 1;             // raster passes: sample count of the render targets
    RenderGraph* graph = nullptr;

    VkImage image(RGTexture t) const;
    VkImageView view(RGTexture t) const;
    VkImageView layerView(RGTexture t, uint32_t layer) const;
    const RGTextureDesc& desc(RGTexture t) const;
    VkBuffer buffer(RGBuffer b) const;
    VkDeviceSize bufferOffset(RGBuffer b) const;
    VkDeviceSize bufferSize(RGBuffer b) const;
};

using RGExecute = std::function<void(RGContext&)>;

// Declares what a pass uses (inside addPass's setup function).
class RGBuilder {
public:
    // A temporary texture, alive from the first pass that uses it to the last one.
    RGTexture create(std::string_view name, const RGTextureDesc& desc);
    RGBuffer createBuffer(std::string_view name, VkDeviceSize size);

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

    const RGTextureDesc& desc(RGTexture t) const;

private:
    friend class RenderGraph;
    RGBuilder(RenderGraph& graph, uint32_t pass) : graph_(graph), pass_(pass) {}
    RenderGraph& graph_;
    uint32_t pass_;
};

// What the graph did last frame (Frame Debugger, Profiler).
struct RGPassInfo {
    std::string name;
    RGPassType type = RGPassType::Raster;
    bool culled = false;
    float gpuMs = -1.0f;  // a few frames old; -1 = not measured
    std::vector<std::string> reads, writes;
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
    static constexpr uint32_t kMaxTimedPasses = 64;

    RenderGraph();
    ~RenderGraph();
    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    void init(VulkanContext& context);
    void shutdown();  // destroys pooled images (deferred: the GPU may still use them)

    // ---- building (every frame)
    // Forgets the previous frame's passes. frameIndex: the frame in flight being recorded.
    void begin(uint32_t frameIndex);
    RGTexture importTexture(std::string_view name, const RGTextureDesc& desc, const RGImportedTexture& state);
    RGBuffer importBuffer(std::string_view name, const RGImportedBuffer& state);
    RGTexture createTexture(std::string_view name, const RGTextureDesc& desc);  // same as RGBuilder::create

    // setup() declares the pass's resources and returns what records its commands (may be empty).
    void addPass(std::string_view name, RGPassType type, const std::function<RGExecute(RGBuilder&)>& setup);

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
    void execute(VkCommandBuffer cmd);
    // After execute(): the state an imported texture was left in.
    RGTextureState finalState(RGTexture t) const;

    // ---- information about the last executed frame
    const std::vector<RGPassInfo>& passInfo() const { return info_; }
    const RGStats& stats() const { return stats_; }
    VulkanContext& context() const { return *ctx_; }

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
        RGExecute execute;
        std::vector<Access> accesses;
        Attachment colors[8];
        uint32_t colorCount = 0;
        Attachment depth;
        bool hasDepth = false;
        bool sideEffects = false;
        bool culled = false;
        // planned by compile()
        std::vector<VkImageMemoryBarrier2> imageBarriers;
        std::vector<VkBufferMemoryBarrier2> bufferBarriers;
        std::vector<uint32_t> imageBarrierTargets, bufferBarrierTargets;  // texture / buffer of each barrier
    };
    struct PooledImage;
    struct Texture {
        std::string name;
        RGTextureDesc desc;
        bool imported = false;
        RGImportedTexture import;
        VkImageUsageFlags usage = 0;  // transient: everything the frame does with it
        int pooled = -1;              // index into pool_ (transient)
        uint32_t firstUse = UINT32_MAX, lastUse = 0;
        // barrier tracking
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkPipelineStageFlags2 writeStages = 0, readStages = 0, visibleStages = 0;
        VkAccessFlags2 writeAccess = 0;
        bool content = false;         // holds data worth keeping (else transitions may discard)
    };
    struct Buffer {
        std::string name;
        bool imported = false;
        RGImportedBuffer import;
        VkDeviceSize size = 0;
        int pooled = -1;
        uint32_t firstUse = UINT32_MAX, lastUse = 0;
        VkPipelineStageFlags2 writeStages = 0, readStages = 0, visibleStages = 0;
        VkAccessFlags2 writeAccess = 0;
    };
    struct PooledImage {
        RGTextureDesc desc;
        VkImageUsageFlags usage = 0;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        std::vector<VkImageView> layerViews;
        VmaAllocation allocation = VK_NULL_HANDLE;
        uint64_t bytes = 0;
        uint64_t lastFrame = 0;
        bool busy = false;
        // state at the end of its last use (the next user's barrier starts here)
        VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2 access = 0;
    };
    struct PooledBuffer {
        VkDeviceSize size = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        uint64_t lastFrame = 0;
        bool busy = false;
        VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2 access = 0;
    };

    uint32_t addTexture(std::string_view name, const RGTextureDesc& desc);
    void use(uint32_t pass, uint32_t resource, bool buffer, RGUsage usage, bool write);
    int acquireImage(const Texture& t);
    int acquireBuffer(const Buffer& b);
    void destroyPooled(PooledImage& image);
    void planBuffer(Pass& pass, Buffer& b, RGUsage usage, bool write);
    void readTimings();

    VulkanContext* ctx_ = nullptr;
    uint32_t frameIndex_ = 0;
    uint64_t frame_ = 0;
    bool compiled_ = false;
    std::vector<Pass> passes_;
    std::vector<Texture> textures_;
    std::vector<Buffer> buffers_;
    std::vector<std::pair<std::string, RGTexture>> namedTextures_;
    std::vector<std::pair<std::string, RGBuffer>> namedBuffers_;
    std::vector<PooledImage> pool_;
    std::vector<PooledBuffer> bufferPool_;
    std::vector<RGPassInfo> info_;
    RGStats stats_;
    // GPU timing: two timestamps per measured pass and frame in flight
    VkQueryPool timestamps_ = VK_NULL_HANDLE;
    float timestampPeriodNs_ = 0.0f;
    std::vector<std::string> timedNames_[VulkanContext::kFramesInFlight];  // per frame in flight: the measured passes
    uint64_t timedFrame_[VulkanContext::kFramesInFlight] = {};  // only the first graph of a frame is measured
    bool timing_ = false;
    std::vector<std::pair<std::string, float>> lastTimes_;
};

}  // namespace me::render
