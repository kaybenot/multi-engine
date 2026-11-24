#pragma once
// The WebGPU backend of the RHI (Dawn, C API). Private to the package: the renderer sees rhi::Device.
//
// How Vulkan semantics map onto WebGPU (docs/design/rhi.md, "Backend WebGPU"):
//  - Upload / Readback buffers stay mapped for the RHI: the CPU writes a shadow copy, the backend
//    sends the pages written since the last submit (Windows: MEM_WRITE_WATCH) before submitting;
//    Readback buffers are mapped and copied back once the GPU is done with the submit that filled them.
//  - Resource sets are mutable records; bind groups (immutable in WebGPU) are made from them when a
//    draw needs them, for the bind group layout of the pipeline drawing (cached until the set changes).
//  - Bind group layouts and pipelines come from the shaders' WGSL (WgslFixup.h) plus the resources
//    bound: the sample type of a texture (depth, unfilterable 32-bit float) and the kind of a sampler
//    are known only then, so a pipeline is made (and cached) per combination it meets.
//  - Push constants: a uniform block in group 0 with a dynamic offset into a per-frame ring.
//  - Barriers and image layouts: nothing (WebGPU tracks them). Clears outside passes: clear passes.
#include <atomic>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <webgpu/webgpu.h>

#include "WgslFixup.h"
#include "me/render/WindowBackend.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

struct SDL_Window;

namespace me::webgpu {

class Translator;

struct BufferRec {
    WGPUBuffer buffer = nullptr;
    uint64_t size = 0;      // as asked
    uint64_t gpuSize = 0;   // rounded up (multiples of 16)
    rhi::Memory memory = rhi::Memory::GpuOnly;
    rhi::BufferUsage usage = 0;
    uint8_t* shadow = nullptr;   // Upload / Readback: what mapped() returns
    bool writeWatch = false;     // shadow from VirtualAlloc(MEM_WRITE_WATCH)
    bool mapRead = false;        // Readback: the WebGPU buffer is MapRead | CopyDst (filled by copies)
    uint64_t pendingSubmit = 0;  // Readback: the submit whose copies it waits for (0: none)
};

struct TextureRec {
    WGPUTexture texture = nullptr;
    rhi::TextureDesc desc;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    bool external = false;  // the swapchain's (not destroyed by us)
};

struct ViewRec {
    WGPUTextureView view = nullptr;
    WGPUTextureView depthOnly = nullptr;  // a depth + stencil view sampled as a texture: its depth aspect
    TextureRec* texture = nullptr;
    rhi::Format format = rhi::Format::Undefined;
    WGPUTextureViewDimension dimension = WGPUTextureViewDimension_2D;
    uint32_t baseMip = 0, mipCount = 1, baseLayer = 0, layerCount = 1;
};

struct SamplerRec {
    WGPUSampler sampler = nullptr;
    WGPUSampler nearest = nullptr;  // the same without filtering (bound with unfilterable textures)
    rhi::SamplerDesc desc;
    bool filtering = false;
};

// Pipelines are made when first drawn, maybe after the renderer destroyed the module (Vulkan lets
// it do that right after creating the pipeline): pipelines hold a reference.
struct ShaderRec {
    WGPUShaderModule module = nullptr;
    WgslModule wgsl;
    std::string name;
    int references = 1;  // the handle + every pipeline made from it
    // variants with some read-only storage bindings made read_write (key: "group/binding;...")
    std::vector<std::pair<std::string, WGPUShaderModule>> writableVariants;
    void release() {
        if (--references > 0) return;
        wgpuShaderModuleRelease(module);
        for (auto& [key, m] : writableVariants) wgpuShaderModuleRelease(m);
        delete this;
    }
};

struct SetLayoutRec {
    std::vector<rhi::ResourceBinding> bindings;  // sorted by binding
    std::vector<uint32_t> dynamicBindings;       // the dynamic ones, in binding order (= dynamic offset order)
    const rhi::ResourceBinding* find(uint32_t binding) const {
        for (const rhi::ResourceBinding& b : bindings)
            if (b.binding == binding) return &b;
        return nullptr;
    }
};

struct PipelineLayoutRec {
    std::vector<SetLayoutRec*> sets;
    uint32_t pushSize = 0;
};

// What a pipeline's shaders use, per bind group, with the stages that use each resource.
struct PipelineResource {
    WgslResource resource;
    WGPUShaderStage visibility = WGPUShaderStage_None;
};

struct SetRec;

struct PipelineRec : rhi::PipelineRecordBase {  // always Ready: native pipelines are made when first drawn
    bool compute = false;
    std::string name;
    // copied from the layout (pipelines are made when first drawn, the layout may be gone by then)
    std::vector<SetLayoutRec> setLayouts;
    uint32_t pushSize = 0;
    ShaderRec* vertex = nullptr;
    ShaderRec* fragment = nullptr;  // compute: the compute shader
    std::string vertexEntry, fragmentEntry;
    // graphics state (the description's spans copied)
    rhi::GraphicsPipelineDesc desc;
    std::vector<rhi::VertexBufferLayout> vertexBuffers;
    std::vector<rhi::VertexAttribute> vertexAttributes;
    std::vector<rhi::Format> colorFormats;
    std::vector<rhi::BlendState> blend;
    std::array<std::vector<PipelineResource>, 4> groups;  // sorted by binding
    uint32_t groupCount = 0;
    bool usesPush = false;
    // the WebGPU pipelines made so far, per combination of bind group layouts
    struct Variant {
        std::array<WGPUBindGroupLayout, 4> layouts{};
        WGPURenderPipeline render = nullptr;
        WGPUComputePipeline compute = nullptr;
    };
    std::vector<Variant> variants;
};

struct PoolRec;

struct SetRec {
    SetLayoutRec* layout = nullptr;
    PoolRec* pool = nullptr;
    std::vector<rhi::ResourceWrite> slots;  // by binding (binding index -> its write)
    std::vector<bool> written;
    uint64_t version = 1;  // changes with every update (bind groups and pipeline choices follow)
    struct Group {
        WGPUBindGroupLayout layout = nullptr;
        uint64_t pushGeneration = 0;
        WGPUBindGroup group = nullptr;
    };
    std::vector<Group> groups;
};

struct PoolRec {
    std::vector<SetRec*> sets;
    uint32_t maxSets = 0;
    bool freeable = false;
};

struct QueryPoolRec {
    WGPUQuerySet set = nullptr;
    WGPUBuffer resolve = nullptr;   // QueryResolve | CopySrc
    // one MapRead copy per segment (2 frames in flight + immediate lists): a frame's values are read
    // once its own submit is done, while the next frame's still runs
    struct Readback {
        WGPUBuffer buffer = nullptr;
        uint64_t pendingSubmit = 0;
        std::vector<bool> written;  // which queries that submit wrote
    };
    std::array<Readback, 3> readbacks;
    uint32_t count = 0;
    std::vector<uint64_t> values;
    std::vector<bool> written;      // in the list being translated
    bool ready = false;
};

class WebGpuDevice final : public rhi::Device {
public:
    WebGpuDevice();
    ~WebGpuDevice() override;

    /// Creates the instance, the adapter (settings.webgpuAdapter: d3d12 / d3d11 / vulkan / warp), the
    /// device and the window's surface.
    bool init(SDL_Window* window, const render::ContextSettings& settings, std::string* error);
    void shutdown();

    // ---- frames (WebGpuWindow)
    bool beginFrame(rhi::CommandList*& commands, uint32_t& frameIndex);
    // Translates the frame's list, then calls `ui` with a render pass on the swapchain image, submits, presents.
    void endFrame(const std::function<void(WGPURenderPassEncoder)>& ui);
    void resized() { surfaceDirty_ = true; }
    WGPUDevice device() const { return device_; }
    WGPUTextureFormat surfaceFormat() const { return surfaceFormat_; }
    WGPUTextureView nativeView(rhi::TextureView view) const;

    // ---- rhi::Device
    rhi::Buffer createBufferImpl(const rhi::BufferDesc& desc) override;
    void destroyBufferImpl(rhi::Buffer buffer) override;
    void* mapped(rhi::Buffer buffer) const override;
    void flush(rhi::Buffer buffer, uint64_t offset, uint64_t size) override;
    void invalidate(rhi::Buffer, uint64_t, uint64_t) override {}
    uint64_t bufferSize(rhi::Buffer buffer) const override;
    uint64_t bufferAddress(rhi::Buffer) const override { return 0; }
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
    void destroyPipelineImpl(rhi::Pipeline pipeline) override;
    rhi::ResourceSetPool createSetPoolImpl(uint32_t maxSets, std::span<const rhi::PoolSize> sizes, bool freeable) override;
    void destroySetPoolImpl(rhi::ResourceSetPool pool) override;
    void resetSetPoolImpl(rhi::ResourceSetPool pool) override;
    rhi::ResourceSet allocateSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSetLayout layout) override;
    void freeSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSet set) override;
    void updateSetImpl(rhi::ResourceSet set, std::span<const rhi::ResourceWrite> writes) override;
    rhi::QueryPool createTimestampPool(uint32_t count) override;
    void destroyQueryPool(rhi::QueryPool pool) override;
    bool timestamps(rhi::QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) override;
    void defer(std::function<void()> fn) override;
    void flushDeferred() override;
    void immediate(const std::function<void(rhi::CommandList&)>& record) override;
    void waitIdle() override;
    uint64_t frameNumber() const override { return frameNumber_; }
    double lastTranslateMs() const override { return lastTranslateMs_; }
    MemoryInfo memoryInfo() const override { return {memoryBytes_.load(std::memory_order_relaxed), 0}; }

    /// WebGPU errors so far (validation, out of memory): logged as "[webgpu] ...".
    uint32_t errorCount() const { return errors_; }

private:
    friend class Translator;
    Translator* translator_ = nullptr;  // WebGpuCommands.cpp: reused for every list
    void destroyTranslator();

    struct FrameData {
        rhi::CommandList commands;
        std::vector<std::function<void()>> deletions;
        WGPUFuture done{};
        bool submitted = false;
        uint64_t submit = 0;   // the submit number of the frame's work
    };

    // ---- resources made when needed
    WGPUBindGroupLayout internLayout(const std::vector<WGPUBindGroupLayoutEntry>& entries);
    WGPUTextureView dummyView(const WGPUBindGroupLayoutEntry& entry);
    WGPUSampler dummySampler(WGPUSamplerBindingType type);
    WGPUSampler nearestOf(SamplerRec& sampler);
    WGPUTextureView sampledView(ViewRec& view);
    // The bind group layout group `g` of pipeline `p` needs with `set` bound.
    // promote: bit i set: resource i of the group is read-only storage bound to a buffer the pipeline
    // also writes; its layout entry is "storage" (WGSL allows it) so WebGPU sees one usage of the buffer
    WGPUBindGroupLayout groupLayout(PipelineRec& p, uint32_t g, const SetRec* set, uint64_t promote = 0);
    WGPUBindGroup bindGroup(SetRec* set, PipelineRec& p, uint32_t g, WGPUBindGroupLayout layout, uint64_t promote = 0);
    // writable storage bindings of one buffer must not overlap in WebGPU: the later ones of a bind
    // group get a buffer of their own (the engine binds a dummy to unused outputs several times)
    WGPUBuffer aliasDummy(size_t index);
    std::vector<WGPUBuffer> aliasDummies_;
    const PipelineRec::Variant* variant(PipelineRec& p, const std::array<WGPUBindGroupLayout, 4>& layouts, const std::array<uint64_t, 4>& promote = {});
    // the module of s with the promoted bindings of p read_write (the module itself when none are its)
    WGPUShaderModule writableModule(ShaderRec* s, const PipelineRec& p, const std::array<uint64_t, 4>& promote);

    // ---- submits
    uint64_t submit(WGPUCommandBuffer commands);  // sends the Upload buffers' writes first; returns the submit number
    void waitSubmit(WGPUFuture future);
    void finishSubmit(uint64_t submit);  // the GPU is done with it: readbacks, timestamps
    void uploadWrittenBuffers();
    void translate(const rhi::CommandList& list, WGPUCommandEncoder encoder, uint32_t ringSegment);
    // per-frame staging ring (updateBuffer, fills, repacked texture rows)
    struct Staging {
        uint64_t offset = 0;
    };
    // where `bytes` go in the staging ring of `segment` (written with wgpuQueueWriteBuffer)
    std::pair<WGPUBuffer, uint64_t> stage(uint32_t segment, const void* data, uint64_t bytes);
    uint64_t pushSlot(uint32_t segment, const void* data, uint32_t bytes);  // dynamic offset into the push ring

    // ---- WebGPU objects
    WGPUInstance instance_ = nullptr;
    WGPUAdapter adapter_ = nullptr;
    WGPUDevice device_ = nullptr;
    WGPUQueue queue_ = nullptr;
    WGPUSurface surface_ = nullptr;
    WGPUTextureFormat surfaceFormat_ = WGPUTextureFormat_BGRA8Unorm;
    WGPUPresentMode presentMode_ = WGPUPresentMode_Fifo;
    uint32_t surfaceWidth_ = 0, surfaceHeight_ = 0;
    bool surfaceDirty_ = true;
    SDL_Window* window_ = nullptr;
    WGPUTexture frameTexture_ = nullptr;
    bool float32Filterable_ = false;
    bool timestampQueries_ = false;
    bool depthClip_ = false;
    bool rg11b10Renderable_ = false;
    WGPULimits limits_{};

    // ---- frames
    std::array<FrameData, kFramesInFlight> frames_;
    uint32_t frameIndex_ = 0;
    uint64_t frameNumber_ = 0;
    uint64_t submits_ = 0;          // submits made so far
    uint64_t finishedSubmits_ = 0;  // the newest submit known done
    double lastTranslateMs_ = 0.0;
    std::atomic<uint64_t> memoryBytes_{0};  // buffers and textures made (memoryInfo)
    uint32_t errors_ = 0;
    bool inFrame_ = false;

    // ---- caches and internal resources
    std::vector<std::pair<std::string, WGPUBindGroupLayout>> layouts_;  // interned by their entries
    std::vector<std::pair<std::string, WGPUTextureView>> dummyViews_;
    std::vector<WGPUTexture> dummyTextures_;
    std::array<WGPUSampler, 4> dummySamplers_{};
    WGPUBuffer dummyBuffer_ = nullptr;
    // push constants: 3 segments (2 frames in flight + immediate lists) of pushSegmentBytes_
    WGPUBuffer pushRing_ = nullptr;
    std::vector<uint8_t> pushShadow_;
    uint64_t pushSegmentBytes_ = 0;
    std::array<uint64_t, 3> pushUsed_{};
    uint64_t pushGeneration_ = 1;
    // staging: per segment, buffers of kStagingChunk bytes (more when one frame needs more)
    struct StagingChunk {
        WGPUBuffer buffer = nullptr;
        uint64_t size = 0, used = 0;
    };
    std::array<std::vector<StagingChunk>, 3> staging_;
    std::vector<BufferRec*> uploadBuffers_;    // Upload buffers (their written pages are sent at submit)
    std::vector<BufferRec*> readbackPending_;  // Readback buffers filled by a submit not finished yet
    std::vector<QueryPoolRec*> queryPools_;
    // texture -> Readback buffer copies whose rows are not 256-byte aligned: through a staging buffer
    struct Scatter {
        WGPUBuffer staging = nullptr;
        uint64_t stagingSize = 0;
        uint32_t stagingPitch = 0;
        BufferRec* target = nullptr;
        uint64_t targetOffset = 0;
        uint32_t targetPitch = 0;
        uint32_t rowBytes = 0;
        uint32_t rows = 0;  // every row of every layer
        uint64_t submit = 0;
    };
    std::vector<Scatter> scatters_;
    WGPUBindGroup clearBindGroup_ = nullptr;
    // the list being translated, indexed (reused: no allocation per frame once it has grown)
    struct IndexedCommand {
        rhi::cmd::Op op;
        const uint8_t* data;
        bool consumed;  // a timestamp written by the pass next to it (WebGpuCommands.cpp)
    };
    std::vector<IndexedCommand> commandIndex_;
    // the depth clear inside a render pass (clearAttachments): a pipeline per depth format and sample count
    struct ClearPipeline {
        WGPUTextureFormat format;
        uint32_t samples;
        WGPURenderPipeline pipeline;
    };
    std::vector<ClearPipeline> clearPipelines_;
    WGPUShaderModule clearShader_ = nullptr;
    WGPURenderPipeline clearPipeline(WGPUTextureFormat format, uint32_t samples);
    std::vector<std::function<void()>> immediateDeletions_;
};

// Formats and enums (WebGpuDevice.cpp).
WGPUTextureFormat toWgpu(rhi::Format format);
bool isDepthOrStencil(WGPUTextureFormat format);
uint32_t blockBytes(rhi::Format format);

}  // namespace me::webgpu
