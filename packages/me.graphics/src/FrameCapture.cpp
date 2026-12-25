// Frame captures (me/render/FrameCapture.h): the hub that hands a requested capture to the render
// graphs of the next frame, snapshots (GPU copies of resources between the steps of a frame), the
// event model of a pass's commands and the GPU state at any event, worked out from the commands.
#include "me/render/FrameCapture.h"

#include <algorithm>
#include <cstring>
#include <format>

#include "me/core/Log.h"

namespace me::render {

namespace {

// Walks the commands of a captured pass: (op, data, offset of the data in the bytes).
template <class F>
void forEachCommand(std::span<const uint8_t> bytes, F&& f) {
    size_t pos = 0;
    while (pos + sizeof(rhi::cmd::Header) <= bytes.size()) {
        rhi::cmd::Header h;
        std::memcpy(&h, bytes.data() + pos, sizeof h);
        if (h.bytes < sizeof h || pos + h.bytes > bytes.size()) break;
        f(h.op, bytes.data() + pos + sizeof h, static_cast<uint32_t>(pos + sizeof h));
        pos += h.bytes;
    }
}

CaptureEventKind kindOf(rhi::cmd::Op op) {
    using rhi::cmd::Op;
    switch (op) {
        case Op::Draw:
        case Op::DrawIndexed:
        case Op::DrawIndirect:
        case Op::DrawIndexedIndirect:
        case Op::DrawIndexedIndirectCount: return CaptureEventKind::Draw;
        case Op::Dispatch:
        case Op::DispatchIndirect: return CaptureEventKind::Dispatch;
        case Op::CopyBuffer:
        case Op::CopyBufferToTexture:
        case Op::CopyTextureToBuffer:
        case Op::CopyTexture:
        case Op::FillBuffer:
        case Op::BuildBottomLevel:
        case Op::BuildTopLevel:
        case Op::UpdateBuffer: return CaptureEventKind::Copy;
        case Op::ClearColor:
        case Op::ClearDepth:
        case Op::ClearAttachments: return CaptureEventKind::Clear;
        case Op::Barrier: return CaptureEventKind::Barrier;
        case Op::BeginRendering:
        case Op::EndRendering: return CaptureEventKind::RenderPass;
        case Op::BeginLabel:
        case Op::EndLabel: return CaptureEventKind::Label;
        case Op::Marker: return CaptureEventKind::Marker;
        case Op::ObjectTag: return CaptureEventKind::Tag;
        case Op::ResetQueries:
        case Op::WriteTimestamp: return CaptureEventKind::Timing;
        case Op::Native: return CaptureEventKind::Native;
        default: return CaptureEventKind::State;
    }
}

uint32_t mipSize(uint32_t size, uint32_t mip) { return std::max(1u, size >> mip); }

}  // namespace

const char* captureEventKindName(CaptureEventKind kind) {
    switch (kind) {
        case CaptureEventKind::Draw: return "Draw";
        case CaptureEventKind::Dispatch: return "Dispatch";
        case CaptureEventKind::Copy: return "Copy";
        case CaptureEventKind::Clear: return "Clear";
        case CaptureEventKind::Barrier: return "Barrier";
        case CaptureEventKind::RenderPass: return "Render pass";
        case CaptureEventKind::Label: return "Label";
        case CaptureEventKind::Marker: return "Marker";
        case CaptureEventKind::Tag: return "Object";
        case CaptureEventKind::State: return "State";
        case CaptureEventKind::Timing: return "Timing";
        case CaptureEventKind::Native: return "Native commands (Vulkan)";
    }
    return "?";
}

// ============================================================================== hub

FrameCaptureHub& frameCaptureHub() {
    static FrameCaptureHub* hub = new FrameCaptureHub();  // never destroyed: graphs may ask it during shutdown
    return *hub;
}

void FrameCaptureHub::request(std::shared_ptr<FrameCapture> capture) {
    if (!capture) return;
    std::lock_guard lock(mutex_);
    if (capture_ && capture_ != capture) {
        capture_->device().debug().setTrackFrameSets(false);
        if (capture_->status_ == FrameCapture::Status::Recording) capture_->finish();
    }
    capture_ = std::move(capture);
    // a whole frame: the first one that starts after this call
    capture_->frameNumber = capture_->device().frameNumber() + 1;
    capture_->status_ = FrameCapture::Status::Waiting;
    capture_->device().debug().setTrackFrameSets(true);  // per-frame resource sets: their contents are kept
    active_ = true;
}

void FrameCaptureHub::cancel(const std::shared_ptr<FrameCapture>& capture) {
    std::lock_guard lock(mutex_);
    if (!capture_ || capture_ != capture) return;
    capture_->device().debug().setTrackFrameSets(false);
    capture_.reset();
    active_ = false;
}

FrameCapture* FrameCaptureHub::graphBegins(rhi::Device& device, uint64_t frame) {
    if (!active_.load(std::memory_order_relaxed)) return nullptr;
    std::lock_guard lock(mutex_);
    if (!capture_ || &capture_->device() != &device) return nullptr;
    FrameCapture& c = *capture_;
    if (frame < c.frameNumber) return nullptr;
    if (frame == c.frameNumber) {
        if (c.status_ == FrameCapture::Status::Waiting) {
            c.status_ = FrameCapture::Status::Recording;
            const rhi::Caps& caps = device.caps();
            c.backend = rhi::backendName(caps.backend);
            c.tier = rhi::tierName(caps.tier);
            c.adapter = caps.adapterName;
        }
        return &c;
    }
    // a later frame: the captured one is over
    device.debug().setTrackFrameSets(false);
    if (c.status_ == FrameCapture::Status::Recording) c.finish();
    else c.status_ = FrameCapture::Status::Complete;  // nothing matched the filter in that frame
    capture_.reset();
    active_ = false;
    return nullptr;
}

void FrameCaptureHub::update(rhi::Device& device, uint64_t frame) {
    if (!active_.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(mutex_);
    if (!capture_ || &capture_->device() != &device || frame <= capture_->frameNumber) return;
    device.debug().setTrackFrameSets(false);
    if (capture_->status_ == FrameCapture::Status::Recording) capture_->finish();
    else capture_->status_ = FrameCapture::Status::Complete;
    capture_.reset();
    active_ = false;
}

// ============================================================================== capture

FrameCapture::FrameCapture(rhi::Device& device, const Settings& settings) : device_(device), settings_(settings) {}

FrameCapture::~FrameCapture() {
    onRelease = nullptr;  // whoever listened may be gone already
    releaseReplay(0);
    releaseReplay(1);
    for (CaptureSnapshot& s : snapshots) {
        if (s.view) device_.destroyView(s.view);
        if (s.texture) device_.destroyTexture(s.texture);
        if (s.buffer) device_.destroyBuffer(s.buffer);
    }
    for (rhi::TextureView v : ownedViews_) device_.destroyView(v);
    for (rhi::Texture t : ownedTextures_) device_.destroyTexture(t);
    for (rhi::Buffer b : ownedBuffers_) device_.destroyBuffer(b);
}

int FrameCapture::beginGraph(const std::string& label) {
    if (!settings_.filter.empty() && settings_.filter != label) return -1;
    graphs.emplace_back();
    graphs.back().label = label;
    return static_cast<int>(graphs.size() - 1);
}

void FrameCapture::own(rhi::Texture texture, rhi::TextureView view, std::span<const rhi::TextureView> layerViews) {
    if (texture) ownedTextures_.push_back(texture);
    if (view) ownedViews_.push_back(view);
    for (rhi::TextureView v : layerViews) ownedViews_.push_back(v);
}

void FrameCapture::own(rhi::Buffer buffer) {
    if (buffer) ownedBuffers_.push_back(buffer);
}

uint32_t FrameCapture::snapshotTexture(rhi::CommandList& cmd, uint32_t resource, rhi::Texture texture, const rhi::TextureDesc& desc,
                                       rhi::Layout layout, uint32_t mip, uint32_t mipCount, uint32_t layer, uint32_t layerCount) {
    CaptureSnapshot s;
    s.resource = resource;
    const uint32_t mips = std::max(desc.mips, 1u);
    const uint32_t layers = desc.type == rhi::TextureType::Tex3D ? 1u : std::max(desc.layers, 1u);
    s.mip = std::min(mip, mips - 1);
    s.mipCount = std::clamp(mipCount, 1u, mips - s.mip);
    s.layer = std::min(layer, layers - 1);
    s.layerCount = std::clamp(layerCount, 1u, layers - s.layer);
    s.width = mipSize(desc.width, s.mip);
    s.height = mipSize(desc.height, s.mip);
    s.depth = desc.type == rhi::TextureType::Tex3D ? mipSize(desc.depth, s.mip) : 1u;
    const uint32_t samples = std::max(desc.samples, 1u);
    for (uint32_t m = 0; m < s.mipCount; ++m)
        s.bytes += rhi::levelBytes(desc.format, mipSize(s.width, m), mipSize(s.height, m)) * mipSize(s.depth, m) * s.layerCount * samples;
    const uint32_t index = static_cast<uint32_t>(snapshots.size());
    const rhi::Caps& caps = device_.caps();
    if (layout == rhi::Layout::Undefined) s.skipped = "no content yet";
    else if (!(desc.usage & rhi::texture_usage::TransferSrc))
        s.skipped = "cannot be copied (created without TransferSrc; devices made with frame capture on add it to every texture)";
    else if (caps.backend == rhi::Backend::WebGPU && samples > 1) s.skipped = "WebGPU cannot copy multisampled textures";
    else if (caps.backend == rhi::Backend::WebGPU && (desc.format == rhi::Format::X8D24Unorm || desc.format == rhi::Format::D24UnormS8Uint))
        s.skipped = "WebGPU cannot copy 24-bit depth";
    else if (caps.compressedSizesInBlocks && rhi::isCompressed(desc.format) && (s.width % 4 || s.height % 4))
        s.skipped = "WebGPU has no compressed textures of this size";
    else if (snapshotBytes + s.bytes > settings_.memoryLimit) {
        s.skipped = "capture memory limit reached";
        if (!memoryWarned_) warnings.push_back(std::format("the capture memory limit ({} MB) was reached: later snapshots were skipped",
                                                           settings_.memoryLimit >> 20));
        memoryWarned_ = true;
    }
    if (!s.skipped.empty()) {
        snapshots.push_back(std::move(s));
        return index;
    }
    rhi::TextureDesc td;
    td.type = desc.type == rhi::TextureType::Tex3D ? rhi::TextureType::Tex3D
              : (desc.type == rhi::TextureType::Cube && s.layerCount == 6) ? rhi::TextureType::Cube
                                                                            : rhi::TextureType::Tex2D;
    td.format = desc.format;
    td.width = s.width;
    td.height = s.height;
    td.depth = s.depth;
    td.layers = s.layerCount;
    td.mips = s.mipCount;
    td.samples = samples;
    td.usage = rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc | rhi::texture_usage::Sampled;
    const std::string name = "Snapshot: " + textureName(texture);
    td.name = name.c_str();
    td.visualize = desc.visualize;
    s.texture = device_.createTexture(td);
    if (!s.texture) {
        s.skipped = "out of GPU memory";
        snapshots.push_back(std::move(s));
        return index;
    }
    rhi::ViewDesc vd;
    vd.type = td.type == rhi::TextureType::Tex3D  ? rhi::ViewType::Tex3D
              : td.type == rhi::TextureType::Cube ? rhi::ViewType::Cube
              : td.layers > 1                     ? rhi::ViewType::Tex2DArray
                                                  : rhi::ViewType::Tex2D;
    vd.aspect = rhi::isDepthFormat(desc.format) ? rhi::aspect::Depth : rhi::aspect::Color;
    s.view = device_.createView(s.texture, vd);
    snapshotBytes += s.bytes;

    const rhi::Aspect aspect = rhi::aspectOf(desc.format);
    rhi::TextureBarrier toSrc;
    toSrc.texture = texture;
    toSrc.aspect = aspect;
    toSrc.oldLayout = layout;
    toSrc.newLayout = rhi::Layout::TransferSrc;
    toSrc.srcStages = rhi::stage::AllCommands;
    toSrc.srcAccess = rhi::access::MemoryWrite;
    toSrc.dstStages = rhi::stage::Copy;
    toSrc.dstAccess = rhi::access::TransferRead;
    toSrc.baseMip = s.mip;
    toSrc.mipCount = s.mipCount;
    toSrc.baseLayer = s.layer;
    toSrc.layerCount = s.layerCount;
    rhi::TextureBarrier toDst;
    toDst.texture = s.texture;
    toDst.aspect = aspect;
    toDst.oldLayout = rhi::Layout::Undefined;
    toDst.newLayout = rhi::Layout::TransferDst;
    toDst.srcStages = rhi::stage::None;
    toDst.dstStages = rhi::stage::Copy;
    toDst.dstAccess = rhi::access::TransferWrite;
    const rhi::TextureBarrier before[2] = {toSrc, toDst};
    cmd.barrier(before);
    std::vector<rhi::TextureCopy> regions;
    for (uint32_t m = 0; m < s.mipCount; ++m) {
        rhi::TextureCopy c;
        c.src.aspect = c.dst.aspect = aspect;
        c.src.mip = s.mip + m;
        c.dst.mip = m;
        c.src.baseLayer = s.layer;
        c.dst.baseLayer = 0;
        c.src.layerCount = c.dst.layerCount = s.layerCount;
        c.src.width = c.dst.width = mipSize(s.width, m);
        c.src.height = c.dst.height = mipSize(s.height, m);
        c.src.depth = c.dst.depth = mipSize(s.depth, m);
        regions.push_back(c);
    }
    cmd.copyTexture(texture, rhi::Layout::TransferSrc, s.texture, rhi::Layout::TransferDst, regions);
    rhi::TextureBarrier back = toSrc;
    std::swap(back.oldLayout, back.newLayout);
    back.srcStages = rhi::stage::Copy;
    back.srcAccess = 0;
    back.dstStages = rhi::stage::AllCommands;
    back.dstAccess = rhi::access::MemoryRead | rhi::access::MemoryWrite;
    rhi::TextureBarrier readable = toDst;
    readable.oldLayout = rhi::Layout::TransferDst;
    readable.newLayout = rhi::Layout::ShaderReadOnly;
    readable.srcStages = rhi::stage::Copy;
    readable.srcAccess = rhi::access::TransferWrite;
    readable.dstStages = rhi::stage::AllCommands;
    readable.dstAccess = rhi::access::ShaderSampledRead | rhi::access::TransferRead;
    const rhi::TextureBarrier after[2] = {back, readable};
    cmd.barrier(after);
    snapshots.push_back(std::move(s));
    return index;
}

uint32_t FrameCapture::snapshotBuffer(rhi::CommandList& cmd, uint32_t resource, rhi::Buffer buffer, uint64_t offset, uint64_t size) {
    CaptureSnapshot s;
    s.resource = resource;
    s.bytes = size;
    s.offset = offset;
    const uint32_t index = static_cast<uint32_t>(snapshots.size());
    const auto info = device_.debug().buffer(buffer);
    if (!buffer || !size) s.skipped = "empty";
    else if (info && info->desc.memory != rhi::Memory::Readback && !(info->desc.usage & rhi::buffer_usage::TransferSrc))
        s.skipped = "cannot be copied (created without TransferSrc; devices made with frame capture on add it to every buffer)";
    else if (info && info->desc.memory == rhi::Memory::Readback) s.skipped = "read back by the CPU (not copied)";
    else if (size > settings_.bufferLimit) s.skipped = std::format("larger than the buffer limit ({} MB)", settings_.bufferLimit >> 20);
    else if (snapshotBytes + size > settings_.memoryLimit) {
        s.skipped = "capture memory limit reached";
        if (!memoryWarned_) warnings.push_back(std::format("the capture memory limit ({} MB) was reached: later snapshots were skipped",
                                                           settings_.memoryLimit >> 20));
        memoryWarned_ = true;
    }
    if (s.skipped.empty()) {
        const std::string name = "Snapshot: " + bufferName(buffer);
        s.buffer = device_.createBuffer({size, rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc | rhi::buffer_usage::Storage,
                                         rhi::Memory::GpuOnly, name.c_str()});
        if (!s.buffer) s.skipped = "out of GPU memory";
    }
    if (!s.skipped.empty()) {
        snapshots.push_back(std::move(s));
        return index;
    }
    snapshotBytes += size;
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead});
    cmd.copyBuffer(buffer, s.buffer, rhi::BufferCopy{offset, 0, size});
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::MemoryRead});
    snapshots.push_back(std::move(s));
    return index;
}

bool FrameCapture::textureAlive(rhi::Texture t) const {
    if (!t) return false;
    auto it = textures.find(t.value);
    return device_.debug().alive(rhi::ObjectType::Texture, t.value, it != textures.end() ? it->second.serial : 0);
}

bool FrameCapture::bufferAlive(rhi::Buffer b) const {
    if (!b) return false;
    auto it = buffers.find(b.value);
    return device_.debug().alive(rhi::ObjectType::Buffer, b.value, it != buffers.end() ? it->second.serial : 0);
}

std::string FrameCapture::textureName(rhi::Texture t) const {
    if (auto it = textures.find(t.value); it != textures.end()) return it->second.name;
    return device_.debug().name(t);
}

std::string FrameCapture::bufferName(rhi::Buffer b) const {
    if (auto it = buffers.find(b.value); it != buffers.end()) return it->second.name;
    return device_.debug().name(b);
}

// ---- events

void FrameCapture::buildEvents(CapturePass& pass) {
    // snapshots of the render passes were taken while recording (in order): keep them
    std::vector<std::vector<uint32_t>> kept;
    for (CaptureRenderPass& rp : pass.renderPasses) kept.push_back(std::move(rp.snapshots));
    pass.events.clear();
    pass.renderPasses.clear();
    std::vector<uint32_t> open;  // labels and render passes
    uint32_t renderPass = UINT32_MAX;
    uint32_t tag = UINT32_MAX;
    forEachCommand(pass.commands, [&](rhi::cmd::Op op, const uint8_t* data, uint32_t offset) {
        (void)data;
        CaptureEvent e;
        e.offset = offset;
        e.op = op;
        e.kind = kindOf(op);
        e.parent = open.empty() ? UINT32_MAX : open.back();
        e.renderPass = renderPass;
        const uint32_t index = static_cast<uint32_t>(pass.events.size());
        using rhi::cmd::Op;
        switch (op) {
            case Op::BeginLabel: open.push_back(index); break;
            case Op::EndLabel:
            case Op::EndRendering:
                if (!open.empty()) {
                    pass.events[open.back()].end = index;
                    open.pop_back();
                }
                if (op == Op::EndRendering && renderPass != UINT32_MAX) {
                    pass.renderPasses[renderPass].end = index;
                    renderPass = UINT32_MAX;
                }
                break;
            case Op::BeginRendering:
                open.push_back(index);
                renderPass = static_cast<uint32_t>(pass.renderPasses.size());
                pass.renderPasses.push_back({index, index, {}, {}});
                e.renderPass = renderPass;
                break;
            case Op::ObjectTag: tag = index; break;
            default:
                if (e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch) {
                    e.tag = tag;
                    tag = UINT32_MAX;
                }
                break;
        }
        pass.events.push_back(e);
    });
    for (size_t i = 0; i < pass.renderPasses.size() && i < kept.size(); ++i) pass.renderPasses[i].snapshots = std::move(kept[i]);
}

CaptureState FrameCapture::stateAt(const CapturePass& pass, uint32_t event) const { return stateAt(pass, event, CaptureState{}, UINT32_MAX); }

CaptureState FrameCapture::stateAt(const CapturePass& pass, uint32_t event, const CaptureState& state, uint32_t from) const {
    CaptureState s = state;
    const uint32_t last = std::min<uint32_t>(event, pass.events.empty() ? 0 : static_cast<uint32_t>(pass.events.size() - 1));
    uint32_t first = 0;
    if (from != UINT32_MAX && from < pass.events.size()) {
        first = from + 1;
        // the state at an EndRendering still shows its targets; past it they are gone
        if (from < last && pass.events[from].op == rhi::cmd::Op::EndRendering) s.inRenderPass = false;
    }
    for (uint32_t i = first; i <= last && i < pass.events.size(); ++i) {
        const CaptureEvent& e = pass.events[i];
        const uint8_t* d = commandData(pass, e);
        using rhi::cmd::Op;
        switch (e.op) {
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
                (c.point == rhi::BindPoint::Compute ? s.computePipeline : s.graphicsPipeline) = c.pipeline;
                break;
            }
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                CaptureState::BoundSet* bound = c.point == rhi::BindPoint::Compute ? s.computeSets : s.graphicsSets;
                const uint8_t* p = d + sizeof(rhi::cmd::BindSets);
                const uint8_t* offsets = p + c.setCount * sizeof(rhi::ResourceSet);
                // dynamic offsets are consumed in binding order of the sets' dynamic bindings
                uint32_t next = 0;
                for (uint32_t k = 0; k < c.setCount && c.firstSet + k < 8; ++k) {
                    CaptureState::BoundSet& b = bound[c.firstSet + k];
                    b.set = rhi::readCmd<rhi::ResourceSet>(p + k * sizeof(rhi::ResourceSet));
                    b.layout = c.layout;
                    b.offsets.clear();
                    uint32_t dynamic = 0;
                    // how many dynamic offsets this set takes: its layout's dynamic bindings
                    if (auto si = sets.find(b.set.value); si != sets.end())
                        if (auto li = setLayouts.find(si->second.layout.value); li != setLayouts.end())
                            for (const rhi::ResourceBinding& rb : li->second.bindings)
                                if (rb.type == rhi::ResourceType::UniformBufferDynamic || rb.type == rhi::ResourceType::StorageBufferDynamic) dynamic += rb.count;
                    if (k + 1 == c.setCount) dynamic = c.offsetCount - std::min(next, c.offsetCount);  // the rest
                    for (uint32_t o = 0; o < dynamic && next < c.offsetCount; ++o, ++next)
                        b.offsets.push_back(rhi::readCmd<uint32_t>(offsets + next * 4));
                }
                break;
            }
            case Op::PushConstants: {
                const auto c = rhi::readCmd<rhi::cmd::PushConstants>(d);
                if (s.pushConstants.size() < c.offset + c.size) s.pushConstants.resize(c.offset + c.size);
                std::memcpy(s.pushConstants.data() + c.offset, d + sizeof(rhi::cmd::PushConstants), c.size);
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                const uint8_t* p = d + sizeof(rhi::cmd::BindVertexBuffers);
                for (uint32_t k = 0; k < c.count && c.first + k < 8; ++k) {
                    s.vertexBuffers[c.first + k] = rhi::readCmd<rhi::Buffer>(p + k * sizeof(rhi::Buffer));
                    s.vertexOffsets[c.first + k] = rhi::readCmd<uint64_t>(p + c.count * sizeof(rhi::Buffer) + k * 8);
                }
                break;
            }
            case Op::BindIndexBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::BindIndexBuffer>(d);
                s.indexBuffer = c.buffer;
                s.indexOffset = c.offset;
                s.indexType = c.type;
                break;
            }
            case Op::SetViewport: s.viewport = rhi::readCmd<rhi::Viewport>(d); break;
            case Op::SetScissor: s.scissor = rhi::readCmd<rhi::Rect>(d); break;
            case Op::BeginRendering:
                s.inRenderPass = true;
                s.rendering = rhi::readCmd<rhi::RenderingInfo>(d);
                break;
            case Op::EndRendering:
                if (i < event) s.inRenderPass = false;  // the event itself still shows its targets
                break;
            case Op::ObjectTag: s.tag = i; break;
            default: break;
        }
    }
    return s;
}

uint32_t FrameCapture::snapshotBefore(const CaptureGraph& graph, uint32_t resource, uint32_t pass) const {
    if (resource >= graph.resources.size()) return UINT32_MAX;
    uint32_t found = UINT32_MAX;
    for (const auto& [p, snap] : graph.resources[resource].history)
        if (p == UINT32_MAX || p < pass) found = snap;
    return found;
}

uint32_t FrameCapture::snapshotAfter(const CaptureGraph& graph, uint32_t resource, uint32_t pass) const {
    if (resource >= graph.resources.size()) return UINT32_MAX;
    uint32_t found = UINT32_MAX;
    for (const auto& [p, snap] : graph.resources[resource].history)
        if (p == UINT32_MAX || p <= pass) found = snap;
    return found;
}

uint32_t FrameCapture::findTexture(const CaptureGraph& graph, rhi::Texture texture) const {
    for (size_t i = 0; i < graph.resources.size(); ++i)
        if (!graph.resources[i].buffer && graph.resources[i].texture == texture) return static_cast<uint32_t>(i);
    return UINT32_MAX;
}

uint32_t FrameCapture::findBuffer(const CaptureGraph& graph, rhi::Buffer buffer) const {
    for (size_t i = 0; i < graph.resources.size(); ++i)
        if (graph.resources[i].buffer && graph.resources[i].bufferHandle == buffer) return static_cast<uint32_t>(i);
    return UINT32_MAX;
}

// ---- references

void FrameCapture::collectReferences(const CapturePass& pass) {
    const rhi::DebugRegistry& reg = device_.debug();
    auto texture = [&](rhi::Texture t) {
        if (!t || textures.contains(t.value)) return;
        if (auto info = reg.texture(t)) textures.emplace(t.value, *info);
    };
    auto buffer = [&](rhi::Buffer b) {
        if (!b || buffers.contains(b.value)) return;
        if (auto info = reg.buffer(b)) buffers.emplace(b.value, *info);
    };
    auto view = [&](rhi::TextureView v) {
        if (!v) return;
        if (!views.contains(v.value))
            if (auto info = reg.view(v)) views.emplace(v.value, *info);
        if (auto it = views.find(v.value); it != views.end()) texture(it->second.texture);
    };
    auto setLayout = [&](rhi::ResourceSetLayout l) {
        if (!l || setLayouts.contains(l.value)) return;
        if (auto info = reg.setLayout(l)) setLayouts.emplace(l.value, *info);
    };
    auto pipelineLayout = [&](rhi::PipelineLayout l) {
        if (!l || pipelineLayouts.contains(l.value)) return;
        if (auto info = reg.pipelineLayout(l)) {
            for (rhi::ResourceSetLayout s : info->sets) setLayout(s);
            pipelineLayouts.emplace(l.value, *info);
        }
    };
    forEachCommand(pass.commands, [&](rhi::cmd::Op op, const uint8_t* d, uint32_t) {
        using rhi::cmd::Op;
        switch (op) {
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
                if (!pipelines.contains(c.pipeline.value))
                    if (auto info = reg.pipeline(c.pipeline)) {
                        pipelineLayout(info->layout);
                        pipelines.emplace(c.pipeline.value, std::move(*info));
                    }
                break;
            }
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                pipelineLayout(c.layout);
                for (uint32_t k = 0; k < c.setCount; ++k) {
                    const auto set = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                    if (sets.contains(set.value)) continue;
                    if (auto info = reg.set(set)) {
                        setLayout(info->layout);
                        for (const rhi::ResourceWrite& w : info->writes) {
                            buffer(w.buffer);
                            view(w.view);
                        }
                        sets.emplace(set.value, std::move(*info));
                    }
                }
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                for (uint32_t k = 0; k < c.count; ++k) buffer(rhi::readCmd<rhi::Buffer>(d + sizeof(rhi::cmd::BindVertexBuffers) + k * sizeof(rhi::Buffer)));
                break;
            }
            case Op::BindIndexBuffer: buffer(rhi::readCmd<rhi::cmd::BindIndexBuffer>(d).buffer); break;
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect: buffer(rhi::readCmd<rhi::cmd::DrawIndirect>(d).buffer); break;
            case Op::DrawIndexedIndirectCount: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirectCount>(d);
                buffer(c.buffer);
                buffer(c.countBuffer);
                break;
            }
            case Op::DispatchIndirect: buffer(rhi::readCmd<rhi::cmd::DispatchIndirect>(d).buffer); break;
            case Op::BeginRendering: {
                const auto ri = rhi::readCmd<rhi::RenderingInfo>(d);
                for (uint32_t k = 0; k < ri.colorCount; ++k) view(ri.colors[k].view);
                if (ri.hasDepth) view(ri.depth.view);
                break;
            }
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
                buffer(c.src);
                buffer(c.dst);
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                buffer(c.buffer);
                texture(c.texture);
                break;
            }
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
                texture(c.src);
                texture(c.dst);
                break;
            }
            case Op::Barrier: {
                const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                const uint8_t* p = d + sizeof(rhi::cmd::BarrierCmd);
                for (uint32_t k = 0; k < c.textures; ++k) texture(rhi::readCmd<rhi::TextureBarrier>(p + k * sizeof(rhi::TextureBarrier)).texture);
                p += c.textures * sizeof(rhi::TextureBarrier);
                for (uint32_t k = 0; k < c.buffers; ++k) buffer(rhi::readCmd<rhi::BufferBarrier>(p + k * sizeof(rhi::BufferBarrier)).buffer);
                break;
            }
            case Op::ClearColor: texture(rhi::readCmd<rhi::cmd::ClearColor>(d).texture); break;
            case Op::ClearDepth: texture(rhi::readCmd<rhi::cmd::ClearDepth>(d).texture); break;
            case Op::FillBuffer: buffer(rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer); break;
            case Op::UpdateBuffer: buffer(rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer); break;
            default: break;
        }
    });
}

void FrameCapture::finishGraph(CaptureGraph& graph) {
    for (CapturePass& p : graph.passes) {
        buildEvents(p);
        collectReferences(p);
        for (CaptureRenderPass& rp : p.renderPasses) {
            const CaptureEvent& e = p.events[rp.begin];
            const auto ri = rhi::readCmd<rhi::RenderingInfo>(commandData(p, e));
            auto add = [&](rhi::TextureView v) {
                auto it = views.find(v.value);
                if (it == views.end()) return;
                const uint32_t r = findTexture(graph, it->second.texture);
                if (r != UINT32_MAX && std::find(rp.attachments.begin(), rp.attachments.end(), r) == rp.attachments.end()) rp.attachments.push_back(r);
            };
            for (uint32_t k = 0; k < ri.colorCount; ++k) add(ri.colors[k].view);
            if (ri.hasDepth) add(ri.depth.view);
        }
    }
    // Upload memory as this frame wrote it (frame data, material blocks, instances): a later
    // graph of the frame may add to the same buffers, so every graph copies them again
    for (const auto& [handle, info] : buffers) {
        if (info.desc.memory != rhi::Memory::Upload) continue;
        const rhi::Buffer b{handle};
        const void* mapped = device_.mapped(b);
        const uint64_t size = std::min<uint64_t>(device_.bufferSize(b), settings_.bufferLimit);
        if (!mapped || !size) continue;
        std::vector<uint8_t>& out = uploads[handle];
        out.assign(static_cast<const uint8_t*>(mapped), static_cast<const uint8_t*>(mapped) + size);
    }
}

void FrameCapture::finish() {
    status_ = Status::Complete;
}

}  // namespace me::render
