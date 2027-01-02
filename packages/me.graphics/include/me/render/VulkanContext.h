#pragma once
// The Vulkan backend of the RHI (me/rhi/Rhi.h): device + swapchain + frames in flight.
//
// Renderer code talks to rhi::Device and rhi::CommandList only. This header is for the backend
// itself, for AppWindow and for places marked Vulkan-only (docs/design/rhi.md, "Miejsca
// Vulkan-only"): they may reach the native handles (instance(), device(), native(...)).
//
// Design notes:
//  - Vulkan is loaded at run time through volk: building needs no SDK, running needs only a driver.
//  - Vulkan 1.3, or Vulkan 1.2 with VK_KHR_dynamic_rendering and VK_KHR_synchronization2 (the same
//    functions under their KHR names: aliasVulkanFunctions() makes the core names work), plus buffer
//    device addresses (VFX). Dynamic rendering (no render passes/framebuffers) and synchronization2
//    map 1:1 to D3D12/Metal concepts, which keeps future backends simple.
//  - kFramesInFlight frames are recorded while the GPU works on previous ones. Resources that a
//    frame may still use are destroyed through defer(), never immediately.
//  - Command lists are translated in one call (record()): one vkCmd* per command.
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <volk.h>
#include <vk_mem_alloc.h>

#include "me/render/Hdr.h"
#include "me/render/WindowBackend.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/PipelineCacheFile.h"
#include "me/rhi/Rhi.h"

struct SDL_Window;

namespace me::render {

class VulkanAddon;
class VulkanFrameGenerator;

class VulkanContext final : public rhi::Device {
public:
    static constexpr uint32_t kFramesInFlight = rhi::Device::kFramesInFlight;

    struct Frame {
        rhi::CommandList* commands = nullptr;  // what the frame records (translated in endFrame)
        uint32_t frameIndex = 0;               // 0..kFramesInFlight-1, for per-frame resources
        VkImage swapchainImage = VK_NULL_HANDLE;
        VkImageView swapchainView = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };

    VulkanContext() = default;
    ~VulkanContext() override;
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    bool init(SDL_Window* window, const ContextSettings& settings, std::string* error);
    void shutdown();

    // Returns false when there is nothing to draw into (minimized, swapchain being recreated).
    // Before the input is read: the wait beginFrame() has to do anyway (AppWindow::waitForFrame). Milliseconds.
    double waitForFrame();
    void holdSubmits(bool on) { holdSubmits_ = on; }  // AppWindow::holdSubmits
    WindowBackend::Held held() const { return held_; }
    bool holdPresents(const WindowBackend::PresentHolding& holding);  // AppWindow::holdPresents
    bool beginFrame(Frame& out);
    // Translates the frame's commands, then drawTarget records what goes on the swapchain image (a color attachment
    // meanwhile); submits both and presents. Only the second part waits for the image: the display may still show it,
    // and the frame's own commands neither stand still for that nor count it in their GPU times.
    void endFrame(const Frame& frame, const std::function<void(VkCommandBuffer)>& drawTarget);

    void requestSwapchainRebuild() { swapchainDirty_ = true; }
    // Vertical sync for the next swapchain (made again before the next frame).
    void setVsync(bool on) {
        if (settings_.vsync == on) return;
        settings_.vsync = on;
        swapchainDirty_ = true;
    }
    bool vsync() const { return settings_.vsync; }

    /// HDR encodings (me/render/Hdr.h) the window's surface offers on the display it is on: a bit (1 << HdrOutput) each.
    /// refresh: asks the driver again (another display, HDR turned on or off in the system).
    uint32_t hdrOutputs(bool refresh);
    /// The encoding of the window's swapchain from the next frame on (Off, Hdr10 or ScRgb) and, for the display, the
    /// brightest the picture gets and its paper white in nits.
    void setHdrOutput(HdrOutput output, float peak, float paperWhite);
    HdrOutput hdrOutput() const { return hdrOutput_; }        ///< of the current swapchain
    HdrOutput hdrFailed() const { return hdrFailed_; }        ///< the encoding whose swapchain could not be made
    const std::string& hdrFailure() const { return hdrFailure_; }
    void retryHdr() { hdrFailed_ = HdrOutput::Off; }
    // Offscreen frames (an editor without a visible window, docs/design/agent-mode.md): while on,
    // beginFrame / endFrame draw into an image of the swapchain's format at width x height instead
    // of the swapchain, and nothing is presented (no acquire, no present: works while the window is
    // hidden or minimized). Off again: the swapchain is made again before the next frame.
    void setOffscreen(bool on, uint32_t width, uint32_t height);
    bool offscreen() const { return offscreen_; }
    // Copies the last frame drawn offscreen into RGBA8 rows (waits for the GPU). False when no frame
    // was drawn offscreen at the current size.
    bool readOffscreen(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

    // ---- rhi::Device
    rhi::Buffer createBufferImpl(const rhi::BufferDesc& desc) override;
    void destroyBufferImpl(rhi::Buffer buffer) override;
    void* mapped(rhi::Buffer buffer) const override;
    void flush(rhi::Buffer buffer, uint64_t offset, uint64_t size) override;
    void invalidate(rhi::Buffer buffer, uint64_t offset, uint64_t size) override;
    uint64_t bufferSize(rhi::Buffer buffer) const override;
    uint64_t bufferAddress(rhi::Buffer buffer) const override;
    uint64_t accelerationStructureAddress(rhi::AccelerationStructure structure) const override;
    uint64_t accelerationScratchSize(rhi::AccelerationStructure structure) const override;
    uint64_t accelerationStructureSize(rhi::AccelerationStructure structure) const override;
    rhi::Texture createTextureImpl(const rhi::TextureDesc& desc) override;
    void destroyTextureImpl(rhi::Texture texture) override;
    const rhi::TextureDesc& textureDesc(rhi::Texture texture) const override;
    rhi::TextureView createViewImpl(rhi::Texture texture, const rhi::ViewDesc& desc) override;
    void destroyViewImpl(rhi::TextureView view) override;
    rhi::Sampler createSampler(const rhi::SamplerDesc& desc) override;
    void destroySampler(rhi::Sampler sampler) override;
    bool linearFilter(rhi::Format format) const override;
    rhi::ShaderModule createShaderImpl(const rhi::ShaderCode& code, const char* name) override;
    void destroyShaderImpl(rhi::ShaderModule module) override;
    rhi::ResourceSetLayout createSetLayoutImpl(std::span<const rhi::ResourceBinding> bindings) override;
    void destroySetLayoutImpl(rhi::ResourceSetLayout layout) override;
    rhi::PipelineLayout createPipelineLayoutImpl(const rhi::PipelineLayoutDesc& desc) override;
    void destroyPipelineLayoutImpl(rhi::PipelineLayout layout) override;
    rhi::Pipeline createGraphicsPipelineImpl(const rhi::GraphicsPipelineDesc& desc) override;
    rhi::Pipeline createComputePipelineImpl(const rhi::ComputePipelineDesc& desc) override;
    rhi::Pipeline createGraphicsPipelineAsyncImpl(const rhi::GraphicsPipelineDesc& desc) override;
    rhi::Pipeline createComputePipelineAsyncImpl(const rhi::ComputePipelineDesc& desc) override;
    void destroyPipelineImpl(rhi::Pipeline pipeline) override;
    bool savePipelineCache() override;
    void clearPipelineCache() override;
    rhi::PipelineCacheInfo pipelineCacheInfo() const override;
    void setPipelineCacheDirectory(const std::string& directory, const std::string& contentVersion) override;
    rhi::ResourceSetPool createSetPoolImpl(uint32_t maxSets, std::span<const rhi::PoolSize> sizes, bool freeable) override;
    void destroySetPoolImpl(rhi::ResourceSetPool pool) override;
    void resetSetPoolImpl(rhi::ResourceSetPool pool) override;
    rhi::ResourceSet allocateSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSetLayout layout) override;
    void freeSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSet set) override;
    void updateSetImpl(rhi::ResourceSet set, std::span<const rhi::ResourceWrite> writes) override;
    rhi::ResourceSet createTableImpl(rhi::ResourceSetLayout layout, uint32_t size) override;
    void destroyTableImpl(rhi::ResourceSet table) override;
    rhi::AccelerationStructure createAccelerationStructureImpl(const rhi::AccelerationStructureDesc& desc) override;
    void destroyAccelerationStructureImpl(rhi::AccelerationStructure structure) override;
    rhi::QueryPool createTimestampPool(uint32_t count) override;
    void destroyQueryPool(rhi::QueryPool pool) override;
    bool timestamps(rhi::QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) override;
    void defer(std::function<void()> fn) override;
    void flushDeferred() override;
    void immediate(const std::function<void(rhi::CommandList&)>& record) override;
    uint64_t submitAsync(const std::function<void(rhi::CommandList&)>& record) override;
    bool finished(uint64_t ticket) override;
    void wait(uint64_t ticket) override;
    void waitIdle() override;
    uint64_t frameNumber() const override { return frameNumber_; }
    double lastTranslateMs() const override { return lastTranslateMs_; }
    MemoryInfo memoryInfo() const override;
    std::vector<HeapInfo> memoryHeaps() const override;
    bool calibrateTimestamps(uint64_t& gpuNs, int64_t& cpuNs) override;

    // Translates a command list into a Vulkan command buffer (recording).
    void record(VkCommandBuffer cmd, const rhi::CommandList& list);

protected:
    void nameObject(rhi::ObjectType type, uint64_t handle, const char* name) override;

public:

    // ---- Vulkan-only: native handles (the backend, AppWindow, places marked Vulkan-only)
    VkInstance instance() const { return instance_; }
    /// vkGetInstanceProcAddr of the Vulkan library the context was made with (a PFN_vkGetInstanceProcAddr), or null:
    /// other libraries load their Vulkan functions through it (bindVulkan).
    void* instanceProcAddr() const { return getInstanceProcAddr_; }
    VkPhysicalDevice physicalDevice() const { return gpu_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queueFamily() const { return queueFamily_; }
    /// queue() may be used by one thread at a time: a library that submits to it from a thread of its own holds this
    /// meanwhile, as the backend does.
    std::mutex& queueMutex() { return queueMutex_; }
    /// Queues nobody but add-ons uses (VulkanDeviceRequest::extraQueues).
    struct ExtraQueue {
        VkQueue queue = VK_NULL_HANDLE;
        uint32_t family = 0, index = 0;
        VkQueueFlags flags = 0;
        bool present = false;  ///< can show the window's images
    };
    const std::vector<ExtraQueue>& extraQueues() const { return extraQueues_; }
    VkSurfaceKHR surface() const { return surface_; }
    SDL_Window* window() const { return window_; }
    VkExtent2D swapchainExtent() const { return swapchainExtent_; }
    /// Who makes the window's swapchain and presents (VulkanAddon.h; null: Vulkan itself), from the next frame on.
    void setFrameGenerator(VulkanFrameGenerator* generator);
    /// A frame's commands go to the GPU in about this many submissions instead of one (0 or 1), from the next frame on.
    /// For a library that shows pictures through a queue of its own while a frame is drawn: other work gets in only
    /// between two submissions, however high its priority.
    void setFrameParts(uint32_t parts) { frameParts_ = parts; }
    /// Submissions the last frame went to the GPU in.
    uint32_t lastFrameParts() const { return lastFrameParts_; }
    /// Waits until the GPU and a frame generator's threads are done with everything.
    void idle();
    VmaAllocator allocator() const { return allocator_; }
    VkFormat swapchainFormat() const { return swapchainFormat_; }
    VkFormat sdrFormat() const { return sdrFormat_; }  // of the window without HDR, and of offscreen frames
    uint32_t swapchainImageCount() const { return static_cast<uint32_t>(swapchainImages_.size()); }
    const std::string& gpuName() const { return gpuName_; }
    // The Vulkan version the device is used at (VK_API_VERSION_1_2 or VK_API_VERSION_1_3).
    uint32_t apiVersion() const { return apiVersion_; }
    VkImage nativeImage(rhi::Texture texture) const;
    VkImageView nativeView(rhi::TextureView view) const;
    // The UI pass on the swapchain image (AppWindow): dynamic rendering, or a render pass when the
    // device has none (then ImGui is made for swapchainRenderPass()).
    void beginSwapchainPass(VkCommandBuffer cmd, const float clear[4]);
    void endSwapchainPass(VkCommandBuffer cmd);
    // The same pass on another image (dynamic rendering only; the frame's UI pass is there from now on).
    void beginColorPass(VkCommandBuffer cmd, VkImageView view, VkExtent2D extent, const float clear[4]);
    bool dynamicRendering() const { return useDynamicRendering_; }
    VkRenderPass swapchainRenderPass() const { return swapchainPass_; }
    VkBuffer nativeBuffer(rhi::Buffer buffer) const;
    VkPipeline nativePipeline(rhi::Pipeline pipeline) const;  // VK_NULL_HANDLE while it compiles

private:
    struct FrameData {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;        // the frame's commands
        VkCommandBuffer targetCmd = VK_NULL_HANDLE;  // the pass on the swapchain image
        VkFence inFlight = VK_NULL_HANDLE;
        VkSemaphore imageAcquired = VK_NULL_HANDLE;
        std::vector<std::function<void()>> deletions;
        rhi::CommandList commands;
        uint64_t timed = UINT64_MAX;  // the frame whose timestamps are in the slot's queries (UINT64_MAX: none)
    };
    // Timestamps around everything a frame sends (Device::FrameTimes): the frame's commands and the pass on the window's
    // image, two each. The image is waited for between them, so that wait does not count as work.
    static constexpr uint32_t kFrameStamps = 4;
    void stampFrame(VkCommandBuffer cmd, const FrameData& f, uint32_t stamp);
    void readFrameStamps(FrameData& f);

    bool createSwapchain(std::string* error);
    void destroySwapchain();
    bool rebuildSwapchain();
    void fillCaps(bool shaderInt64, bool resourceTables);
    void buildAccelerationStructure(VkCommandBuffer cmd, rhi::cmd::Op op, const uint8_t* data);
    // Without dynamic rendering: render passes and framebuffers made from a pass's description.
    struct PassKey {
        uint32_t count = 0;  // attachments (colors, then depth)
        uint32_t samples = 1;
        bool hasDepth = false;
        VkFormat formats[9] = {};
        uint8_t load[9] = {}, store[9] = {};
        VkImageLayout layouts[9] = {};
        bool operator==(const PassKey& o) const;
    };
    VkRenderPass renderPassFor(const PassKey& key);
    VkRenderPass compatiblePass(std::span<const rhi::Format> colors, rhi::Format depth, uint32_t samples);
    VkFramebuffer framebufferFor(VkRenderPass pass, const VkImageView* views, uint32_t count, uint32_t width, uint32_t height);
    void beginLegacyPass(VkCommandBuffer cmd, const rhi::RenderingInfo& info);
    std::mutex passMutex_;  // compatiblePass() runs on the pipeline threads too

    // ---- pipelines (VulkanPipelines.cpp; docs/design/pipeline-cache.md)
    // The compile itself (any thread). cacheHit: creation feedback (1 / 0 / -1 unknown).
    VkPipeline compileGraphics(const rhi::GraphicsPipelineDesc& desc, int8_t& cacheHit);
    VkPipeline compileCompute(const rhi::ComputePipelineDesc& desc, int8_t& cacheHit);
    // Shader modules and layouts a background compile still uses are destroyed after it.
    void retainForJob(uint64_t shaderA, uint64_t shaderB, uint64_t layout);
    void releaseAfterJob(uint64_t shaderA, uint64_t shaderB, uint64_t layout);
    bool postponeDestroy(uint64_t handle, bool layout);  // true: destroyed later by the job
    std::mutex jobUsesMutex_;
    std::unordered_map<uint64_t, int> jobUses_;            // shader module / layout -> compiles using it
    std::unordered_set<uint64_t> doomedShaders_, doomedLayouts_;  // destroyed once no compile uses them
    std::vector<VkSampler> doomedSamplers_;  // destroyed once nothing compiles (layouts do not say which samplers they have)
    // The persistent pipeline cache
    void loadPipelineCache();
    rhi::pipeline_cache::Identity cacheIdentity() const;
    void maybeSavePipelineCache();  // endFrame: in the background when there are new pipelines
    bool writePipelineCache();
    VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;
    mutable std::mutex cacheMutex_;
    rhi::PipelineCacheInfo cacheInfo_;
    std::string cachePath_;
    std::chrono::steady_clock::time_point lastCacheSave_{};
    std::atomic<bool> cacheSaveQueued_{false};
    bool creationFeedback_ = false;   // Vulkan 1.3: VkPipelineCreationFeedback
    bool skipGraphics_ = false, skipCompute_ = false;  // record(): the bound pipeline failed to compile
    void legacyBarrier(VkCommandBuffer cmd, const uint8_t* data);

    SDL_Window* window_ = nullptr;
    ContextSettings settings_;
    VkInstance instance_ = VK_NULL_HANDLE;
    void* getInstanceProcAddr_ = nullptr;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::mutex queueMutex_;
    uint32_t queueFamily_ = 0;
    std::vector<ExtraQueue> extraQueues_;
    std::vector<VulkanAddon*> addonsTold_;             // deviceCreated() was called
    VulkanFrameGenerator* generator_ = nullptr;        // made the current swapchain
    VulkanFrameGenerator* nextGenerator_ = nullptr;    // makes the next one
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    std::string gpuName_;
    uint32_t apiVersion_ = 0;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkFormat sdrFormat_ = VK_FORMAT_UNDEFINED;
    HdrOutput hdrOutput_ = HdrOutput::Off;      // of the current swapchain
    HdrOutput nextHdr_ = HdrOutput::Off;        // of the next one
    HdrOutput hdrFailed_ = HdrOutput::Off;
    std::string hdrFailure_;
    float hdrPeak_ = 0.0f, hdrPaper_ = 0.0f;
    uint32_t hdrOutputs_ = 0;
    bool colorSpaces_ = false;  // VK_EXT_swapchain_colorspace
    bool hdrMetadata_ = false;  // VK_EXT_hdr_metadata
    void sendHdrMetadata();
    std::vector<VkSurfaceFormatKHR> surfaceFormats();
    VkExtent2D swapchainExtent_{};
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainViews_;
    std::vector<VkSemaphore> renderFinished_;  // per swapchain image (safe reuse with present)
    bool swapchainDirty_ = false;
    std::string swapchainError_;        // why the last one could not be made
    bool surfaceLost_ = false;          // the next swapchain needs a new surface
    bool fullScreenControl_ = false;    // VK_EXT_full_screen_exclusive (Windows)

    // offscreen frames (setOffscreen)
    bool ensureOffscreenTarget();
    void destroyOffscreenTarget();
    bool offscreen_ = false;
    bool holdSubmits_ = false;
    WindowBackend::Held held_;
    bool offscreenDrawn_ = false;  // a frame was drawn into the image at its current size
    VkExtent2D offscreenExtent_{};
    rhi::Texture offscreenTexture_;
    rhi::TextureView offscreenView_;
    VkFramebuffer offscreenFramebuffer_ = VK_NULL_HANDLE;  // without dynamic rendering
    // what the UI pass of the current frame draws into (a swapchain image or the offscreen image)
    VkImageView targetView_ = VK_NULL_HANDLE;
    VkFramebuffer targetFramebuffer_ = VK_NULL_HANDLE;
    VkExtent2D targetExtent_{};

    FrameData frames_[kFramesInFlight];
    std::vector<std::function<void()>> pendingDeletions_;  // deferred since the last beginFrame(): the next frame may still draw what they free
    uint32_t frameIndex_ = 0;
    uint32_t imageIndex_ = 0;
    uint64_t frameNumber_ = 0;

    VkCommandPool immediatePool_ = VK_NULL_HANDLE;
    VkFence immediateFence_ = VK_NULL_HANDLE;
    // submitAsync(): one-off lists in flight (command buffer + fence each), fences reused
    struct AsyncSubmit {
        uint64_t ticket = 0;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool sent = false;  // false: held until the next frame is sent
    };
    std::vector<AsyncSubmit> async_;
    std::vector<VkFence> freeFences_;
    uint64_t nextTicket_ = 1;
    void retire(size_t index);
    bool holdsFrames() const { return holdSubmits_ && !generator_ && !offscreen_; }
    void sendAsync();  // to the GPU with every list still held
    // A result that may be VK_ERROR_DEVICE_LOST: reported once (rhi::diagnostics, VK_EXT_device_fault).
    void checkLost(VkResult result, const char* where);
    bool deviceFault_ = false;  // VK_EXT_device_fault is on
    rhi::CommandList immediateCommands_;
    bool inImmediate_ = false;
    bool useDynamicRendering_ = true, useSync2_ = true;
    bool memoryBudget_ = false;          // VK_EXT_memory_budget
    bool calibratedTimestamps_ = false;  // VK_KHR / EXT_calibrated_timestamps
    bool calibratedKhr_ = false;         // the KHR functions (else EXT)
    int hostTimeDomain_ = -1;            // VkTimeDomainKHR of the CPU clock (QPC / CLOCK_MONOTONIC), -1: none
    bool debugUtils_ = false;  // VK_EXT_debug_utils is on: labels and object names reach the driver
    std::vector<std::pair<PassKey, VkRenderPass>> renderPasses_;
    struct FramebufferEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkImageView views[9] = {};
        uint32_t count = 0, width = 0, height = 0;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
    };
    std::vector<FramebufferEntry> framebuffers_;
    VkRenderPass swapchainPass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> swapchainFramebuffers_;
    double lastTranslateMs_ = 0.0;
    VkQueryPool frameStamps_ = VK_NULL_HANDLE;
    uint64_t stampMask_ = UINT64_MAX;   // the bits a timestamp of this queue has
    uint64_t lastEnd_ = 0;              // the end of the frame read last (raw)
    uint64_t lastEndFrame_ = UINT64_MAX;
    int64_t gpuClockOffset_ = 0;        // steady_clock - the GPU's clock (ns), measured again every few seconds
    bool gpuClockKnown_ = false;
    int clockSampleIn_ = 0;

    // record(): scratch arrays reused between lists (no allocation once grown)
    std::vector<VkImageMemoryBarrier2> imageBarriers_;
    std::vector<VkBufferMemoryBarrier2> bufferBarriers_;
    std::vector<VkMemoryBarrier2> memoryBarriers_;
    std::unordered_map<uint64_t, VkDescriptorPool> tablePools_;  // of the resource tables (createTable), one each
    float maxLodBias_ = 2.0f;        // maxSamplerLodBias
    uint32_t maxIndirectDraws_ = 1;  // records per native call (maxDrawIndirectCount); longer multi-draws are split
    std::vector<VkBuffer> vertexBuffers_;
    std::vector<VkDeviceSize> vertexOffsets_;
    std::vector<VkDescriptorSet> sets_;
    std::vector<VkBufferImageCopy> bufferImageCopies_;
    std::vector<VkImageCopy> imageCopies_;
    std::vector<VkBufferCopy> bufferCopies_;
    std::vector<VkImageMemoryBarrier> imageBarriersV1_;
    std::vector<VkBufferMemoryBarrier> bufferBarriersV1_;

    // --- a frame in several submissions (setFrameParts)
    struct RecordedCommand {
        rhi::cmd::Op op;
        const uint8_t* data;  // in the command list
    };
    // Translates the list; with `split` a new command buffer of that frame begins where a part is full. Returns the last
    // one, still open: the parts before it are ended.
    VkCommandBuffer translate(VkCommandBuffer cmd, const rhi::CommandList& list, uint32_t parts, uint32_t* split);
    void keepState(rhi::cmd::Op op, const uint8_t* data);
    VkCommandBuffer beginPart(uint32_t part);
    uint32_t frameParts_ = 0, lastFrameParts_ = 1;
    uint32_t frameWork_ = 0;                                 // passes, dispatches and copies of the last frame
    std::vector<VkCommandBuffer> parts_[kFramesInFlight];    // the frame's command buffers after FrameData::cmd
    std::vector<RecordedCommand> boundState_, again_;        // what a new command buffer has to bind again
    rhi::Buffer everyDraw_;  // lavapipe only: a count for the indirect draws that have none (fillCaps)

    // holdPresents(): the frame before's present, which a held frame waits for
    void waitForPresent();
    WindowBackend::PresentHold presentHold_ = WindowBackend::PresentHold::None;
    uint32_t presentParts_ = 0, presentPauseUs_ = 1000;  // PresentHolding
    bool presentWait_ = false;          // VK_KHR_present_id + VK_KHR_present_wait
    bool presentFences_ = false;        // VK_KHR / EXT_swapchain_maintenance1
    bool surfaceMaintenance_ = false;   // the instance extensions the latter needs
    uint64_t presentId_ = 0;            // the last one given to this swapchain
    bool presentPending_ = false;       // the last present can be waited for
    uint32_t presentLate_ = 0;          // waits in a row that ran out of time
    VkFence presentFence_[kFramesInFlight] = {};
    bool presentFenceUsed_[kFramesInFlight] = {};  // given to a present and not reset since
};

// On a Vulkan 1.2 device the 1.3 functions the engine uses come from extensions under their KHR
// names, and volk leaves the core names empty: points the core names at the KHR functions (the
// same functions, the same signatures). Per library, like bindVulkan().
#if defined(__GNUC__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
inline void aliasVulkanFunctions() {
    if (!vkCmdBeginRendering) vkCmdBeginRendering = vkCmdBeginRenderingKHR;
    if (!vkCmdEndRendering) vkCmdEndRendering = vkCmdEndRenderingKHR;
    if (!vkCmdPipelineBarrier2) vkCmdPipelineBarrier2 = vkCmdPipelineBarrier2KHR;
    if (!vkQueueSubmit2) vkQueueSubmit2 = vkQueueSubmit2KHR;
    if (!vkCmdWriteTimestamp2) vkCmdWriteTimestamp2 = vkCmdWriteTimestamp2KHR;
}

// Loads the Vulkan functions of the calling library (Vulkan-only places outside me.graphics).
// Vulkan is reached through volk, whose function pointers are per library (each .dll / .so that
// calls Vulkan has its own copy). Cheap when already done. Inline on purpose: it must run in the
// library that calls Vulkan, not in me.graphics.
// Hidden on ELF platforms: an inline function is otherwise merged across shared libraries, and
// every library would end up loading the first library's pointers instead of its own.
#if defined(__GNUC__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
inline void bindVulkan(const VulkanContext& context) {
    if (vkCmdDraw && vkGetDeviceQueue) return;
    // the library the context was made with (SDL's: MoltenVK on macOS), else the system's loader
    if (context.instanceProcAddr()) volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(context.instanceProcAddr()));
    else if (volkInitialize() != VK_SUCCESS) return;
    volkLoadInstanceOnly(context.instance());
    volkLoadDevice(context.device());
    aliasVulkanFunctions();
}

}  // namespace me::render
