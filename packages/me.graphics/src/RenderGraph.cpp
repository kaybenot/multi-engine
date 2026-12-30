#include "me/render/RenderGraph.h"

#include <algorithm>
#include <cstring>

#include <unordered_map>

#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/render/FrameCapture.h"
#include "me/rhi/Debug.h"

namespace me::render {

namespace {

constexpr rhi::Stages kShaderStages =
    rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;
constexpr rhi::Stages kDepthStages = rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests;
constexpr rhi::Access kWriteAccess = rhi::access::ShaderStorageWrite | rhi::access::ColorAttachmentWrite |
                                        rhi::access::DepthStencilAttachmentWrite | rhi::access::TransferWrite |
                                        rhi::access::HostWrite | rhi::access::MemoryWrite | rhi::access::ShaderWrite;

using rhi::aspectOf;
using rhi::bytesPerPixel;
using rhi::hasStencil;

// What a usage means for the GPU (Vulkan semantics: layouts, stages, access).
struct UsageState {
    rhi::Layout layout = rhi::Layout::Undefined;
    rhi::Stages stages = 0;
    rhi::Access access = 0;
    rhi::TextureUsage imageUsage = 0;
    rhi::BufferUsage bufferUsage = 0;
};

UsageState usageState(RGUsage usage, bool write) {
    UsageState s;
    switch (usage) {
        case RGUsage::Sampled:
            s = {rhi::Layout::ShaderReadOnly, kShaderStages, rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead,
                 rhi::texture_usage::Sampled, rhi::buffer_usage::Storage};
            break;
        case RGUsage::StorageRead:
            s = {rhi::Layout::General, kShaderStages, rhi::access::ShaderStorageRead, rhi::texture_usage::Storage,
                 rhi::buffer_usage::Storage};
            break;
        case RGUsage::StorageWrite:
            s = {rhi::Layout::General, kShaderStages, rhi::access::ShaderStorageWrite, rhi::texture_usage::Storage,
                 rhi::buffer_usage::Storage};
            break;
        case RGUsage::StorageReadWrite:
            s = {rhi::Layout::General, kShaderStages, rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite,
                 rhi::texture_usage::Storage, rhi::buffer_usage::Storage};
            break;
        case RGUsage::ColorAttachment:
            s = {rhi::Layout::ColorAttachment, rhi::stage::ColorAttachmentOutput,
                 rhi::access::ColorAttachmentRead | rhi::access::ColorAttachmentWrite, rhi::texture_usage::ColorAttachment, 0};
            break;
        case RGUsage::DepthAttachment:
            s = {rhi::Layout::DepthStencilAttachment, kDepthStages,
                 rhi::access::DepthStencilAttachmentRead | (write ? rhi::access::DepthStencilAttachmentWrite : 0),
                 rhi::texture_usage::DepthStencilAttachment, 0};
            break;
        case RGUsage::DepthRead:
            s = {rhi::Layout::DepthStencilReadOnly, kDepthStages, rhi::access::DepthStencilAttachmentRead,
                 rhi::texture_usage::DepthStencilAttachment, 0};
            break;
        case RGUsage::TransferSrc:
            s = {rhi::Layout::TransferSrc, rhi::stage::AllTransfer, rhi::access::TransferRead,
                 rhi::texture_usage::TransferSrc, rhi::buffer_usage::TransferSrc};
            break;
        case RGUsage::TransferDst:
            s = {rhi::Layout::TransferDst, rhi::stage::AllTransfer, rhi::access::TransferWrite,
                 rhi::texture_usage::TransferDst, rhi::buffer_usage::TransferDst};
            break;
        case RGUsage::Uniform:
            s = {rhi::Layout::Undefined, kShaderStages, rhi::access::UniformRead, 0, rhi::buffer_usage::Uniform};
            break;
        case RGUsage::Vertex:
            s = {rhi::Layout::Undefined, rhi::stage::VertexAttributeInput, rhi::access::VertexAttributeRead, 0,
                 rhi::buffer_usage::Vertex};
            break;
        case RGUsage::Index:
            s = {rhi::Layout::Undefined, rhi::stage::IndexInput, rhi::access::IndexRead, 0, rhi::buffer_usage::Index};
            break;
        case RGUsage::Indirect:
            s = {rhi::Layout::Undefined, rhi::stage::DrawIndirect, rhi::access::IndirectCommandRead, 0,
                 rhi::buffer_usage::Indirect};
            break;
    }
    return s;
}

// Several usages of one texture in one pass: one layout that allows all of them.
struct Merged {
    rhi::Layout layout = rhi::Layout::Undefined;
    rhi::Stages stages = 0;
    rhi::Access access = 0;
    bool write = false;
    bool attachmentDepth = false, depthRead = false, color = false, storage = false, sampled = false, transferSrc = false, transferDst = false;

    void add(RGUsage u, bool w) {
        UsageState s = usageState(u, w);
        stages |= s.stages;
        access |= s.access;
        write |= w;
        switch (u) {
            case RGUsage::DepthAttachment: attachmentDepth = true; break;
            case RGUsage::DepthRead: depthRead = true; break;
            case RGUsage::ColorAttachment: color = true; break;
            case RGUsage::StorageRead:
            case RGUsage::StorageWrite:
            case RGUsage::StorageReadWrite: storage = true; break;
            case RGUsage::Sampled: sampled = true; break;
            case RGUsage::TransferSrc: transferSrc = true; break;
            case RGUsage::TransferDst: transferDst = true; break;
            default: break;
        }
    }
    rhi::Layout resolveLayout() const {
        if (attachmentDepth) return rhi::Layout::DepthStencilAttachment;
        if (depthRead) return rhi::Layout::DepthStencilReadOnly;  // sampling allowed too
        if (color) return rhi::Layout::ColorAttachment;
        if (storage || (transferSrc && transferDst) || (sampled && (transferSrc || transferDst))) return rhi::Layout::General;
        if (transferSrc) return rhi::Layout::TransferSrc;
        if (transferDst) return rhi::Layout::TransferDst;
        if (sampled) return rhi::Layout::ShaderReadOnly;
        return rhi::Layout::General;
    }
};

}  // namespace

// ============================================================================ RGContext

rhi::Texture RGContext::image(RGTexture t) const {
    const auto& tex = graph->textures_[t.id];
    return tex.imported ? tex.import.image : graph->pool_[static_cast<size_t>(tex.pooled)].image;
}
rhi::TextureView RGContext::view(RGTexture t) const {
    const auto& tex = graph->textures_[t.id];
    return tex.imported ? tex.import.view : graph->pool_[static_cast<size_t>(tex.pooled)].view;
}
rhi::TextureView RGContext::layerView(RGTexture t, uint32_t layer) const {
    const auto& tex = graph->textures_[t.id];
    const std::vector<rhi::TextureView>& views = tex.imported ? tex.import.layerViews : graph->pool_[static_cast<size_t>(tex.pooled)].layerViews;
    if (layer < views.size()) return views[layer];
    return layer == 0 ? view(t) : rhi::TextureView{};
}
const RGTextureDesc& RGContext::desc(RGTexture t) const { return graph->textures_[t.id].desc; }
rhi::Buffer RGContext::buffer(RGBuffer b) const {
    const auto& buf = graph->buffers_[b.id];
    return buf.imported ? buf.import.buffer : graph->bufferPool_[static_cast<size_t>(buf.pooled)].buffer;
}
uint64_t RGContext::bufferOffset(RGBuffer b) const {
    const auto& buf = graph->buffers_[b.id];
    return buf.imported ? buf.import.offset : 0;
}
uint64_t RGContext::bufferSize(RGBuffer b) const { return graph->buffers_[b.id].size; }

// ============================================================================ RGBuilder

RGTexture RGBuilder::create(std::string_view name, const RGTextureDesc& desc) { return {graph_.addTexture(name, desc)}; }

RGBuffer RGBuilder::createBuffer(std::string_view name, uint64_t size) {
    RenderGraph::Buffer b;
    b.name = std::string(name);
    b.size = std::max<uint64_t>(size, 16);
    graph_.buffers_.push_back(std::move(b));
    return {static_cast<uint32_t>(graph_.buffers_.size() - 1)};
}

RGTexture RGBuilder::read(RGTexture t, RGUsage usage) {
    if (t) graph_.use(pass_, t.id, false, usage, false);
    return t;
}
RGTexture RGBuilder::write(RGTexture t, RGUsage usage) {
    if (t) graph_.use(pass_, t.id, false, usage, true);
    return t;
}
RGTexture RGBuilder::readWrite(RGTexture t, RGUsage usage) {
    if (t) graph_.use(pass_, t.id, false, usage, true);
    return t;
}
RGBuffer RGBuilder::read(RGBuffer b, RGUsage usage) {
    if (b) graph_.use(pass_, b.id, true, usage, false);
    return b;
}
RGBuffer RGBuilder::write(RGBuffer b, RGUsage usage) {
    if (b) graph_.use(pass_, b.id, true, usage, true);
    return b;
}

void RGBuilder::setColor(uint32_t slot, RGTexture t, RGLoad load, std::array<float, 4> clear, uint32_t layer) {
    if (!t || slot >= 8) return;
    RenderGraph::Pass& p = graph_.passes_[pass_];
    p.colors[slot] = {t, load, clear, layer, true};
    p.colorCount = std::max(p.colorCount, slot + 1);
    graph_.use(pass_, t.id, false, RGUsage::ColorAttachment, true);
}

void RGBuilder::setDepth(RGTexture t, RGLoad load, float clear, bool write, uint32_t layer) {
    if (!t) return;
    RenderGraph::Pass& p = graph_.passes_[pass_];
    p.depth = {t, load, {clear, 0, 0, 0}, layer, write};
    p.hasDepth = true;
    graph_.use(pass_, t.id, false, write ? RGUsage::DepthAttachment : RGUsage::DepthRead, write);
}

void RGBuilder::sideEffects() { graph_.passes_[pass_].sideEffects = true; }
void RGBuilder::costPerLabel() { graph_.passes_[pass_].costPerLabel = true; }

const RGTextureDesc& RGBuilder::desc(RGTexture t) const { return graph_.textures_[t.id].desc; }

// ============================================================================ RenderGraph

RenderGraph::RenderGraph() = default;
RenderGraph::~RenderGraph() { shutdown(); }

void RenderGraph::init(rhi::Device& device) {
    device_ = &device;
    timestampPeriodNs_ = device.caps().timestampPeriodNs;
    if (device.caps().timestamps) {
        timedCapacity_ = 64;  // grows when a frame (all its executions) has more passes
        timestamps_ = device.createTimestampPool(timedCapacity_ * 2 * rhi::Device::kFramesInFlight);
    }
}

const std::vector<RGPassInfo>& RenderGraph::passInfo() const {
    static const std::vector<RGPassInfo> none;
    if (currentCount_) return current_[currentCount_ - 1].passes;
    if (lastCount_) return last_[lastCount_ - 1].passes;
    return none;
}

void RenderGraph::shutdown() {
    if (!device_) return;
    for (PooledImage& image : pool_) destroyPooled(image);
    pool_.clear();
    for (PooledBuffer& b : bufferPool_) device_->destroyBuffer(b.buffer);
    bufferPool_.clear();
    if (timestamps_) {
        device_->destroyQueryPool(timestamps_);
        timestamps_ = {};
    }
    device_ = nullptr;
}

void RenderGraph::destroyPooled(PooledImage& image) {
    if (!device_ || !image.image) return;
    for (rhi::TextureView v : image.layerViews) device_->destroyView(v);
    device_->destroyView(image.view);
    device_->destroyTexture(image.image);
    image = {};
}

void RenderGraph::begin(uint32_t frameIndex) {
    frameIndex_ = frameIndex;
    ++frame_;
    compiled_ = false;
    passes_.clear();
    textures_.clear();
    buffers_.clear();
    namedTextures_.clear();
    namedBuffers_.clear();
    groupCount_ = 0;  // (names keep their memory)
    groupStack_.clear();
    // A new device frame: the previous one is complete (its executions become lastFrame()).
    const uint64_t frameNumber = device_ ? device_->frameNumber() + 1 : 0;  // +1: 0 means "never"
    if (frameNumber != currentFrame_) {
        std::swap(current_, last_);
        lastCount_ = currentCount_;
        currentCount_ = 0;
        currentFrame_ = frameNumber;
    }
    // a requested frame capture (the Frame Debugger): this execution records into it
    capture_ = nullptr;
    if (device_ && frameCaptureHub().pending())
        if (FrameCapture* c = frameCaptureHub().graphBegins(*device_, device_->frameNumber())) {
            const int g = c->beginGraph(label_);
            if (g >= 0) {
                capture_ = c;
                captureGraph_ = static_cast<size_t>(g);
            }
        }
    // GPU timing: every execution of every frame. The slot's previous results are complete (its
    // fence was waited before this frame could start recording into it).
    if (!timestamps_) return;
    TimedSlot& slot = timed_[frameIndex];
    if (slot.frame == frameNumber) return;
    readTimings(frameIndex);
    slot.frame = frameNumber;
    slot.statistics = perf::frames();
    slot.costs = gpuCosts().wanted();
    slot.count = 0;
    slot.reset = false;
    // (passes past the most the device's pool can have are not timed: WebGPU's query sets are small)
    const uint32_t maxCapacity = device_->caps().maxTimestampQueries / (2 * rhi::Device::kFramesInFlight);
    if (timedNeeded_ > timedCapacity_ && timedCapacity_ < maxCapacity) {
        // more passes than the pool has: a bigger pool (the other slot's results in flight are lost)
        device_->destroyQueryPool(timestamps_);
        timedCapacity_ = std::min(std::max(timedNeeded_ + timedNeeded_ / 2, timedCapacity_ * 2), maxCapacity);
        timestamps_ = device_->createTimestampPool(timedCapacity_ * 2 * rhi::Device::kFramesInFlight);
        for (TimedSlot& s : timed_) s.count = 0, s.reset = false;
    }
    timedNeeded_ = 0;
}

uint32_t RenderGraph::addTexture(std::string_view name, const RGTextureDesc& desc) {
    Texture t;
    t.name = std::string(name);
    t.desc = desc;
    t.desc.width = std::max(desc.width, 1u);
    t.desc.height = std::max(desc.height, 1u);
    t.desc.layers = std::max(desc.layers, 1u);
    t.desc.mips = std::max(desc.mips, 1u);
    textures_.push_back(std::move(t));
    return static_cast<uint32_t>(textures_.size() - 1);
}

RGTexture RenderGraph::createTexture(std::string_view name, const RGTextureDesc& desc) { return {addTexture(name, desc)}; }

RGTexture RenderGraph::importTexture(std::string_view name, const RGTextureDesc& desc, const RGImportedTexture& state) {
    const uint32_t id = addTexture(name, desc);
    Texture& t = textures_[id];
    t.imported = true;
    t.import = state;
    return {id};
}

RGBuffer RenderGraph::importBuffer(std::string_view name, const RGImportedBuffer& state) {
    Buffer b;
    b.name = std::string(name);
    b.imported = true;
    b.import = state;
    b.size = state.size;
    buffers_.push_back(std::move(b));
    return {static_cast<uint32_t>(buffers_.size() - 1)};
}

void RenderGraph::addPass(std::string_view name, RGPassType type, const std::function<RGExecute(RGBuilder&)>& setup) {
    if (compiled_) {
        logError("render graph: pass '{}' added after compile()", name);
        return;
    }
    Pass p;
    p.name = std::string(name);
    p.type = type;
    p.group = groupStack_.empty() ? UINT32_MAX : groupStack_.back();
    // the same pass name again in the same group (a mip chain, cascades): numbered in the tools
    for (const Pass& o : passes_)
        if (o.group == p.group && o.name.size() == p.name.size() && o.name == p.name) ++p.occurrence;
    passes_.push_back(std::move(p));
    const uint32_t index = static_cast<uint32_t>(passes_.size() - 1);
    RGBuilder builder(*this, index);
    RGExecute exec = setup ? setup(builder) : RGExecute{};
    passes_[index].execute = std::move(exec);
}

void RenderGraph::beginGroup(std::string_view name) {
    if (compiled_) {
        logError("render graph: group '{}' begun after compile()", name);
        return;
    }
    if (groupCount_ == groups_.size()) groups_.emplace_back();
    RGGroupInfo& g = groups_[groupCount_];
    g.name.assign(name);
    g.parent = groupStack_.empty() ? UINT32_MAX : groupStack_.back();
    g.depth = static_cast<uint32_t>(groupStack_.size());
    groupStack_.push_back(static_cast<uint32_t>(groupCount_++));
}

void RenderGraph::endGroup() {
    if (groupStack_.empty()) {
#ifndef NDEBUG
        logError("render graph: endGroup() without a group");
#endif
        return;
    }
    groupStack_.pop_back();
}

void RenderGraph::groupPath(uint32_t group, std::string& out) const {
    out.clear();
    uint32_t chain[32];
    uint32_t n = 0;
    for (uint32_t g = group; g != UINT32_MAX && g < groupCount_ && n < 32; g = groups_[g].parent) chain[n++] = g;
    while (n-- > 0) {
        if (!out.empty()) out += '\x1f';
        out += groups_[chain[n]].name;
    }
}

// Debug labels of the groups around pass group `group` (graphics debuggers, the frame's commands):
// closes the open groups the pass is not in and opens the ones it is in.
void RenderGraph::groupLabels(rhi::CommandList& cmd, uint32_t group) {
    uint32_t chain[32];
    uint32_t n = 0;
    for (uint32_t g = group; g != UINT32_MAX && g < groupCount_ && n < 32; g = groups_[g].parent) chain[n++] = g;
    // chain[n-1] is the outermost; the open labels match from the outside in as far as they agree
    size_t same = 0;
    while (same < openLabels_.size() && same < n && openLabels_[same] == chain[n - 1 - same]) ++same;
    while (openLabels_.size() > same) {
        cmd.endLabel();
        openLabels_.pop_back();
    }
    for (size_t k = same; k < n; ++k) {
        const uint32_t g = chain[n - 1 - k];
        cmd.beginLabel(groups_[g].name, 0x9AA5B1FFu);
        openLabels_.push_back(g);
    }
}

void RenderGraph::use(uint32_t pass, uint32_t resource, bool buffer, RGUsage usage, bool write) {
    passes_[pass].accesses.push_back({resource, buffer, usage, write});
}

void RenderGraph::setTexture(std::string_view key, RGTexture t) {
    for (auto& [k, v] : namedTextures_)
        if (k == key) {
            v = t;
            return;
        }
    namedTextures_.emplace_back(std::string(key), t);
}
RGTexture RenderGraph::texture(std::string_view key) const {
    for (const auto& [k, v] : namedTextures_)
        if (k == key) return v;
    return {};
}
void RenderGraph::setBuffer(std::string_view key, RGBuffer b) {
    for (auto& [k, v] : namedBuffers_)
        if (k == key) {
            v = b;
            return;
        }
    namedBuffers_.emplace_back(std::string(key), b);
}
RGBuffer RenderGraph::buffer(std::string_view key) const {
    for (const auto& [k, v] : namedBuffers_)
        if (k == key) return v;
    return {};
}

const RGTextureDesc& RenderGraph::desc(RGTexture t) const { return textures_[t.id].desc; }
const std::string& RenderGraph::name(RGTexture t) const { return textures_[t.id].name; }
bool RenderGraph::isImported(RGTexture t) const { return textures_[t.id].imported; }

RGTextureState RenderGraph::finalState(RGTexture t) const {
    const Texture& tex = textures_[t.id];
    return {tex.layout, tex.writeStages | tex.readStages, tex.writeAccess};
}

// ---------------------------------------------------------------------------- pool

int RenderGraph::acquireImage(const Texture& t) {
    // a captured frame: no aliasing (every texture its own image, kept by the capture)
    for (size_t i = 0; !capture_ && i < pool_.size(); ++i) {
        PooledImage& p = pool_[i];
        if (!p.busy && p.image && p.desc.sameImage(t.desc) && (p.usage & t.usage) == t.usage) {
            p.busy = true;
            p.lastFrame = frame_;
            return static_cast<int>(i);
        }
    }
    PooledImage p;
    p.desc = t.desc;
    p.usage = t.usage;
    rhi::TextureDesc td;
    td.format = t.desc.format;
    td.width = t.desc.width;
    td.height = t.desc.height;
    td.mips = t.desc.mips;
    td.layers = t.desc.layers;
    td.samples = std::max(1u, t.desc.samples);
    td.usage = t.usage | (capture_ ? rhi::texture_usage::TransferSrc : 0u);
    td.name = t.name.c_str();  // the first texture placed in it (later ones may share the memory)
    td.visualize = t.desc.visualize;
    p.image = device_->createTexture(td);
    if (!p.image) {
        logError("render graph: cannot create texture '{}' ({}x{})", t.name, t.desc.width, t.desc.height);
        return -1;
    }
    const rhi::Aspect aspect = aspectOf(t.desc.format) & ~rhi::aspect::Stencil;
    rhi::ViewDesc vd;
    vd.type = t.desc.layers > 1 ? rhi::ViewType::Tex2DArray : rhi::ViewType::Tex2D;
    vd.aspect = aspect;
    vd.mipCount = t.desc.mips;
    vd.layerCount = t.desc.layers;
    p.view = device_->createView(p.image, vd);
    if (t.desc.layers > 1)
        for (uint32_t l = 0; l < t.desc.layers; ++l) {
            vd.type = rhi::ViewType::Tex2D;
            vd.mipCount = 1;
            vd.baseLayer = l;
            vd.layerCount = 1;
            p.layerViews.push_back(device_->createView(p.image, vd));
        }
    p.bytes = uint64_t{t.desc.width} * t.desc.height * t.desc.layers * std::max(1u, t.desc.samples) * bytesPerPixel(t.desc.format);
    p.busy = true;
    p.lastFrame = frame_;
    p.captureOwned = capture_ != nullptr;
    for (size_t i = 0; i < pool_.size(); ++i)
        if (!pool_[i].image) {
            pool_[i] = std::move(p);
            return static_cast<int>(i);
        }
    pool_.push_back(std::move(p));
    return static_cast<int>(pool_.size() - 1);
}

int RenderGraph::acquireBuffer(const Buffer& b) {
    for (size_t i = 0; !capture_ && i < bufferPool_.size(); ++i) {
        PooledBuffer& p = bufferPool_[i];
        if (!p.busy && p.buffer && p.size >= b.size && p.size <= b.size * 2) {
            p.busy = true;
            p.lastFrame = frame_;
            return static_cast<int>(i);
        }
    }
    PooledBuffer p;
    p.size = b.size;
    p.buffer = device_->createBuffer({b.size,
                                      rhi::buffer_usage::Storage | rhi::buffer_usage::Uniform | rhi::buffer_usage::Vertex | rhi::buffer_usage::Index |
                                          rhi::buffer_usage::Indirect | rhi::buffer_usage::TransferSrc | rhi::buffer_usage::TransferDst,
                                      rhi::Memory::GpuOnly, b.name.c_str()});
    if (!p.buffer) {
        logError("render graph: cannot create buffer '{}' ({} bytes)", b.name, b.size);
        return -1;
    }
    p.busy = true;
    p.lastFrame = frame_;
    p.captureOwned = capture_ != nullptr;
    for (size_t i = 0; i < bufferPool_.size(); ++i)
        if (!bufferPool_[i].buffer) {
            bufferPool_[i] = p;
            return static_cast<int>(i);
        }
    bufferPool_.push_back(p);
    return static_cast<int>(bufferPool_.size() - 1);
}

// ---------------------------------------------------------------------------- compile

void RenderGraph::planBuffer(Pass& pass, Buffer& b, RGUsage usage, bool write) {
    const UsageState s = usageState(usage, write);
    const rhi::Access access = write ? s.access : (s.access & ~kWriteAccess);
    if (write || (s.stages & ~b.visibleStages)) {
        if (b.writeStages || (write && b.readStages)) {
            rhi::BufferBarrier bb;
            bb.srcStages = b.writeStages | (write ? b.readStages : 0);
            bb.srcAccess = b.writeAccess;
            bb.dstStages = s.stages;
            bb.dstAccess = access;
            bb.offset = b.imported ? b.import.offset : 0;
            bb.size = b.imported ? b.import.size : UINT64_MAX;
            pass.bufferBarriers.push_back(bb);  // the buffer handle is filled in at execute()
        }
        if (write) {
            b.writeStages = s.stages;
            b.writeAccess = s.access & kWriteAccess;
            b.readStages = 0;
            b.visibleStages = 0;
        } else {
            b.visibleStages |= s.stages;
        }
    }
    if (!write) b.readStages |= s.stages;
}

void RenderGraph::compile() {
    ME_PROFILE_SCOPE("Render graph: compile");
    if (compiled_) return;
    compiled_ = true;
    const uint32_t passCount = static_cast<uint32_t>(passes_.size());
    if (!groupStack_.empty()) {
#ifndef NDEBUG
        logError("render graph: group '{}' was not closed (endGroup) before compile()", groups_[groupStack_.back()].name);
#endif
        groupStack_.clear();
    }

    // ---- culling: walk backwards from what leaves the graph (imported resources, side effects)
    std::vector<uint8_t> neededTex(textures_.size(), 0), neededBuf(buffers_.size(), 0);
    for (size_t i = 0; i < textures_.size(); ++i) neededTex[i] = textures_[i].imported;
    for (size_t i = 0; i < buffers_.size(); ++i) neededBuf[i] = buffers_[i].imported;
    for (uint32_t i = passCount; i-- > 0;) {
        Pass& p = passes_[i];
        bool keep = p.sideEffects;
        for (const Access& a : p.accesses)
            if (a.write && (a.buffer ? neededBuf[a.resource] : neededTex[a.resource])) keep = true;
        p.culled = !keep;
        if (keep)
            for (const Access& a : p.accesses) (a.buffer ? neededBuf[a.resource] : neededTex[a.resource]) = 1;
    }

    // ---- lifetimes and usage flags of transient resources (kept passes only)
    for (uint32_t i = 0; i < passCount; ++i) {
        const Pass& p = passes_[i];
        if (p.culled) continue;
        for (const Access& a : p.accesses) {
            if (a.buffer) {
                Buffer& b = buffers_[a.resource];
                b.firstUse = std::min(b.firstUse, i);
                b.lastUse = std::max(b.lastUse, i);
            } else {
                Texture& t = textures_[a.resource];
                t.firstUse = std::min(t.firstUse, i);
                t.lastUse = std::max(t.lastUse, i);
                t.usage |= usageState(a.usage, a.write).imageUsage | t.desc.extraUsage;
            }
        }
    }

    // ---- initial tracking state
    for (Texture& t : textures_) {
        if (t.imported) {
            t.layout = t.import.layout;
            t.writeStages = t.import.stages;
            t.writeAccess = t.import.access & kWriteAccess;
            t.readStages = 0;
            t.visibleStages = 0;
            t.content = t.import.layout != rhi::Layout::Undefined;
        }
    }
    for (Buffer& b : buffers_) {
        if (b.imported) {
            b.writeStages = b.import.stages;
            b.writeAccess = b.import.access & kWriteAccess;
        }
    }

    // ---- barriers, pool placement
    stats_ = {};
    std::vector<Merged> merged;
    std::vector<uint32_t> touched;
    for (uint32_t i = 0; i < passCount; ++i) {
        Pass& p = passes_[i];
        if (p.culled) {
            ++stats_.culled;
            continue;
        }
        ++stats_.passes;
        // place transient resources first used here
        for (const Access& a : p.accesses) {
            if (a.buffer) {
                Buffer& b = buffers_[a.resource];
                if (!b.imported && b.pooled < 0 && b.firstUse == i) {
                    b.pooled = acquireBuffer(b);
                    if (b.pooled >= 0) {
                        b.writeStages = bufferPool_[static_cast<size_t>(b.pooled)].stages;
                        b.writeAccess = bufferPool_[static_cast<size_t>(b.pooled)].access;
                    }
                }
            } else {
                Texture& t = textures_[a.resource];
                if (!t.imported && t.pooled < 0 && t.firstUse == i) {
                    t.pooled = acquireImage(t);
                    ++stats_.textures;
                    if (t.pooled >= 0) {
                        const PooledImage& pi = pool_[static_cast<size_t>(t.pooled)];
                        t.layout = rhi::Layout::Undefined;
                        t.writeStages = pi.stages;
                        t.writeAccess = pi.access;
                        t.content = false;
                    }
                }
            }
        }
        // merge the uses of each texture in this pass
        merged.assign(textures_.size(), Merged{});
        touched.clear();
        for (const Access& a : p.accesses) {
            if (a.buffer) continue;
            if (merged[a.resource].stages == 0) touched.push_back(a.resource);
            merged[a.resource].add(a.usage, a.write);
        }
        for (uint32_t id : touched) {
            Texture& t = textures_[id];
            if (!t.imported && t.pooled < 0) continue;  // could not be created
            const Merged& m = merged[id];
            const rhi::Layout layout = m.resolveLayout();
            const rhi::Access access = m.write ? m.access : (m.access & ~kWriteAccess);
            // Render targets that are cleared or fully overwritten do not need their old content.
            bool discard = !t.content;
            if (m.write) {
                for (uint32_t c = 0; c < p.colorCount; ++c)
                    if (p.colors[c].texture.id == id && p.colors[c].load != RGLoad::Load) discard = true;
                if (p.hasDepth && p.depth.texture.id == id && p.depth.load != RGLoad::Load) discard = true;
                if (m.sampled || m.depthRead) discard = !t.content;  // also read in this pass
            }
            const bool layoutChange = layout != t.layout;
            if (layoutChange || m.write || (m.stages & ~t.visibleStages)) {
                // a layout change or a write waits for everything before it (WAR / WAW); a read
                // only for the last write (or transition)
                const bool needed = layoutChange || (m.write ? (t.writeStages | t.readStages) != 0 : t.writeStages != 0);
                if (needed) {
                    rhi::TextureBarrier b;
                    b.srcStages = (layoutChange || m.write) ? (t.writeStages | t.readStages) : t.writeStages;
                    if (!b.srcStages) b.srcStages = rhi::stage::None;
                    b.srcAccess = t.writeAccess;
                    b.dstStages = m.stages;
                    b.dstAccess = access;
                    b.oldLayout = discard ? rhi::Layout::Undefined : t.layout;
                    b.newLayout = layout;
                    b.aspect = aspectOf(t.desc.format);
                    p.imageBarriers.push_back(b);  // the image is filled in at execute()
                    p.imageBarrierTargets.push_back(id);
                    ++stats_.barriers;
                }
                t.layout = layout;
                if (m.write) {
                    t.writeStages = m.stages;
                    t.writeAccess = m.access & kWriteAccess;
                    t.readStages = 0;
                    t.visibleStages = m.stages;
                } else {
                    if (layoutChange) {
                        // the transition is ordered before these stages; later readers in other stages wait for them
                        t.writeStages = m.stages;
                        t.writeAccess = 0;
                        t.visibleStages = m.stages;
                    } else {
                        t.visibleStages |= m.stages;
                    }
                }
            }
            if (!m.write) t.readStages |= m.stages;
            t.content = true;
        }
        if (capture_) {  // where every texture it touched is left (its snapshots copy from there)
            p.endLayouts.clear();
            for (uint32_t id : touched) p.endLayouts.emplace_back(id, textures_[id].layout);
        }
        for (const Access& a : p.accesses) {
            if (!a.buffer) continue;
            Buffer& b = buffers_[a.resource];
            if (!b.imported && b.pooled < 0) continue;
            const size_t before = p.bufferBarriers.size();
            planBuffer(p, b, a.usage, a.write);
            if (p.bufferBarriers.size() > before) {
                p.bufferBarrierTargets.push_back(a.resource);
                ++stats_.barriers;
            }
        }
        // free transient resources last used here (their memory goes to the next texture of the same kind)
        for (const Access& a : p.accesses) {
            if (a.buffer) {
                Buffer& b = buffers_[a.resource];
                if (!b.imported && b.pooled >= 0 && b.lastUse == i && bufferPool_[static_cast<size_t>(b.pooled)].busy) {
                    PooledBuffer& pb = bufferPool_[static_cast<size_t>(b.pooled)];
                    pb.busy = false;
                    pb.stages = b.writeStages | b.readStages;
                    pb.access = b.writeAccess;
                }
            } else {
                Texture& t = textures_[a.resource];
                if (!t.imported && t.pooled >= 0 && t.lastUse == i && pool_[static_cast<size_t>(t.pooled)].busy) {
                    PooledImage& pi = pool_[static_cast<size_t>(t.pooled)];
                    pi.busy = false;
                    pi.stages = t.writeStages | t.readStages;
                    pi.access = t.writeAccess;
                }
            }
        }
    }

    // ---- unused pool entries go away after a while (resolution changes, features switched off)
    for (PooledImage& pi : pool_) {
        pi.busy = false;
        if (pi.image && frame_ - pi.lastFrame > 30) destroyPooled(pi);
    }
    for (PooledBuffer& pb : bufferPool_) {
        pb.busy = false;
        if (pb.buffer && frame_ - pb.lastFrame > 30) {
            device_->destroyBuffer(pb.buffer);
            pb = {};
        }
    }
    for (const PooledImage& pi : pool_)
        if (pi.image) {
            ++stats_.pooledImages;
            stats_.pooledBytes += pi.bytes;
        }
}

// ---------------------------------------------------------------------------- execute

void RenderGraph::readTimings(uint32_t slot) {
    TimedSlot& s = timed_[slot];
    if (!timestamps_ || !device_ || !s.count) return;
    const uint32_t base = slot * timedCapacity_ * 2;
    timestampScratch_.assign(s.count * 2, 0);
    if (!device_->timestamps(timestamps_, base, static_cast<uint32_t>(s.count * 2), timestampScratch_.data())) return;
    // the results replace the previous ones (vectors and strings keep their memory)
    size_t n = 0;
    uint64_t done = 0;                // when the passes before were done
    const TimedPass* before = nullptr;
    for (size_t i = 0; i < s.count; ++i) {
        uint64_t a = timestampScratch_[i * 2];
        const uint64_t b = timestampScratch_[i * 2 + 1];
        if (b < a) continue;
        if (const TimedPass& p = s.passes[i]; p.depth == 0) {
            // A pass takes the time from the end of the ones before it to its own: what of it ran beside them took no time of its
            // own, and what the card waited for in between are the pass's barriers.
            const bool next = before && before->execution == p.execution && before->label == p.label;
            a = std::min(next ? done : std::max(a, done), b);
            done = std::max(done, b);
            before = &p;
        }
        if (n == lastTimes_.size()) lastTimes_.emplace_back();
        Measured& m = lastTimes_[n++];
        m.label = s.passes[i].label;
        m.name = s.passes[i].name;
        m.execution = s.passes[i].execution;
        m.occurrence = s.passes[i].occurrence;
        m.depth = s.passes[i].depth;
        m.cost = s.passes[i].cost;
        m.groups = s.passes[i].groups;
        m.beginNs = static_cast<uint64_t>(static_cast<double>(a) * timestampPeriodNs_);
        m.endNs = static_cast<uint64_t>(static_cast<double>(b) * timestampPeriodNs_);
        m.ms = static_cast<float>(static_cast<double>(m.endNs - m.beginNs) / 1e6);
    }
    lastTimes_.resize(n);
    if (profiling::gpuTimeline()) sendGpuZones(slot);
    if (s.costs) sendCosts(s.statistics);
}

// What each stage and effect took (GpuCosts). The label groups of a pass come right after it.
void RenderGraph::sendCosts(uint64_t frame) {
    for (size_t i = 0; i < lastTimes_.size();) {
        const Measured& pass = lastTimes_[i++];
        float inside = 0.0f;
        for (; i < lastTimes_.size() && lastTimes_[i].depth != 0; ++i) {
            const Measured& label = lastTimes_[i];
            if (label.depth != 1 || !label.cost) continue;
            std::string_view name = label.name;  // "Cascade 2": all of them together
            if (const size_t end = name.find_last_not_of("0123456789"); end != std::string_view::npos && end + 1 < name.size() && name[end] == ' ') name = name.substr(0, end);
            costs_.add(label.label, label.groups, name, label.ms);
            inside += label.ms;
        }
        costs_.add(pass.label, pass.groups, pass.name, std::max(pass.ms - inside, 0.0f));
    }
    costs_.finish(frame);
}

// The profiler records: the slot's passes and label groups as GPU zones on the CPU's clock.
void RenderGraph::sendGpuZones(uint32_t slot) {
    if (lastTimes_.empty() || !profiling::sink()) return;
    int64_t offset = 0;  // CPU ns = GPU ns + offset
    uint64_t gpuNs = 0;
    int64_t cpuNs = 0;
    if (device_->calibrateTimestamps(gpuNs, cpuNs)) {
        offset = cpuNs - static_cast<int64_t>(gpuNs);
    } else {
        // estimated: the frame's first GPU work starts when the CPU submitted it (true when the GPU
        // waits for work; a busy GPU starts later, so these zones may sit a little early)
        uint64_t first = UINT64_MAX;
        for (const Measured& m : lastTimes_) first = std::min(first, m.beginNs);
        offset = device_->submitTime(slot) - static_cast<int64_t>(first);
        if (!*profiling::gpuClockNote()) profiling::setGpuClockNote("estimated from submits");
    }
    // groups of passes: the span of their passes (no queries of their own); only while recording
    struct GroupSpan {
        std::string_view label, path;
        uint16_t depth;
        uint64_t begin, end;
    };
    std::vector<GroupSpan> spans;
    for (const Measured& m : lastTimes_) {
        const std::string_view label = m.label.empty() ? std::string_view("Render graph") : std::string_view(m.label);
        uint16_t groupDepth = 0;
        if (!m.groups.empty()) {
            groupDepth = 1;
            for (char c : m.groups) groupDepth += c == '\x1f';
        }
        profiling::GpuZone z;
        z.name = profiling::intern(m.name);
        z.track = profiling::intern(label);
        z.depth = static_cast<uint16_t>(groupDepth + m.depth);
        z.kind = m.depth == 0 ? profiling::GpuZoneKind::Pass : profiling::GpuZoneKind::Label;
        z.start = static_cast<int64_t>(m.beginNs) + offset;
        z.end = static_cast<int64_t>(m.endNs) + offset;
        profiling::gpuZone(z);
        if (m.depth != 0 || m.groups.empty()) continue;
        const std::string_view all(m.groups);
        uint16_t depth = 0;
        for (size_t at = 0;; ++depth) {
            const size_t sep = all.find('\x1f', at);
            const std::string_view prefix = all.substr(0, sep);
            auto it = std::find_if(spans.begin(), spans.end(), [&](const GroupSpan& g) { return g.label == label && g.path == prefix; });
            if (it == spans.end()) spans.push_back({label, prefix, depth, m.beginNs, m.endNs});
            else {
                it->begin = std::min(it->begin, m.beginNs);
                it->end = std::max(it->end, m.endNs);
            }
            if (sep == std::string_view::npos) break;
            at = sep + 1;
        }
    }
    for (const GroupSpan& g : spans) {
        const size_t last = g.path.rfind('\x1f');
        profiling::GpuZone z;
        z.name = profiling::intern(last == std::string_view::npos ? g.path : g.path.substr(last + 1));
        z.track = profiling::intern(g.label);
        z.depth = g.depth;
        z.kind = profiling::GpuZoneKind::Group;
        z.start = static_cast<int64_t>(g.begin) + offset;
        z.end = static_cast<int64_t>(g.end) + offset;
        profiling::gpuZone(z);
    }
}

// Copies a pass's commands and puts timestamps around its label groups (not the pass's own label,
// timed already). Groups past the pool's room stay untimed; the pool grows for the next frame.
void RenderGraph::spliceTimedLabels(rhi::CommandList& from, rhi::CommandList& to, TimedSlot& slot, uint32_t queryBase, const std::string& groups, bool cost) {
    labelStack_.clear();
    int depth = 0;
    rhi::CommandList::Reader reader(from);
    rhi::cmd::Op op;
    const uint8_t* data;
    while (reader.next(op, data)) {
        if (op == rhi::cmd::Op::BeginLabel) {
            to.appendCommand(data);
            ++depth;
            if (depth == 1) continue;  // the pass itself
            ++timedNeeded_;
            if (slot.count >= timedCapacity_) {
                labelStack_.push_back(-1);
                continue;
            }
            rhi::cmd::Label l;
            std::memcpy(&l, data, sizeof l);
            if (slot.count == slot.passes.size()) slot.passes.emplace_back();
            TimedPass& tp = slot.passes[slot.count];
            tp.label = label_;
            tp.execution = 0;
            tp.cost = cost;
            tp.name.assign(reinterpret_cast<const char*>(data + sizeof l), l.length);
            tp.occurrence = 0;
            tp.depth = static_cast<uint16_t>(depth - 1);
            tp.groups = groups;
            labelStack_.push_back(static_cast<int>(slot.count));
            to.writeTimestamp(rhi::stage::AllCommands, timestamps_, queryBase + static_cast<uint32_t>(slot.count) * 2);
            ++slot.count;
        } else if (op == rhi::cmd::Op::EndLabel) {
            if (depth > 1 && !labelStack_.empty()) {
                const int entry = labelStack_.back();
                labelStack_.pop_back();
                if (entry >= 0) to.writeTimestamp(rhi::stage::AllCommands, timestamps_, queryBase + static_cast<uint32_t>(entry) * 2 + 1);
            }
            --depth;
            to.appendCommand(data);
        } else {
            to.appendCommand(data);
        }
    }
    // a group left open (should not happen): its end is the pass's end
    while (!labelStack_.empty()) {
        if (labelStack_.back() >= 0) to.writeTimestamp(rhi::stage::AllCommands, timestamps_, queryBase + static_cast<uint32_t>(labelStack_.back()) * 2 + 1);
        labelStack_.pop_back();
    }
}

void RenderGraph::fillInfo(RGExecutionInfo& info) {
    info.label = label_;
    info.groups.resize(groupCount_);
    for (size_t i = 0; i < groupCount_; ++i) {
        info.groups[i].name = groups_[i].name;
        info.groups[i].parent = groups_[i].parent;
        info.groups[i].depth = groups_[i].depth;
    }
    info.textureCount = static_cast<uint32_t>(textures_.size());
    info.resources.resize(textures_.size() + buffers_.size());
    for (size_t i = 0; i < textures_.size(); ++i) {
        const Texture& t = textures_[i];
        RGResourceInfo& r = info.resources[i];
        r.name = t.name;
        r.buffer = false;
        r.imported = t.imported;
        r.desc = t.desc;
        r.size = uint64_t{t.desc.width} * t.desc.height * t.desc.layers * std::max(1u, t.desc.samples) * bytesPerPixel(t.desc.format);
        r.firstPass = t.firstUse;
        r.lastPass = t.lastUse;
        r.pooled = t.pooled;
        r.texture = t.imported ? t.import.image : (t.pooled >= 0 ? pool_[static_cast<size_t>(t.pooled)].image : rhi::Texture{});
        r.bufferHandle = {};
    }
    for (size_t i = 0; i < buffers_.size(); ++i) {
        const Buffer& b = buffers_[i];
        RGResourceInfo& r = info.resources[textures_.size() + i];
        r.name = b.name;
        r.buffer = true;
        r.imported = b.imported;
        r.desc = {};
        r.size = b.imported && b.import.size == UINT64_MAX && device_ ? device_->bufferSize(b.import.buffer) : b.size;
        r.firstPass = b.firstUse;
        r.lastPass = b.lastUse;
        r.pooled = b.pooled;
        r.texture = {};
        r.bufferHandle = b.imported ? b.import.buffer : (b.pooled >= 0 ? bufferPool_[static_cast<size_t>(b.pooled)].buffer : rhi::Buffer{});
    }
}

namespace {
uint32_t passColor(RGPassType type) {
    switch (type) {
        case RGPassType::Raster: return 0x4A90E2FFu;
        case RGPassType::Compute: return 0x50C878FFu;
        case RGPassType::Transfer: return 0xE2A64AFFu;
        case RGPassType::Custom: return 0xB07CE8FFu;
    }
    return 0;
}
}  // namespace

void RenderGraph::execute(rhi::CommandList& cmd) {
    ME_PROFILE_SCOPE("Render graph: execute");
    if (!compiled_) compile();

    uint32_t execution = 0;  // the same label earlier in this frame (previews)
    for (size_t i = 0; i < currentCount_; ++i) execution += current_[i].label == label_;
    // this execution's record (reused between frames)
    if (currentCount_ == current_.size()) current_.emplace_back();
    RGExecutionInfo& info = current_[currentCount_++];
    fillInfo(info);
    info.passes.resize(passes_.size());
    info.gpuMs = -1.0f;

    TimedSlot& slot = timed_[frameIndex_];
    const bool timing = timestamps_ && slot.frame == currentFrame_;
    const uint32_t queryBase = frameIndex_ * timedCapacity_ * 2;
    if (timing && !slot.reset) {
        cmd.resetQueries(timestamps_, queryBase, timedCapacity_ * 2);
        slot.reset = true;
    }
    bool firstTimed = true;
    size_t timeCursor = 0;  // results come in the same order as the passes, usually

    std::vector<rhi::TextureBarrier>& images = images_;
    std::vector<rhi::BufferBarrier>& buffers = buffersScratch_;
    if (capture_) captureStart(info);
    const bool groupMarkers = device_ && device_->caps().debugMarkers;
    // the group path of the passes ("Post-processing\x1fBloom"), built again only when the group changes
    uint32_t pathGroup = UINT32_MAX - 1;
    const auto groupPathOf = [&](uint32_t group) -> const std::string& {
        if (group != pathGroup) {
            groupPath(group, groupScratch_);
            pathGroup = group;
        }
        return groupScratch_;
    };

    for (size_t passIndex = 0; passIndex < passes_.size(); ++passIndex) {
        Pass& p = passes_[passIndex];
        RGPassInfo& pi = info.passes[passIndex];
        pi.name = p.name;
        pi.type = p.type;
        pi.culled = p.culled;
        pi.group = p.group;
        pi.occurrence = p.occurrence;
        pi.gpuMs = -1.0f;
        pi.gpuBeginNs = pi.gpuEndNs = 0;
        pi.barriers = static_cast<uint32_t>(p.imageBarriers.size() + p.bufferBarriers.size());
        pi.reads.clear();
        pi.writes.clear();
        pi.uses.clear();
        for (const Access& a : p.accesses) {
            const std::string& n = a.buffer ? buffers_[a.resource].name : textures_[a.resource].name;
            std::vector<std::string>& list = a.write ? pi.writes : pi.reads;
            if (std::find(list.begin(), list.end(), n) == list.end()) list.push_back(n);
            pi.uses.push_back({a.buffer ? static_cast<uint32_t>(textures_.size()) + a.resource : a.resource, a.usage, a.write});
        }
        // the latest measured time of the same pass of the same execution label
        uint32_t occurrence = 0;
        for (size_t j = 0; j < passIndex; ++j)
            if (!passes_[j].culled && passes_[j].name.size() == p.name.size() && passes_[j].name == p.name) ++occurrence;
        for (size_t k = 0; k < lastTimes_.size(); ++k) {
            const Measured& m = lastTimes_[(timeCursor + k) % lastTimes_.size()];
            if (m.depth == 0 && m.occurrence == occurrence && m.execution == execution && m.name == p.name && m.label == label_) {
                pi.gpuMs = m.ms;
                pi.gpuBeginNs = m.beginNs;
                pi.gpuEndNs = m.endNs;
                timeCursor = (timeCursor + k + 1) % lastTimes_.size();
                if (!p.culled) info.gpuMs = (info.gpuMs < 0 ? 0.0f : info.gpuMs) + m.ms;
                break;
            }
        }
        if (p.culled) continue;
        // the labels of the groups around it (in the frame's list: graphics debuggers see the groups)
        // (only when labels reach a graphics debugger: the Frame Debugger and the profiler take the
        // groups from the graph, so a frame without debug markers records no group commands)
        if (groupMarkers && (groupCount_ || !openLabels_.empty())) groupLabels(cmd, p.group);

        // a captured frame: the pass records into its own list first (kept by the capture), the
        // snapshots go around it in the frame's list
        if (capture_) captureBefore(cmd, static_cast<uint32_t>(passIndex));
        // the profiler: recording each pass is a zone named after it (only while something listens)
        const profiling::Scope passZone(profiling::sink() ? profiling::intern(p.name) : "");
        // the profiler's GPU track: label groups inside non-raster passes get timestamps (Vulkan:
        // timestamps may sit anywhere; WebGPU only at pass boundaries)
        const bool timeLabels = !capture_ && timing && (profiling::gpuTimeline() || (slot.costs && p.costPerLabel)) && p.type != RGPassType::Raster &&
                                device_->caps().backend == rhi::Backend::Vulkan;
        if (timeLabels) labelList_.reset();
        rhi::CommandList& out = capture_ ? passList_ : timeLabels ? labelList_ : cmd;
        RGContext ctx(out);
        ctx.frameIndex = frameIndex_;
        ctx.graph = this;
        out.beginLabel(p.name, passColor(p.type));

        // barriers (resource handles resolved now: pool placement is final)
        images.clear();
        buffers.clear();
        for (size_t i = 0; i < p.imageBarriers.size(); ++i) {
            const Texture& t = textures_[p.imageBarrierTargets[i]];
            rhi::TextureBarrier b = p.imageBarriers[i];
            b.texture = t.imported ? t.import.image : pool_[static_cast<size_t>(t.pooled)].image;
            images.push_back(b);
        }
        for (size_t i = 0; i < p.bufferBarriers.size(); ++i) {
            const Buffer& buf = buffers_[p.bufferBarrierTargets[i]];
            rhi::BufferBarrier b = p.bufferBarriers[i];
            b.buffer = buf.imported ? buf.import.buffer : bufferPool_[static_cast<size_t>(buf.pooled)].buffer;
            buffers.push_back(b);
        }
        out.barrier(images, buffers);

        const bool timedPass = timing && slot.count < timedCapacity_;
        if (timing) ++timedNeeded_;
        if (timedPass) {
            // The first pass starts when the work before it is done (the last frame, another graph): from the top of the
            // pipe its time, and the frame's, would count that work too while the GPU has frames waiting.
            out.writeTimestamp(firstTimed ? rhi::stage::AllCommands : rhi::stage::TopOfPipe, timestamps_, queryBase + static_cast<uint32_t>(slot.count) * 2);
            firstTimed = false;
        }

        ctx.extent = {0, 0};
        ctx.colorCount = 0;
        ctx.depthFormat = rhi::Format::Undefined;
        ctx.samples = 1;
        if (p.type == RGPassType::Raster) {
            rhi::RenderingInfo ri;
            uint32_t width = UINT32_MAX, height = UINT32_MAX;
            const uint32_t passNumber = static_cast<uint32_t>(passIndex);
            auto attach = [&](const Attachment& a, bool isDepth, rhi::TextureView& view, rhi::LoadOp& load, rhi::StoreOp& store) {
                const Texture& t = textures_[a.texture.id];
                view = a.layer > 0 ? ctx.layerView(a.texture, a.layer) : ctx.view(a.texture);
                if (t.desc.layers > 1) view = ctx.layerView(a.texture, a.layer);
                load = a.load == RGLoad::Load ? rhi::LoadOp::Load : a.load == RGLoad::Clear ? rhi::LoadOp::Clear : rhi::LoadOp::DontCare;
                const bool usedLater = t.imported || t.lastUse > passNumber;
                store = (usedLater && (!isDepth || a.depthWrite)) ? rhi::StoreOp::Store : rhi::StoreOp::DontCare;
                if (isDepth && !a.depthWrite) store = rhi::StoreOp::None;
                width = std::min(width, t.desc.width);
                height = std::min(height, t.desc.height);
                ctx.samples = std::max(1u, t.desc.samples);
            };
            for (uint32_t c = 0; c < p.colorCount; ++c) {
                rhi::ColorTarget& target = ri.colors[c];
                if (p.colors[c].texture) {
                    attach(p.colors[c], false, target.view, target.load, target.store);
                    target.layout = rhi::Layout::ColorAttachment;
                    std::memcpy(target.clear, p.colors[c].clear.data(), sizeof(float) * 4);
                    ctx.colorFormats[c] = textures_[p.colors[c].texture.id].desc.format;
                } else {
                    target = {};
                    ctx.colorFormats[c] = rhi::Format::Undefined;
                }
                ri.colorFormats[c] = ctx.colorFormats[c];
            }
            if (p.hasDepth) {
                attach(p.depth, true, ri.depth.view, ri.depth.load, ri.depth.store);
                ri.depth.layout = p.depth.depthWrite ? rhi::Layout::DepthStencilAttachment : rhi::Layout::DepthStencilReadOnly;
                ri.depth.clearDepth = p.depth.clear[0];
                ri.depth.clearStencil = 0;
                ctx.depthFormat = textures_[p.depth.texture.id].desc.format;
                ri.depth.stencil = hasStencil(ctx.depthFormat);
                ri.hasDepth = true;
                ri.depthFormat = ctx.depthFormat;
            }
            if (width == UINT32_MAX) width = height = 1;
            ctx.extent = {width, height};
            ctx.colorCount = p.colorCount;
            ri.width = width;
            ri.height = height;
            ri.colorCount = p.colorCount;
            ri.samples = ctx.samples;
            out.beginRendering(ri);
            out.setViewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
            out.setScissor({0, 0, width, height});
            if (p.execute) p.execute(ctx);
            out.endRendering();
        } else if (p.execute) {
            p.execute(ctx);
        }

        if (timedPass) {
            out.writeTimestamp(rhi::stage::AllCommands, timestamps_, queryBase + static_cast<uint32_t>(slot.count) * 2 + 1);
            if (slot.count == slot.passes.size()) slot.passes.emplace_back();
            TimedPass& tp = slot.passes[slot.count++];
            tp.label = label_;
            tp.name = p.name;
            tp.execution = execution;
            tp.occurrence = occurrence;
            tp.depth = 0;
            tp.cost = false;
            // the path only for the profiler's GPU track and the costs (the timestamps come back a few frames later)
            if (profiling::gpuTimeline() || slot.costs) tp.groups = groupPathOf(p.group);
            else tp.groups.clear();
        }
        out.endLabel();
        if (timeLabels) {
            spliceTimedLabels(labelList_, cmd, slot, queryBase, groupPathOf(p.group), p.costPerLabel);
        }
        if (capture_) captureAfter(cmd, static_cast<uint32_t>(passIndex));
    }

    // the last groups' labels
    while (!openLabels_.empty()) {
        cmd.endLabel();
        openLabels_.pop_back();
    }

    // ---- imported textures to the state their owner asked for
    images.clear();
    for (Texture& t : textures_) {
        if (!t.imported || t.import.finalLayout == rhi::Layout::Undefined) continue;
        if (t.layout == t.import.finalLayout && !t.writeAccess) continue;
        rhi::TextureBarrier b;
        b.srcStages = t.writeStages | t.readStages;
        if (!b.srcStages) b.srcStages = rhi::stage::None;
        b.srcAccess = t.writeAccess;
        b.dstStages = t.import.finalStages;
        b.dstAccess = t.import.finalAccess;
        b.oldLayout = t.content ? t.layout : rhi::Layout::Undefined;
        b.newLayout = t.import.finalLayout;
        b.texture = t.import.image;
        b.aspect = aspectOf(t.desc.format);
        images.push_back(b);
        t.layout = t.import.finalLayout;
        t.writeStages = t.import.finalStages;
        t.writeAccess = 0;
        t.readStages = 0;
    }
    cmd.barrier(images);
    if (capture_) captureFinish();
}

// ---------------------------------------------------------------------------- frame capture

void RenderGraph::captureStart(const RGExecutionInfo& info) {
    CaptureGraph& g = capture_->graphs[captureGraph_];
    g.stats = stats_;
    const rhi::DebugRegistry& reg = device_->debug();
    // the textures and buffers of the graph (the capture's resource table, same order as info)
    g.resources.resize(info.resources.size());
    for (size_t i = 0; i < info.resources.size(); ++i) {
        const RGResourceInfo& r = info.resources[i];
        CaptureResource& c = g.resources[i];
        c.name = r.name;
        c.buffer = r.buffer;
        c.imported = r.imported;
        c.declared = true;
        c.size = r.size;
        c.texture = r.texture;
        c.bufferHandle = r.bufferHandle;
        c.serial = r.buffer ? reg.serial(r.bufferHandle) : reg.serial(r.texture);
        c.firstPass = r.firstPass;
        c.lastPass = r.lastPass;
        c.visualize = r.desc.visualize;
        if (!r.buffer) {
            if (auto t = reg.texture(r.texture)) c.desc = t->desc;
            else {
                c.desc.format = r.desc.format;
                c.desc.width = r.desc.width;
                c.desc.height = r.desc.height;
                c.desc.layers = r.desc.layers;
                c.desc.mips = r.desc.mips;
                c.desc.samples = r.desc.samples;
            }
            if (c.visualize == rhi::VisualizeHint::None) c.visualize = c.desc.visualize;
            c.desc.visualize = c.visualize;
        }
    }
    // what aliasing saves in a normal frame: the same label's last execution (pooled images shared)
    for (size_t e = lastCount_; e-- > 0;) {
        const RGExecutionInfo& prev = last_[e];
        if (prev.label != label_) continue;
        std::unordered_map<int, uint64_t> pooled;
        uint64_t all = 0;
        for (const RGResourceInfo& r : prev.resources) {
            if (r.imported || r.pooled < 0 || r.buffer) continue;
            all += r.size;
            pooled[r.pooled] = std::max(pooled[r.pooled], r.size);
            for (CaptureResource& c : g.resources)
                if (c.name == r.name && !c.imported) c.pooled = r.pooled;
        }
        uint64_t shared = 0;
        for (const auto& [_, bytes] : pooled) shared += bytes;
        g.aliasedBytes = all > shared ? all - shared : 0;
        break;
    }
    g.passes.resize(info.passes.size());
    g.groups = info.groups;
    // every pass's textures: the layout they have when it starts (replay sets them up the same way)
    std::vector<rhi::Layout> layouts(textures_.size(), rhi::Layout::Undefined);
    for (size_t i = 0; i < textures_.size(); ++i)
        if (textures_[i].imported) layouts[i] = textures_[i].import.layout;
    for (size_t i = 0; i < info.passes.size(); ++i) {
        const RGPassInfo& pi = info.passes[i];
        CapturePass& cp = g.passes[i];
        cp.name = pi.name;
        cp.type = pi.type;
        cp.culled = pi.culled;
        cp.group = pi.group;
        cp.occurrence = pi.occurrence;
        cp.gpuMs = pi.gpuMs;
        cp.barriers = pi.barriers;
        cp.uses = pi.uses;
        if (pi.culled) continue;
        for (const Access& a : passes_[i].accesses)
            if (!a.buffer && std::none_of(cp.layoutsBefore.begin(), cp.layoutsBefore.end(), [&](const auto& l) { return l.first == a.resource; }))
                cp.layoutsBefore.emplace_back(a.resource, layouts[a.resource]);
        for (const auto& [id, l] : passes_[i].endLayouts) layouts[id] = l;
    }
    passList_.setCapturing(true);
}

void RenderGraph::captureBefore(rhi::CommandList& cmd, uint32_t pass) {
    CaptureGraph& g = capture_->graphs[captureGraph_];
    CapturePass& cp = g.passes[pass];
    passList_.reset();
    // imported resources: their state at the start of the frame, before the first pass that uses them
    for (const Access& a : passes_[pass].accesses) {
        const uint32_t r = a.buffer ? static_cast<uint32_t>(textures_.size()) + a.resource : a.resource;
        CaptureResource& res = g.resources[r];
        if (!res.imported || !res.history.empty()) continue;
        uint32_t snap;
        if (a.buffer) {
            const Buffer& b = buffers_[a.resource];
            const uint64_t size = b.import.size == UINT64_MAX ? device_->bufferSize(b.import.buffer) - b.import.offset : b.import.size;
            snap = capture_->snapshotBuffer(cmd, r, b.import.buffer, b.import.offset, size);
        } else {
            const Texture& t = textures_[a.resource];
            snap = capture_->snapshotTexture(cmd, r, t.import.image, res.desc, t.import.layout, 0, UINT32_MAX, 0, UINT32_MAX);
        }
        res.history.emplace_back(UINT32_MAX, snap);
        cp.before.push_back(snap);
    }
}

void RenderGraph::captureAfter(rhi::CommandList& cmd, uint32_t pass) {
    CaptureGraph& g = capture_->graphs[captureGraph_];
    CapturePass& cp = g.passes[pass];
    const Pass& p = passes_[pass];
    const rhi::DebugRegistry& reg = device_->debug();
    // a resource found in the commands (owned outside the graph): added to the table
    auto external = [&](rhi::Texture t, rhi::Buffer b) -> uint32_t {
        uint32_t r = t ? capture_->findTexture(g, t) : capture_->findBuffer(g, b);
        if (r != UINT32_MAX) return r;
        CaptureResource c;
        c.declared = false;
        c.firstPass = c.lastPass = pass;
        if (t) {
            c.texture = t;
            if (auto info = reg.texture(t)) {
                c.serial = info->serial;
                c.name = info->name;
                c.desc = info->desc;
                c.visualize = info->desc.visualize;
            }
            c.size = uint64_t{c.desc.width} * c.desc.height * std::max(c.desc.layers, 1u) * rhi::bytesPerPixel(c.desc.format);
        } else {
            c.buffer = true;
            c.bufferHandle = b;
            if (auto info = reg.buffer(b)) {
                c.serial = info->serial;
                c.name = info->name;
                c.size = info->desc.size;
            }
        }
        if (c.name.empty()) c.name = t ? "(unnamed texture)" : "(unnamed buffer)";
        g.resources.push_back(std::move(c));
        return static_cast<uint32_t>(g.resources.size() - 1);
    };
    std::vector<uint32_t> written;
    auto wrote = [&](uint32_t r) {
        if (r == UINT32_MAX) return;
        g.resources[r].lastPass = std::max(g.resources[r].lastPass, pass);
        if (std::find(written.begin(), written.end(), r) == written.end()) written.push_back(r);
    };
    std::unordered_map<uint64_t, rhi::Layout> layouts;  // texture -> the layout the commands left it in
    rhi::RenderingInfo rendering;
    rhi::Pipeline pipelines[2] = {};
    rhi::ResourceSet sets[2][8] = {};
    // the subresource a view covers
    auto viewTexture = [&](rhi::TextureView v, uint32_t& mip, uint32_t& mipCount, uint32_t& layer, uint32_t& layerCount) -> rhi::Texture {
        const auto info = reg.view(v);
        if (!info) return {};
        mip = info->desc.baseMip;
        mipCount = info->desc.mipCount;
        layer = info->desc.baseLayer;
        layerCount = info->desc.layerCount;
        return info->texture;
    };
    // storage resources the bound pipeline's shaders write (reflection: not NonWritable)
    auto storageWrites = [&](rhi::BindPoint point) {
        const auto pipe = reg.pipeline(pipelines[point == rhi::BindPoint::Compute ? 1 : 0]);
        if (!pipe) return;
        for (const rhi::ShaderInfo* shader : {&pipe->vertexShader, &pipe->fragmentShader, &pipe->computeShader})
            for (const rhi::ReflectedBinding& b : shader->reflection.bindings) {
                if (b.readOnly || (b.kind != rhi::BindingKind::StorageBuffer && b.kind != rhi::BindingKind::StorageTexture) || b.set >= 8) continue;
                const rhi::ResourceSet set = sets[point == rhi::BindPoint::Compute ? 1 : 0][b.set];
                const auto info = reg.set(set);
                if (!info) continue;
                for (const rhi::ResourceWrite& w : info->writes) {
                    if (w.binding != b.binding) continue;
                    if (w.buffer) wrote(external({}, w.buffer));
                    if (w.view) {
                        uint32_t m, mc, l, lc;
                        if (const rhi::Texture t = viewTexture(w.view, m, mc, l, lc)) {
                            wrote(external(t, {}));
                            layouts[t.value] = w.layout;
                        }
                    }
                }
            }
    };
    // walk the pass's commands into the frame's list, with snapshots after its render passes
    rhi::CommandList::Reader reader(passList_);
    rhi::cmd::Op op;
    const uint8_t* d = nullptr;
    while (reader.next(op, d)) {
        cmd.appendCommand(d);
        using rhi::cmd::Op;
        switch (op) {
            case Op::Barrier: {
                const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                for (uint32_t k = 0; k < c.textures; ++k) {
                    const auto b = rhi::readCmd<rhi::TextureBarrier>(d + sizeof(rhi::cmd::BarrierCmd) + k * sizeof(rhi::TextureBarrier));
                    layouts[b.texture.value] = b.newLayout;
                }
                break;
            }
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
                pipelines[c.point == rhi::BindPoint::Compute ? 1 : 0] = c.pipeline;
                break;
            }
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                for (uint32_t k = 0; k < c.setCount && c.firstSet + k < 8; ++k)
                    sets[c.point == rhi::BindPoint::Compute ? 1 : 0][c.firstSet + k] =
                        rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                break;
            }
            case Op::Draw:
            case Op::DrawIndexed:
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect:
            case Op::DrawIndexedIndirectCount: storageWrites(rhi::BindPoint::Graphics); break;
            case Op::Dispatch:
            case Op::DispatchIndirect: storageWrites(rhi::BindPoint::Compute); break;
            case Op::BeginRendering: {
                rendering = rhi::readCmd<rhi::RenderingInfo>(d);
                cp.renderPasses.emplace_back();
                auto attachment = [&](rhi::TextureView v, rhi::Layout layout) {
                    uint32_t m, mc, l, lc;
                    if (const rhi::Texture t = viewTexture(v, m, mc, l, lc)) {
                        wrote(external(t, {}));
                        layouts[t.value] = layout;
                    }
                };
                for (uint32_t k = 0; k < rendering.colorCount; ++k) attachment(rendering.colors[k].view, rendering.colors[k].layout);
                if (rendering.hasDepth) attachment(rendering.depth.view, rendering.depth.layout);
                break;
            }
            case Op::EndRendering: {
                // a render pass inside a pass of its own (cascades, atlas tiles): its targets now
                if (p.type == RGPassType::Raster || cp.renderPasses.empty()) break;
                auto snapshot = [&](rhi::TextureView v, rhi::Layout layout) {
                    uint32_t m, mc, l, lc;
                    const rhi::Texture t = viewTexture(v, m, mc, l, lc);
                    if (!t) return;
                    const uint32_t r = external(t, {});
                    const uint32_t snap = capture_->snapshotTexture(cmd, r, t, g.resources[r].desc, layout, m, 1, l, lc);
                    cp.renderPasses.back().snapshots.push_back(snap);
                };
                for (uint32_t k = 0; k < rendering.colorCount; ++k) snapshot(rendering.colors[k].view, rendering.colors[k].layout);
                if (rendering.hasDepth) snapshot(rendering.depth.view, rendering.depth.layout);
                break;
            }
            case Op::CopyBuffer: wrote(external({}, rhi::readCmd<rhi::cmd::CopyBuffer>(d).dst)); break;
            case Op::CopyBufferToTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                wrote(external(c.texture, {}));
                layouts[c.texture.value] = c.layout;
                break;
            }
            case Op::CopyTextureToBuffer: wrote(external({}, rhi::readCmd<rhi::cmd::CopyBufferTexture>(d).buffer)); break;
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
                wrote(external(c.dst, {}));
                layouts[c.dst.value] = c.dstLayout;
                break;
            }
            case Op::FillBuffer: wrote(external({}, rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer)); break;
            case Op::UpdateBuffer: wrote(external({}, rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer)); break;
            case Op::ClearColor: {
                const auto c = rhi::readCmd<rhi::cmd::ClearColor>(d);
                wrote(external(c.texture, {}));
                layouts[c.texture.value] = c.layout;
                break;
            }
            case Op::ClearDepth: {
                const auto c = rhi::readCmd<rhi::cmd::ClearDepth>(d);
                wrote(external(c.texture, {}));
                layouts[c.texture.value] = c.layout;
                break;
            }
            default: break;
        }
    }
    // the declared writes
    for (const Access& a : p.accesses)
        if (a.write) wrote(a.buffer ? static_cast<uint32_t>(textures_.size()) + a.resource : a.resource);
    // every written resource right after the pass
    for (uint32_t r : written) {
        CaptureResource& res = g.resources[r];
        uint32_t snap = UINT32_MAX;
        if (res.buffer) {
            uint64_t offset = 0, size = res.size;
            if (r >= textures_.size() && r < textures_.size() + buffers_.size()) {
                const Buffer& b = buffers_[r - textures_.size()];
                if (b.imported) {
                    offset = b.import.offset;
                    size = b.import.size == UINT64_MAX ? device_->bufferSize(b.import.buffer) - offset : b.import.size;
                }
            }
            snap = capture_->snapshotBuffer(cmd, r, res.bufferHandle, offset, size);
        } else {
            rhi::Layout layout = rhi::Layout::Undefined;
            if (r < textures_.size()) {
                for (const auto& [id, l] : p.endLayouts)
                    if (id == r) layout = l;
            }
            if (layout == rhi::Layout::Undefined)
                if (auto it = layouts.find(res.texture.value); it != layouts.end()) layout = it->second;
            snap = capture_->snapshotTexture(cmd, r, res.texture, res.desc, layout, 0, UINT32_MAX, 0, UINT32_MAX);
            if (layout == rhi::Layout::Undefined && snap < capture_->snapshots.size()) capture_->snapshots[snap].skipped = "its layout after the pass is not known";
        }
        res.history.emplace_back(pass, snap);
        cp.after.push_back(snap);
    }
    cp.written = std::move(written);
    const std::span<const uint8_t> bytes = passList_.data();
    cp.commands.assign(bytes.begin(), bytes.end());
    passList_.reset();
}

void RenderGraph::captureFinish() {
    // the images made for this frame go to the capture (its snapshots and replay use them)
    for (PooledImage& pi : pool_)
        if (pi.captureOwned && pi.image) {
            capture_->own(pi.image, pi.view, pi.layerViews);
            pi = {};
        }
    for (PooledBuffer& pb : bufferPool_)
        if (pb.captureOwned && pb.buffer) {
            capture_->own(pb.buffer);
            pb = {};
        }
    capture_->finishGraph(capture_->graphs[captureGraph_]);
    passList_.setCapturing(false);
    passList_.reset();
    capture_ = nullptr;
}

}  // namespace me::render
