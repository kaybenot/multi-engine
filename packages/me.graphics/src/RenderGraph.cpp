#include "me/render/RenderGraph.h"

#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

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

const RGTextureDesc& RGBuilder::desc(RGTexture t) const { return graph_.textures_[t.id].desc; }

// ============================================================================ RenderGraph

RenderGraph::RenderGraph() = default;
RenderGraph::~RenderGraph() { shutdown(); }

void RenderGraph::init(rhi::Device& device) {
    device_ = &device;
    timestampPeriodNs_ = device.caps().timestampPeriodNs;
    if (device.caps().timestamps) timestamps_ = device.createTimestampPool(kMaxTimedPasses * 2 * rhi::Device::kFramesInFlight);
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
    // Several graphs may run in one frame (scene view + previews): the first one is measured.
    const uint64_t frameNumber = device_ ? device_->frameNumber() + 1 : 0;  // +1: 0 means "never"
    timing_ = timestamps_ && timedFrame_[frameIndex] != frameNumber;
    if (timing_) {
        readTimings();
        timedFrame_[frameIndex] = frameNumber;
    }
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
    passes_.push_back(std::move(p));
    const uint32_t index = static_cast<uint32_t>(passes_.size() - 1);
    RGBuilder builder(*this, index);
    RGExecute exec = setup ? setup(builder) : RGExecute{};
    passes_[index].execute = std::move(exec);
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
    for (size_t i = 0; i < pool_.size(); ++i) {
        PooledImage& p = pool_[i];
        if (!p.busy && p.image && p.desc == t.desc && (p.usage & t.usage) == t.usage) {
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
    td.usage = t.usage;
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
    p.bytes = uint64_t{t.desc.width} * t.desc.height * t.desc.layers * bytesPerPixel(t.desc.format);
    p.busy = true;
    p.lastFrame = frame_;
    for (size_t i = 0; i < pool_.size(); ++i)
        if (!pool_[i].image) {
            pool_[i] = std::move(p);
            return static_cast<int>(i);
        }
    pool_.push_back(std::move(p));
    return static_cast<int>(pool_.size() - 1);
}

int RenderGraph::acquireBuffer(const Buffer& b) {
    for (size_t i = 0; i < bufferPool_.size(); ++i) {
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
                                      rhi::Memory::GpuOnly});
    if (!p.buffer) {
        logError("render graph: cannot create buffer '{}' ({} bytes)", b.name, b.size);
        return -1;
    }
    p.busy = true;
    p.lastFrame = frame_;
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
                t.usage |= usageState(a.usage, a.write).imageUsage;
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

void RenderGraph::readTimings() {
    if (!timestamps_ || !device_) return;
    std::vector<std::string>& names = timedNames_[frameIndex_];
    lastTimes_.clear();
    if (!names.empty()) {
        const uint32_t base = frameIndex_ * kMaxTimedPasses * 2;
        std::vector<uint64_t> t(names.size() * 2, 0);
        if (device_->timestamps(timestamps_, base, static_cast<uint32_t>(t.size()), t.data())) {
            for (size_t i = 0; i < names.size(); ++i)
                if (t[i * 2 + 1] >= t[i * 2])
                    lastTimes_.emplace_back(names[i], static_cast<float>(static_cast<double>(t[i * 2 + 1] - t[i * 2]) * timestampPeriodNs_ / 1e6));
        }
    }
    names.clear();
}

void RenderGraph::execute(rhi::CommandList& cmd) {
    ME_PROFILE_SCOPE("Render graph: execute");
    if (!compiled_) compile();
    info_.clear();
    info_.reserve(passes_.size());
    std::vector<std::string>& timed = timedNames_[frameIndex_];
    const uint32_t queryBase = frameIndex_ * kMaxTimedPasses * 2;
    if (timing_) {
        timed.clear();
        cmd.resetQueries(timestamps_, queryBase, kMaxTimedPasses * 2);
    }

    RGContext ctx(cmd);
    ctx.frameIndex = frameIndex_;
    ctx.graph = this;
    std::vector<rhi::TextureBarrier>& images = images_;
    std::vector<rhi::BufferBarrier>& buffers = buffersScratch_;

    for (Pass& p : passes_) {
        RGPassInfo info;
        info.name = p.name;
        info.type = p.type;
        info.culled = p.culled;
        for (const Access& a : p.accesses) {
            const std::string& n = a.buffer ? buffers_[a.resource].name : textures_[a.resource].name;
            std::vector<std::string>& list = a.write ? info.writes : info.reads;
            if (std::find(list.begin(), list.end(), n) == list.end()) list.push_back(n);
        }
        for (const auto& [name, ms] : lastTimes_)
            if (name == p.name) info.gpuMs = ms;
        info_.push_back(std::move(info));
        if (p.culled) continue;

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
        cmd.barrier(images, buffers);

        const bool timedPass = timing_ && timed.size() < kMaxTimedPasses;
        if (timedPass) cmd.writeTimestamp(rhi::stage::TopOfPipe, timestamps_, queryBase + static_cast<uint32_t>(timed.size()) * 2);

        ctx.extent = {0, 0};
        ctx.colorCount = 0;
        ctx.depthFormat = rhi::Format::Undefined;
        ctx.samples = 1;
        if (p.type == RGPassType::Raster) {
            rhi::RenderingInfo ri;
            uint32_t width = UINT32_MAX, height = UINT32_MAX;
            const uint32_t passIndex = static_cast<uint32_t>(&p - passes_.data());
            auto attach = [&](const Attachment& a, bool isDepth, rhi::TextureView& view, rhi::LoadOp& load, rhi::StoreOp& store) {
                const Texture& t = textures_[a.texture.id];
                view = a.layer > 0 ? ctx.layerView(a.texture, a.layer) : ctx.view(a.texture);
                if (t.desc.layers > 1) view = ctx.layerView(a.texture, a.layer);
                load = a.load == RGLoad::Load ? rhi::LoadOp::Load : a.load == RGLoad::Clear ? rhi::LoadOp::Clear : rhi::LoadOp::DontCare;
                const bool usedLater = t.imported || t.lastUse > passIndex;
                store = (usedLater && (!isDepth || a.depthWrite)) ? rhi::StoreOp::Store : rhi::StoreOp::DontCare;
                if (isDepth && !a.depthWrite) store = rhi::StoreOp::None;
                width = std::min(width, t.desc.width);
                height = std::min(height, t.desc.height);
                ctx.samples = std::max(1u, t.desc.samples);
            };
            for (uint32_t c = 0; c < p.colorCount; ++c) {
                rhi::ColorTarget& out = ri.colors[c];
                if (p.colors[c].texture) {
                    attach(p.colors[c], false, out.view, out.load, out.store);
                    out.layout = rhi::Layout::ColorAttachment;
                    std::memcpy(out.clear, p.colors[c].clear.data(), sizeof(float) * 4);
                    ctx.colorFormats[c] = textures_[p.colors[c].texture.id].desc.format;
                } else {
                    out = {};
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
            cmd.beginRendering(ri);
            cmd.setViewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
            cmd.setScissor({0, 0, width, height});
            if (p.execute) p.execute(ctx);
            cmd.endRendering();
        } else if (p.execute) {
            p.execute(ctx);
        }

        if (timedPass) {
            cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, queryBase + static_cast<uint32_t>(timed.size()) * 2 + 1);
            timed.push_back(p.name);
        }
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
}

}  // namespace me::render
