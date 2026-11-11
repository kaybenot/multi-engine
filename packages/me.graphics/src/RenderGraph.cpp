#include "me/render/RenderGraph.h"

#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/VulkanContext.h"

namespace me::render {

namespace {

constexpr VkPipelineStageFlags2 kShaderStages =
    VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags2 kWriteAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
                                        VK_ACCESS_2_HOST_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;

bool isDepthFormat(VkFormat f) {
    switch (f) {
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_X8_D24_UNORM_PACK32:
        case VK_FORMAT_D32_SFLOAT:
        case VK_FORMAT_D16_UNORM_S8_UINT:
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT: return true;
        default: return false;
    }
}

bool hasStencil(VkFormat f) {
    return f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkImageAspectFlags aspectOf(VkFormat f) {
    if (!isDepthFormat(f)) return VK_IMAGE_ASPECT_COLOR_BIT;
    return hasStencil(f) ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
}

uint32_t bytesPerPixel(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM:
        case VK_FORMAT_R8_UINT: return 1;
        case VK_FORMAT_R8G8_UNORM:
        case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_D16_UNORM: return 2;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R32G32_SFLOAT: return 8;
        case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
        default: return 4;
    }
}

// What a usage means for Vulkan.
struct UsageState {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 stages = 0;
    VkAccessFlags2 access = 0;
    VkImageUsageFlags imageUsage = 0;
    VkBufferUsageFlags bufferUsage = 0;
};

UsageState usageState(RGUsage usage, bool write) {
    UsageState s;
    switch (usage) {
        case RGUsage::Sampled:
            s = {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kShaderStages, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                 VK_IMAGE_USAGE_SAMPLED_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
            break;
        case RGUsage::StorageRead:
            s = {VK_IMAGE_LAYOUT_GENERAL, kShaderStages, VK_ACCESS_2_SHADER_STORAGE_READ_BIT, VK_IMAGE_USAGE_STORAGE_BIT,
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
            break;
        case RGUsage::StorageWrite:
            s = {VK_IMAGE_LAYOUT_GENERAL, kShaderStages, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_USAGE_STORAGE_BIT,
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
            break;
        case RGUsage::StorageReadWrite:
            s = {VK_IMAGE_LAYOUT_GENERAL, kShaderStages, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                 VK_IMAGE_USAGE_STORAGE_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
            break;
        case RGUsage::ColorAttachment:
            s = {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0};
            break;
        case RGUsage::DepthAttachment:
            s = {VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, kDepthStages,
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | (write ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0),
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0};
            break;
        case RGUsage::DepthRead:
            s = {VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0};
            break;
        case RGUsage::TransferSrc:
            s = {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
            break;
        case RGUsage::TransferDst:
            s = {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            break;
        case RGUsage::Uniform:
            s = {VK_IMAGE_LAYOUT_UNDEFINED, kShaderStages, VK_ACCESS_2_UNIFORM_READ_BIT, 0, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
            break;
        case RGUsage::Vertex:
            s = {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT, 0,
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
            break;
        case RGUsage::Index:
            s = {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT, 0, VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
            break;
        case RGUsage::Indirect:
            s = {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, 0,
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
            break;
    }
    return s;
}

// Several usages of one texture in one pass: one layout that allows all of them.
struct Merged {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 stages = 0;
    VkAccessFlags2 access = 0;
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
    VkImageLayout resolveLayout() const {
        if (attachmentDepth) return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (depthRead) return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;  // sampling allowed too
        if (color) return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (storage || (transferSrc && transferDst) || (sampled && (transferSrc || transferDst))) return VK_IMAGE_LAYOUT_GENERAL;
        if (transferSrc) return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        if (transferDst) return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (sampled) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return VK_IMAGE_LAYOUT_GENERAL;
    }
};

}  // namespace

// ============================================================================ RGContext

VkImage RGContext::image(RGTexture t) const {
    const auto& tex = graph->textures_[t.id];
    return tex.imported ? tex.import.image : graph->pool_[static_cast<size_t>(tex.pooled)].image;
}
VkImageView RGContext::view(RGTexture t) const {
    const auto& tex = graph->textures_[t.id];
    return tex.imported ? tex.import.view : graph->pool_[static_cast<size_t>(tex.pooled)].view;
}
VkImageView RGContext::layerView(RGTexture t, uint32_t layer) const {
    const auto& tex = graph->textures_[t.id];
    const std::vector<VkImageView>& views = tex.imported ? tex.import.layerViews : graph->pool_[static_cast<size_t>(tex.pooled)].layerViews;
    if (layer < views.size()) return views[layer];
    return layer == 0 ? view(t) : VK_NULL_HANDLE;
}
const RGTextureDesc& RGContext::desc(RGTexture t) const { return graph->textures_[t.id].desc; }
VkBuffer RGContext::buffer(RGBuffer b) const {
    const auto& buf = graph->buffers_[b.id];
    return buf.imported ? buf.import.buffer : graph->bufferPool_[static_cast<size_t>(buf.pooled)].buffer;
}
VkDeviceSize RGContext::bufferOffset(RGBuffer b) const {
    const auto& buf = graph->buffers_[b.id];
    return buf.imported ? buf.import.offset : 0;
}
VkDeviceSize RGContext::bufferSize(RGBuffer b) const { return graph->buffers_[b.id].size; }

// ============================================================================ RGBuilder

RGTexture RGBuilder::create(std::string_view name, const RGTextureDesc& desc) { return {graph_.addTexture(name, desc)}; }

RGBuffer RGBuilder::createBuffer(std::string_view name, VkDeviceSize size) {
    RenderGraph::Buffer b;
    b.name = std::string(name);
    b.size = std::max<VkDeviceSize>(size, 16);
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

void RenderGraph::init(VulkanContext& context) {
    ctx_ = &context;
    bindVulkan(context);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(context.physicalDevice(), &props);
    timestampPeriodNs_ = props.limits.timestampPeriod;
    if (props.limits.timestampComputeAndGraphics) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kMaxTimedPasses * 2 * VulkanContext::kFramesInFlight;
        if (vkCreateQueryPool(context.device(), &qi, nullptr, &timestamps_) != VK_SUCCESS) timestamps_ = VK_NULL_HANDLE;
    }
}

void RenderGraph::shutdown() {
    if (!ctx_) return;
    for (PooledImage& image : pool_) destroyPooled(image);
    pool_.clear();
    for (PooledBuffer& b : bufferPool_) {
        VmaAllocator allocator = ctx_->allocator();
        VkBuffer buffer = b.buffer;
        VmaAllocation allocation = b.allocation;
        ctx_->defer([=] { vmaDestroyBuffer(allocator, buffer, allocation); });
    }
    bufferPool_.clear();
    if (timestamps_) {
        VkDevice device = ctx_->device();
        VkQueryPool pool = timestamps_;
        ctx_->defer([=] { vkDestroyQueryPool(device, pool, nullptr); });
        timestamps_ = VK_NULL_HANDLE;
    }
    ctx_ = nullptr;
}

void RenderGraph::destroyPooled(PooledImage& image) {
    if (!ctx_ || !image.image) return;
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    VkImage img = image.image;
    VkImageView view = image.view;
    std::vector<VkImageView> layers = image.layerViews;
    VmaAllocation allocation = image.allocation;
    ctx_->defer([=] {
        for (VkImageView v : layers) vkDestroyImageView(device, v, nullptr);
        vkDestroyImageView(device, view, nullptr);
        vmaDestroyImage(allocator, img, allocation);
    });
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
    const uint64_t frameNumber = ctx_ ? ctx_->frameNumber() + 1 : 0;  // +1: 0 means "never"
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
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = t.desc.format;
    ci.extent = {t.desc.width, t.desc.height, 1};
    ci.mipLevels = t.desc.mips;
    ci.arrayLayers = t.desc.layers;
    ci.samples = static_cast<VkSampleCountFlagBits>(std::max(1u, t.desc.samples));
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = t.usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ci, &ai, &p.image, &p.allocation, nullptr) != VK_SUCCESS) {
        logError("render graph: cannot create texture '{}' ({}x{})", t.name, t.desc.width, t.desc.height);
        return -1;
    }
    const VkImageAspectFlags aspect = aspectOf(t.desc.format);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = p.image;
    vi.viewType = t.desc.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = t.desc.format;
    vi.subresourceRange = {aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, 0, t.desc.mips, 0, t.desc.layers};
    vkCreateImageView(ctx_->device(), &vi, nullptr, &p.view);
    if (t.desc.layers > 1)
        for (uint32_t l = 0; l < t.desc.layers; ++l) {
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.subresourceRange = {aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, l, 1};
            VkImageView v = VK_NULL_HANDLE;
            vkCreateImageView(ctx_->device(), &vi, nullptr, &v);
            p.layerViews.push_back(v);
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
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = b.size;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
               VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateBuffer(ctx_->allocator(), &bi, &ai, &p.buffer, &p.allocation, nullptr) != VK_SUCCESS) {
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
    const VkAccessFlags2 access = write ? s.access : (s.access & ~kWriteAccess);
    if (write || (s.stages & ~b.visibleStages)) {
        if (b.writeStages || (write && b.readStages)) {
            VkBufferMemoryBarrier2 bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
            bb.srcStageMask = b.writeStages | (write ? b.readStages : 0);
            bb.srcAccessMask = b.writeAccess;
            bb.dstStageMask = s.stages;
            bb.dstAccessMask = access;
            bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bb.offset = b.imported ? b.import.offset : 0;
            bb.size = b.imported ? b.import.size : VK_WHOLE_SIZE;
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
            t.content = t.import.layout != VK_IMAGE_LAYOUT_UNDEFINED;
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
                        t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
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
            const VkImageLayout layout = m.resolveLayout();
            const VkAccessFlags2 access = m.write ? m.access : (m.access & ~kWriteAccess);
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
                    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                    b.srcStageMask = (layoutChange || m.write) ? (t.writeStages | t.readStages) : t.writeStages;
                    if (!b.srcStageMask) b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
                    b.srcAccessMask = t.writeAccess;
                    b.dstStageMask = m.stages;
                    b.dstAccessMask = access;
                    b.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : t.layout;
                    b.newLayout = layout;
                    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b.subresourceRange = {aspectOf(t.desc.format), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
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
            VmaAllocator allocator = ctx_->allocator();
            VkBuffer buffer = pb.buffer;
            VmaAllocation allocation = pb.allocation;
            ctx_->defer([=] { vmaDestroyBuffer(allocator, buffer, allocation); });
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
    if (!timestamps_ || !ctx_) return;
    std::vector<std::string>& names = timedNames_[frameIndex_];
    lastTimes_.clear();
    if (!names.empty()) {
        const uint32_t base = frameIndex_ * kMaxTimedPasses * 2;
        std::vector<uint64_t> t(names.size() * 2, 0);
        if (vkGetQueryPoolResults(ctx_->device(), timestamps_, base, static_cast<uint32_t>(t.size()), t.size() * sizeof(uint64_t), t.data(),
                                  sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            for (size_t i = 0; i < names.size(); ++i)
                if (t[i * 2 + 1] >= t[i * 2])
                    lastTimes_.emplace_back(names[i], static_cast<float>(static_cast<double>(t[i * 2 + 1] - t[i * 2]) * timestampPeriodNs_ / 1e6));
        }
    }
    names.clear();
}

void RenderGraph::execute(VkCommandBuffer cmd) {
    ME_PROFILE_SCOPE("Render graph: execute");
    if (!compiled_) compile();
    info_.clear();
    info_.reserve(passes_.size());
    std::vector<std::string>& timed = timedNames_[frameIndex_];
    const uint32_t queryBase = frameIndex_ * kMaxTimedPasses * 2;
    if (timing_) {
        timed.clear();
        vkCmdResetQueryPool(cmd, timestamps_, queryBase, kMaxTimedPasses * 2);
    }

    RGContext ctx;
    ctx.cmd = cmd;
    ctx.frameIndex = frameIndex_;
    ctx.graph = this;
    std::vector<VkImageMemoryBarrier2> images;
    std::vector<VkBufferMemoryBarrier2> buffers;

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
            VkImageMemoryBarrier2 b = p.imageBarriers[i];
            b.image = t.imported ? t.import.image : pool_[static_cast<size_t>(t.pooled)].image;
            images.push_back(b);
        }
        for (size_t i = 0; i < p.bufferBarriers.size(); ++i) {
            const Buffer& buf = buffers_[p.bufferBarrierTargets[i]];
            VkBufferMemoryBarrier2 b = p.bufferBarriers[i];
            b.buffer = buf.imported ? buf.import.buffer : bufferPool_[static_cast<size_t>(buf.pooled)].buffer;
            buffers.push_back(b);
        }
        if (!images.empty() || !buffers.empty()) {
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
            dep.pImageMemoryBarriers = images.data();
            dep.bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size());
            dep.pBufferMemoryBarriers = buffers.data();
            vkCmdPipelineBarrier2(cmd, &dep);
        }

        const bool timedPass = timing_ && timed.size() < kMaxTimedPasses;
        if (timedPass) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps_, queryBase + static_cast<uint32_t>(timed.size()) * 2);
        }

        ctx.extent = {0, 0};
        ctx.colorCount = 0;
        ctx.depthFormat = VK_FORMAT_UNDEFINED;
        ctx.samples = 1;
        if (p.type == RGPassType::Raster) {
            VkRenderingAttachmentInfo colors[8]{};
            VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            uint32_t width = UINT32_MAX, height = UINT32_MAX;
            auto attach = [&](const Attachment& a, VkRenderingAttachmentInfo& out, bool isDepth) {
                const Texture& t = textures_[a.texture.id];
                out = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                out.imageView = a.layer > 0 ? ctx.layerView(a.texture, a.layer) : ctx.view(a.texture);
                if (t.desc.layers > 1) out.imageView = ctx.layerView(a.texture, a.layer);
                out.imageLayout = isDepth ? (a.depthWrite ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
                                          : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                out.loadOp = a.load == RGLoad::Load ? VK_ATTACHMENT_LOAD_OP_LOAD
                             : a.load == RGLoad::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                       : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                const bool usedLater = t.imported || t.lastUse > static_cast<uint32_t>(&p - passes_.data());
                out.storeOp = (usedLater && (!isDepth || a.depthWrite)) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
                if (isDepth) {
                    out.clearValue.depthStencil = {a.clear[0], 0};
                    if (!a.depthWrite) out.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
                } else {
                    std::memcpy(out.clearValue.color.float32, a.clear.data(), sizeof(float) * 4);
                }
                width = std::min(width, t.desc.width);
                height = std::min(height, t.desc.height);
                ctx.samples = std::max(1u, t.desc.samples);
            };
            for (uint32_t c = 0; c < p.colorCount; ++c) {
                if (p.colors[c].texture) {
                    attach(p.colors[c], colors[c], false);
                    ctx.colorFormats[c] = textures_[p.colors[c].texture.id].desc.format;
                } else {
                    colors[c] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                    colors[c].imageView = VK_NULL_HANDLE;
                    ctx.colorFormats[c] = VK_FORMAT_UNDEFINED;
                }
            }
            if (p.hasDepth) {
                attach(p.depth, depth, true);
                ctx.depthFormat = textures_[p.depth.texture.id].desc.format;
            }
            if (width == UINT32_MAX) width = height = 1;
            ctx.extent = {width, height};
            ctx.colorCount = p.colorCount;
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {width, height}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = p.colorCount;
            ri.pColorAttachments = colors;
            if (p.hasDepth) {
                ri.pDepthAttachment = &depth;
                if (hasStencil(ctx.depthFormat)) ri.pStencilAttachment = &depth;
            }
            vkCmdBeginRendering(cmd, &ri);
            VkViewport vp{0, 0, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
            VkRect2D scissor{{0, 0}, {width, height}};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            if (p.execute) p.execute(ctx);
            vkCmdEndRendering(cmd);
        } else if (p.execute) {
            p.execute(ctx);
        }

        if (timedPass) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps_, queryBase + static_cast<uint32_t>(timed.size()) * 2 + 1);
            timed.push_back(p.name);
        }
    }

    // ---- imported textures to the state their owner asked for
    images.clear();
    for (Texture& t : textures_) {
        if (!t.imported || t.import.finalLayout == VK_IMAGE_LAYOUT_UNDEFINED) continue;
        if (t.layout == t.import.finalLayout && !t.writeAccess) continue;
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = t.writeStages | t.readStages;
        if (!b.srcStageMask) b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.srcAccessMask = t.writeAccess;
        b.dstStageMask = t.import.finalStages;
        b.dstAccessMask = t.import.finalAccess;
        b.oldLayout = t.content ? t.layout : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = t.import.finalLayout;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t.import.image;
        b.subresourceRange = {aspectOf(t.desc.format), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        images.push_back(b);
        t.layout = t.import.finalLayout;
        t.writeStages = t.import.finalStages;
        t.writeAccess = 0;
        t.readStages = 0;
    }
    if (!images.empty()) {
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        dep.pImageMemoryBarriers = images.data();
        vkCmdPipelineBarrier2(cmd, &dep);
    }
}

}  // namespace me::render
