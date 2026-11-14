#include "TerrainRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "ScreenEffects.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/terrain/TerrainStore.h"

namespace me::render {
namespace {

constexpr uint32_t kSetsPerPool = 32;
constexpr uint32_t kMaxLevels = 16;
constexpr VkDeviceSize kRingUploadBytes = 4u << 20;  // bigger uploads go at once (immediate)
constexpr VkFormat kHeightFormat = VK_FORMAT_R32_SFLOAT;
constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kRgbaSrgb = VK_FORMAT_R8G8B8A8_SRGB;

// Must match TerrainParams / TerrainLayerGpu in shaders/terrain.slang.
struct ParamsGpu {
    float origin[4], grid[4], camera[4], material0[4], material1[4];
    float morph[kMaxLevels][4];
};
struct LayerGpu {
    float color[4], surface[4], flags[4], rule0[4], rule1[4], rule2[4], rule3[4];
};
struct LayersGpu {
    LayerGpu layer[TerrainMaterial::kMaxLayers];
};
static_assert(sizeof(ParamsGpu) == (5 + kMaxLevels) * 16);
static_assert(sizeof(LayersGpu) == TerrainMaterial::kMaxLayers * 7 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

float srgbChannel(uint32_t rgba, int i) { return srgbToLinear(static_cast<float>((rgba >> (i * 8)) & 255) / 255.0f); }

bool boxInFrustum(const float planes[6][4], Vec3 mn, Vec3 mx, bool skipNear) {
    for (int i = 0; i < 6; ++i) {
        if (skipNear && i == Frustum::Near) continue;
        const float* p = planes[i];
        const float x = p[0] >= 0 ? mx.x : mn.x, y = p[1] >= 0 ? mx.y : mn.y, z = p[2] >= 0 ? mx.z : mn.z;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) return false;
    }
    return true;
}

float boxDistanceSq(Vec3 mn, Vec3 mx, Vec3 p) {
    const float dx = std::max({mn.x - p.x, 0.0f, p.x - mx.x});
    const float dy = std::max({mn.y - p.y, 0.0f, p.y - mx.y});
    const float dz = std::max({mn.z - p.z, 0.0f, p.z - mx.z});
    return dx * dx + dy * dy + dz * dz;
}

// Bilinear resample of an RGBA8 image (from the source mip closest above the target size).
std::vector<uint8_t> resample(const TextureData& t, uint32_t size) {
    std::vector<uint8_t> out(size_t{size} * size * 4, 255);
    if (t.mips.empty() || t.width == 0 || t.height == 0) return out;
    uint32_t level = 0, w = t.width, h = t.height;
    while (level + 1 < t.mips.size() && w / 2 >= size && h / 2 >= size) {
        ++level;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    const std::vector<uint8_t>& src = t.mips[level];
    if (src.size() < size_t{w} * h * 4) return out;
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * static_cast<float>(w) / static_cast<float>(size) - 0.5f;
            const float sy = (static_cast<float>(y) + 0.5f) * static_cast<float>(h) / static_cast<float>(size) - 0.5f;
            // wrap: layer textures tile
            const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
            const float tx = sx - static_cast<float>(x0), ty = sy - static_cast<float>(y0);
            auto at = [&](int px, int py, int c) {
                px = ((px % static_cast<int>(w)) + static_cast<int>(w)) % static_cast<int>(w);
                py = ((py % static_cast<int>(h)) + static_cast<int>(h)) % static_cast<int>(h);
                return static_cast<float>(src[(static_cast<size_t>(py) * w + static_cast<size_t>(px)) * 4 + static_cast<size_t>(c)]);
            };
            for (int c = 0; c < 4; ++c) {
                const float top = at(x0, y0, c) + (at(x0 + 1, y0, c) - at(x0, y0, c)) * tx;
                const float bottom = at(x0, y0 + 1, c) + (at(x0 + 1, y0 + 1, c) - at(x0, y0 + 1, c)) * tx;
                out[(size_t{y} * size + x) * 4 + static_cast<size_t>(c)] = static_cast<uint8_t>(std::lround(std::clamp(top + (bottom - top) * ty, 0.0f, 255.0f)));
            }
        }
    return out;
}

VkImageMemoryBarrier2 imageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, uint32_t mips, uint32_t layers, bool toTransfer) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    if (toTransfer) {
        b.srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        b.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    } else {
        b.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    }
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
    return b;
}

}  // namespace

// ================================================================================ resources

bool TerrainRenderer::createImage(Image& out, VkFormat format, uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, bool array) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = mips;
    ici.arrayLayers = layers;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &out.image, &out.allocation, nullptr) != VK_SUCCESS) {
        out = Image{};
        return false;
    }
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &out.view) != VK_SUCCESS) {
        destroyImage(out);
        return false;
    }
    return true;
}

void TerrainRenderer::destroyImage(Image& image) {
    if (!image.image) return;
    const Image old = image;
    image = Image{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        if (old.view) vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

bool TerrainRenderer::createBuffer(Buffer& out, VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = std::max<VkDeviceSize>(bytes, 16);
    bci.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    if (hostVisible) aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx_->allocator(), &bci, &aci, &out.buffer, &out.allocation, &info) != VK_SUCCESS) {
        out = Buffer{};
        return false;
    }
    out.mapped = info.pMappedData;
    out.size = bci.size;
    return true;
}

void TerrainRenderer::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    const Buffer old = b;
    b = Buffer{};
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([allocator, old] { vmaDestroyBuffer(allocator, old.buffer, old.allocation); });
}

bool TerrainRenderer::init(SceneRenderer& renderer, PostProcess* post, VkDescriptorSetLayout frameSetLayout, std::string* error) {
    renderer_ = &renderer;
    ctx_ = &renderer.context();
    post_ = post;
    bindVulkan(*ctx_);
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    VkDevice device = ctx_->device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSamplerCreateInfo ri = si;
    ri.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    ri.addressModeU = ri.addressModeV = ri.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    ri.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(device, &si, nullptr, &clamp_) != VK_SUCCESS || vkCreateSampler(device, &ri, nullptr, &repeat_) != VK_SUCCESS) {
        if (error) *error = "terrain samplers";
        return false;
    }
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding b[7]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stages, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &clamp_};
    b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &clamp_};
    b[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &repeat_};
    b[5] = {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &repeat_};
    b[6] = {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 7;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(device, &lci, nullptr, &setLayout_) != VK_SUCCESS) {
        if (error) *error = "terrain descriptor set layout";
        return false;
    }
    VkDescriptorSetLayout sets[2] = {frameSetLayout, setLayout_};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    if (vkCreatePipelineLayout(device, &pli, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "terrain pipeline layout";
        return false;
    }
    if (!post_->module("terrain.vsTerrain") || !post_->module("terrain.psTerrain")) {
        if (error) *error = "terrain shaders (terrain.*.spv)";
        return false;
    }
    // the patch grid: (Q + 1)^2 vertices in grid coordinates, indices of its four quarters one after another
    constexpr uint32_t q = kGridQuads, side = q + 1;
    std::vector<float> vertices;
    vertices.reserve(size_t{side} * side * 2);
    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t x = 0; x < side; ++x) {
            vertices.push_back(static_cast<float>(x));
            vertices.push_back(static_cast<float>(z));
        }
    std::vector<uint16_t> indices;
    for (uint32_t quarter = 0; quarter < 4; ++quarter) {
        const uint32_t x0 = (quarter & 1) ? q / 2 : 0, z0 = (quarter & 2) ? q / 2 : 0;
        for (uint32_t z = z0; z < z0 + q / 2; ++z)
            for (uint32_t x = x0; x < x0 + q / 2; ++x) {
                const auto i00 = static_cast<uint16_t>(z * side + x), i10 = static_cast<uint16_t>(z * side + x + 1);
                const auto i01 = static_cast<uint16_t>((z + 1) * side + x), i11 = static_cast<uint16_t>((z + 1) * side + x + 1);
                // split along (0,0)-(1,1) like the heightfield collision
                indices.insert(indices.end(), {i00, i10, i11, i00, i11, i01});
            }
    }
    quarterIndices_ = static_cast<uint32_t>(indices.size() / 4);
    if (!createBuffer(gridVertices_, vertices.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true) ||
        !createBuffer(gridIndices_, indices.size() * sizeof(uint16_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true)) {
        if (error) *error = "terrain grid";
        return false;
    }
    std::memcpy(gridVertices_.mapped, vertices.data(), vertices.size() * sizeof(float));
    std::memcpy(gridIndices_.mapped, indices.data(), indices.size() * sizeof(uint16_t));
    vmaFlushAllocation(ctx_->allocator(), gridVertices_.allocation, 0, VK_WHOLE_SIZE);
    vmaFlushAllocation(ctx_->allocator(), gridIndices_.allocation, 0, VK_WHOLE_SIZE);
    // 1x1 x 4 layers of zeros: what an array binding gets when there is nothing
    if (!createImage(whiteArray_, kRgba, 1, 1, 4, 1, true)) {
        if (error) *error = "terrain placeholder";
        return false;
    }
    {
        Buffer staging;
        createBuffer(staging, 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        std::memset(staging.mapped, 0, 16);
        vmaFlushAllocation(ctx_->allocator(), staging.allocation, 0, VK_WHOLE_SIZE);
        const VkImage image = whiteArray_.image;
        const VkBuffer src = staging.buffer;
        ctx_->immediate([&](VkCommandBuffer cmd) {
            VkImageMemoryBarrier2 b = imageBarrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, 4, true);
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &b;
            vkCmdPipelineBarrier2(cmd, &dep);
            std::vector<VkBufferImageCopy> copies(4);
            for (uint32_t l = 0; l < 4; ++l) {
                copies[l] = VkBufferImageCopy{};
                copies[l].bufferOffset = l * 4;
                copies[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, l, 1};
                copies[l].imageExtent = {1, 1, 1};
            }
            vkCmdCopyBufferToImage(cmd, src, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 4, copies.data());
            b = imageBarrier(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, 4, false);
            vkCmdPipelineBarrier2(cmd, &dep);
        });
        vmaDestroyBuffer(ctx_->allocator(), staging.buffer, staging.allocation);
    }
    ready_ = true;
    return true;
}

void TerrainRenderer::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    for (auto& [id, g] : data_) {
        destroyImage(g->heights);
        destroyImage(g->derived);
        destroyImage(g->paint);
    }
    data_.clear();
    for (auto& [id, m] : materials_) {
        destroyImage(m->albedo);
        destroyImage(m->normal);
    }
    materials_.clear();
    destroyImage(whiteArray_);
    for (Frame& f : frames_) {
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device, p, nullptr);
        destroyBuffer(f.instances);
        destroyBuffer(f.staging);
        f = Frame{};
    }
    destroyBuffer(gridVertices_);
    destroyBuffer(gridIndices_);
    for (auto& [k, p] : pipelines_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    pipelines_.clear();
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (clamp_) vkDestroySampler(device, clamp_, nullptr);
    if (repeat_) vkDestroySampler(device, repeat_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    clamp_ = repeat_ = VK_NULL_HANDLE;
    ready_ = false;
    post_ = nullptr;
    renderer_ = nullptr;
    ctx_ = nullptr;
}

void TerrainRenderer::invalidateTexture(uint64_t asset) {
    (void)asset;  // cheap enough to check every material on the next frame
    for (auto& [id, m] : materials_) m->dirty = true;
}

// ================================================================================ data -> GPU

TerrainRenderer::GpuData* TerrainRenderer::dataFor(uint64_t asset, const std::shared_ptr<TerrainData>& data) {
    auto& slot = data_[asset];
    if (!slot) slot = std::make_unique<GpuData>();
    GpuData& g = *slot;
    if (g.data != data) {  // replaced (reloaded, recreated): everything again
        g.data = data;
        g.version = 0;
    }
    g.lastUsed = ctx_->frameNumber();
    if (!upload(g)) return nullptr;
    return &g;
}

bool TerrainRenderer::upload(GpuData& g) {
    const TerrainData& d = *g.data;
    const uint32_t n = d.resolution(), pn = d.paintResolution();
    if (g.resolution != n || g.paintResolution != pn || !g.heights.image) {
        destroyImage(g.heights);
        destroyImage(g.derived);
        destroyImage(g.paint);
        if (!createImage(g.heights, kHeightFormat, n, n, 1, 1, false) || !createImage(g.derived, kRgba, n, n, 1, 1, false) ||
            !createImage(g.paint, kRgba, pn, pn, TerrainData::kPlanes, 1, true)) {
            logError("terrain: out of GPU memory ({}x{} heightmap)", n, n);
            destroyImage(g.heights);
            destroyImage(g.derived);
            destroyImage(g.paint);
            g.resolution = g.paintResolution = 0;
            return false;
        }
        g.resolution = n;
        g.paintResolution = pn;
        g.version = 0;
    }
    if (g.version == d.version()) return true;
    TerrainRect h, p;
    const bool full = g.version == 0 || !d.changesSince(g.version, h, p);
    if (full) {
        h = {0, 0, static_cast<int>(n), static_cast<int>(n)};
        p = {0, 0, static_cast<int>(pn), static_cast<int>(pn)};
    }
    const bool initialized = g.version != 0;
    const uint64_t newVersion = d.version();
    if (h.empty() && p.empty()) {
        g.version = newVersion;
        return true;
    }
    const VkDeviceSize heightBytes = h.empty() ? 0 : VkDeviceSize(h.width()) * h.height() * 4;
    const VkDeviceSize paintBytes = p.empty() ? 0 : VkDeviceSize(p.width()) * p.height() * 4;
    const VkDeviceSize total = heightBytes * 2 + paintBytes * TerrainData::kPlanes + 64;
    const bool immediate = full || total > kRingUploadBytes;
    Frame& f = frames_[frameIndex_];
    Buffer temp;
    Buffer* staging = &f.staging;
    VkDeviceSize base = 0;
    if (immediate) {
        if (!createBuffer(temp, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
        staging = &temp;
    } else {
        base = (f.stagingUsed + 15) & ~VkDeviceSize{15};
        if (base + total > f.staging.size) {
            // grow (the old buffer stays alive for what this frame already copied from it)
            if (f.stagingUsed > 0) return true;  // try again next frame: g.version stays stale below
            destroyBuffer(f.staging);
            if (!createBuffer(f.staging, std::max<VkDeviceSize>(total * 2, 1u << 20), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
            base = 0;
        }
        f.stagingUsed = base + total;
    }
    auto* bytes = static_cast<uint8_t*>(staging->mapped) + base;
    VkDeviceSize offset = 0;
    std::vector<Upload> local;
    auto rows = [&](const void* src, size_t stride, size_t texel, const TerrainRect& r, VkImage image, uint32_t layer) {
        VkBufferImageCopy c{};
        c.bufferOffset = base + offset;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
        c.imageOffset = {r.x0, r.z0, 0};
        c.imageExtent = {static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height()), 1};
        const auto* s = static_cast<const uint8_t*>(src);
        for (int z = r.z0; z < r.z1; ++z) {
            std::memcpy(bytes + offset, s + (static_cast<size_t>(z) * stride + static_cast<size_t>(r.x0)) * texel, static_cast<size_t>(r.width()) * texel);
            offset += static_cast<VkDeviceSize>(r.width()) * texel;
        }
        for (Upload& u : local)
            if (u.image == image) {
                u.copies.push_back(c);
                return;
            }
        local.push_back({image, {c}, image == g.paint.image ? TerrainData::kPlanes : 1u});
    };
    if (!h.empty()) {
        rows(d.heights().data(), n, 4, h, g.heights.image, 0);
        rows(d.derived().data(), n, 4, h, g.derived.image, 0);
    }
    if (!p.empty())
        for (uint32_t plane = 0; plane < TerrainData::kPlanes; ++plane) {
            const uint8_t* src = d.paint(true, plane);
            if (!src) continue;
            rows(src, pn, 4, p, g.paint.image, plane);
        }
    vmaFlushAllocation(ctx_->allocator(), staging->allocation, 0, VK_WHOLE_SIZE);
    if (immediate) {
        const VkBuffer src = temp.buffer;
        ctx_->immediate([&](VkCommandBuffer cmd) {
            std::vector<VkImageMemoryBarrier2> barriers;
            for (const Upload& u : local)
                barriers.push_back(imageBarrier(u.image, initialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, u.layers, true));
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
            dep.pImageMemoryBarriers = barriers.data();
            vkCmdPipelineBarrier2(cmd, &dep);
            for (const Upload& u : local)
                vkCmdCopyBufferToImage(cmd, src, u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(u.copies.size()), u.copies.data());
            barriers.clear();
            for (const Upload& u : local)
                barriers.push_back(imageBarrier(u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, u.layers, false));
            dep.pImageMemoryBarriers = barriers.data();
            vkCmdPipelineBarrier2(cmd, &dep);
        });
        vmaDestroyBuffer(ctx_->allocator(), temp.buffer, temp.allocation);
    } else {
        for (Upload& u : local) uploads_.push_back(std::move(u));
    }
    g.version = newVersion;
    return true;
}

TerrainRenderer::GpuMaterial* TerrainRenderer::materialFor(uint64_t asset, const TerrainMaterial& m) {
    auto& slot = materials_[asset];
    if (!slot) slot = std::make_unique<GpuMaterial>();
    GpuMaterial& g = *slot;
    g.lastUsed = ctx_->frameNumber();
    uint64_t key = hashCombine(fnv1a64("terrain-arrays"), m.textureSize);
    key = hashCombine(key, m.layers.size());
    for (const TerrainLayer& l : m.layers) key = hashCombine(hashCombine(hashCombine(key, l.albedo), l.normal), l.mask);
    if (key != g.textureKey || g.dirty || !g.albedo.image) {
        g.textureKey = key;
        g.dirty = false;
        if (!buildArrays(g, m)) return nullptr;
    }
    return &g;
}

bool TerrainRenderer::buildArrays(GpuMaterial& g, const TerrainMaterial& m) {
    ME_PROFILE_SCOPE("Render: terrain layer arrays");
    const uint32_t layers = std::clamp(static_cast<uint32_t>(m.layers.size()), 1u, TerrainMaterial::kMaxLayers);
    bool textured = false;
    for (const TerrainLayer& l : m.layers) textured |= l.albedo || l.normal || l.mask;
    uint32_t size = 4;
    if (textured) {
        size = 64;
        while (size * 2 <= std::clamp(m.textureSize, 64u, 2048u)) size *= 2;
    }
    uint32_t mips = 1;
    for (uint32_t s = size; s > 1; s /= 2) ++mips;
    auto& loader = renderer_->assetLoader_.texture;
    auto load = [&](uint64_t id, TextureData& out) { return id && loader && loader(id, out) && !out.mips.empty(); };
    std::vector<TextureData> albedo(layers), normal(layers);
    for (uint32_t i = 0; i < layers; ++i) {
        const TerrainLayer l = i < m.layers.size() ? m.layers[i] : TerrainLayer{};
        TextureData a, nm, mask;
        const bool hasAlbedo = load(l.albedo, a), hasNormal = load(l.normal, nm), hasMask = load(l.mask, mask);
        std::vector<uint8_t> ra = hasAlbedo ? resample(a, size) : std::vector<uint8_t>(size_t{size} * size * 4, 255);
        std::vector<uint8_t> rm = hasMask ? resample(mask, size) : std::vector<uint8_t>{};
        std::vector<uint8_t> rn = hasNormal ? resample(nm, size) : std::vector<uint8_t>{};
        // height: the mask's blue channel, else the albedo's brightness stretched to 0..1
        if (hasMask) {
            for (size_t t = 0; t < size_t{size} * size; ++t) ra[t * 4 + 3] = rm[t * 4 + 2];
        } else if (hasAlbedo) {
            float lo = 255.0f, hi = 0.0f;
            std::vector<float> lum(size_t{size} * size);
            for (size_t t = 0; t < lum.size(); ++t) {
                lum[t] = ra[t * 4] * 0.299f + ra[t * 4 + 1] * 0.587f + ra[t * 4 + 2] * 0.114f;
                lo = std::min(lo, lum[t]);
                hi = std::max(hi, lum[t]);
            }
            const float range = std::max(hi - lo, 1.0f);
            for (size_t t = 0; t < lum.size(); ++t) ra[t * 4 + 3] = static_cast<uint8_t>(std::lround((lum[t] - lo) / range * 255.0f));
        } else {
            for (size_t t = 0; t < size_t{size} * size; ++t) ra[t * 4 + 3] = 128;
        }
        std::vector<uint8_t> out(size_t{size} * size * 4);
        for (size_t t = 0; t < size_t{size} * size; ++t) {
            out[t * 4 + 0] = hasNormal ? rn[t * 4 + 0] : 128;
            out[t * 4 + 1] = hasNormal ? rn[t * 4 + 1] : 128;
            out[t * 4 + 2] = hasMask ? rm[t * 4 + 1] : 255;  // occlusion
            out[t * 4 + 3] = hasMask ? rm[t * 4 + 3] : 255;  // smoothness
        }
        albedo[i].width = albedo[i].height = size;
        albedo[i].srgb = true;
        albedo[i].mips = {std::move(ra)};
        generateMips(albedo[i]);
        normal[i].width = normal[i].height = size;
        normal[i].srgb = false;
        normal[i].mips = {std::move(out)};
        generateMips(normal[i]);
    }
    destroyImage(g.albedo);
    destroyImage(g.normal);
    if (!createImage(g.albedo, kRgbaSrgb, size, size, layers, mips, true) || !createImage(g.normal, kRgba, size, size, layers, mips, true)) {
        logError("terrain: out of GPU memory ({} layers of {}x{})", layers, size, size);
        destroyImage(g.albedo);
        destroyImage(g.normal);
        return false;
    }
    g.layers = layers;
    VkDeviceSize total = 0;
    for (uint32_t i = 0; i < layers; ++i)
        for (uint32_t mip = 0; mip < mips; ++mip) total += albedo[i].mips[mip].size() + normal[i].mips[mip].size();
    Buffer staging;
    if (!createBuffer(staging, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
    std::vector<VkBufferImageCopy> ca, cn;
    VkDeviceSize offset = 0;
    auto* bytes = static_cast<uint8_t*>(staging.mapped);
    for (uint32_t i = 0; i < layers; ++i)
        for (uint32_t mip = 0; mip < mips; ++mip) {
            const uint32_t s = std::max(1u, size >> mip);
            for (int which = 0; which < 2; ++which) {
                const std::vector<uint8_t>& src = (which == 0 ? albedo : normal)[i].mips[mip];
                std::memcpy(bytes + offset, src.data(), src.size());
                VkBufferImageCopy c{};
                c.bufferOffset = offset;
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, i, 1};
                c.imageExtent = {s, s, 1};
                (which == 0 ? ca : cn).push_back(c);
                offset += src.size();
            }
        }
    vmaFlushAllocation(ctx_->allocator(), staging.allocation, 0, VK_WHOLE_SIZE);
    const VkImage ai = g.albedo.image, ni = g.normal.image;
    const VkBuffer src = staging.buffer;
    ctx_->immediate([&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier2 b[2] = {imageBarrier(ai, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips, layers, true),
                                      imageBarrier(ni, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips, layers, true)};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 2;
        dep.pImageMemoryBarriers = b;
        vkCmdPipelineBarrier2(cmd, &dep);
        vkCmdCopyBufferToImage(cmd, src, ai, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(ca.size()), ca.data());
        vkCmdCopyBufferToImage(cmd, src, ni, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(cn.size()), cn.data());
        b[0] = imageBarrier(ai, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mips, layers, false);
        b[1] = imageBarrier(ni, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mips, layers, false);
        vkCmdPipelineBarrier2(cmd, &dep);
    });
    vmaDestroyBuffer(ctx_->allocator(), staging.buffer, staging.allocation);
    return true;
}

// ================================================================================ level of detail

void TerrainRenderer::select(const TerrainData& data, Vec3 origin, const float* ranges, uint32_t levels, const float planes[6][4], bool skipNear,
                             std::vector<Patch> (&out)[5]) const {
    const float cell = data.cellSize();
    const Vec3 eye = frameCamera_;
    struct Ctx {
        const TerrainData& data;
        Vec3 origin, eye;
        float cell;
        const float* ranges;
        uint32_t top;
        const float (*planes)[4];
        bool skipNear;
        std::vector<Patch> (&out)[5];
    } c{data, origin, eye, cell, ranges, levels - 1, planes, skipNear, out};
    struct Walk {
        static void box(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz, Vec3& mn, Vec3& mx) {
            const float size = static_cast<float>(TerrainData::kLeafCells << level) * c.cell;
            float lo, hi;
            c.data.nodeRange(level, nx, nz, lo, hi);
            mn = c.origin + Vec3{static_cast<float>(nx) * size, lo - 0.5f, static_cast<float>(nz) * size};
            mx = c.origin + Vec3{static_cast<float>(nx + 1) * size, hi + 0.5f, static_cast<float>(nz + 1) * size};
        }
        static void add(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz, int quarter) {
            const float size = static_cast<float>(TerrainData::kLeafCells << level) * c.cell;
            c.out[quarter + 1].push_back({static_cast<float>(nx) * size, static_cast<float>(nz) * size, size, static_cast<float>(level)});
        }
        static bool visit(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz) {
            Vec3 mn, mx;
            box(c, level, nx, nz, mn, mx);
            const float d2 = boxDistanceSq(mn, mx, c.eye);
            if (level != c.top && d2 > c.ranges[level] * c.ranges[level]) return false;  // the parent draws it
            if (!boxInFrustum(c.planes, mn, mx, c.skipNear)) return true;
            if (level == 0 || d2 > c.ranges[level - 1] * c.ranges[level - 1]) {
                add(c, level, nx, nz, -1);
                return true;
            }
            for (int q = 0; q < 4; ++q) {
                const uint32_t cx = nx * 2 + static_cast<uint32_t>(q & 1), cz = nz * 2 + static_cast<uint32_t>(q >> 1);
                if (visit(c, level - 1, cx, cz)) continue;
                Vec3 cmn, cmx;
                box(c, level - 1, cx, cz, cmn, cmx);
                if (boxInFrustum(c.planes, cmn, cmx, c.skipNear)) add(c, level, nx, nz, q);
            }
            return true;
        }
    };
    if (levels == 0) return;
    Walk::visit(c, levels - 1, 0, 0);
}

TerrainRenderer::ViewDraw TerrainRenderer::emit(std::vector<Patch> (&lists)[5]) {
    ViewDraw v;
    for (int k = 0; k < 5; ++k) {
        v.first[k] = static_cast<uint32_t>(instances_.size());
        v.count[k] = static_cast<uint32_t>(lists[k].size());
        instances_.insert(instances_.end(), lists[k].begin(), lists[k].end());
        lists[k].clear();
    }
    return v;
}

// ================================================================================ the frame

bool TerrainRenderer::prepare(const Inputs& in) {
    draws_.clear();
    instances_.clear();
    uploads_.clear();
    stats_ = Stats{};
    if (!ready_ || !in.graph || !in.terrains || in.terrains->empty()) return false;
    ME_PROFILE_SCOPE("Render: terrain");
    frameIndex_ = in.frameIndex;
    frameCamera_ = in.camera;
    Frame& f = frames_[in.frameIndex];
    const uint64_t frameNumber = ctx_->frameNumber();
    if (f.frame != frameNumber) {
        f.frame = frameNumber;
        for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
        f.pool = 0;
        f.stagingUsed = 0;
        f.instancesUsed = 0;
    }
    post_->beginFrame(in.frameIndex);
    TerrainStore& store = TerrainStore::instance();
    const TerrainDebugView debug = store.debugView();
    const Frustum cameraFrustum = Frustum::fromViewProj(in.viewProj);
    std::vector<Patch> lists[5];

    for (const SceneTerrain& st : *in.terrains) {
        if (draws_.size() >= 64) break;
        const std::shared_ptr<TerrainData> data = store.data(st.terrain.data);
        if (!data || !data->valid() || data->treeLevels() == 0) continue;
        GpuData* g = dataFor(st.terrain.data, data);
        const std::shared_ptr<TerrainMaterial> material = store.material(st.terrain.material);
        GpuMaterial* gm = g && material ? materialFor(st.terrain.material, *material) : nullptr;
        if (!g || !gm) continue;
        const TerrainData& d = *data;
        const uint32_t levels = std::min(d.treeLevels(), kMaxLevels);
        // ranges double per level; at least 2.4 leaves wide (the morph needs that much room)
        const float leaf = static_cast<float>(TerrainData::kLeafCells) * d.cellSize();
        float ranges[kMaxLevels];
        ranges[0] = leaf * 2.4f * std::max(1.0f, std::clamp(st.terrain.detail, 0.25f, 8.0f) * in.lodScale);
        for (uint32_t l = 1; l < levels; ++l) ranges[l] = ranges[l - 1] * 2.0f;
        Draw draw;
        draw.data = g;
        draw.material = gm;
        draw.castShadows = st.terrain.castShadows != 0;
        select(d, st.position, ranges, levels, cameraFrustum.planes, false, lists);
        draw.camera = emit(lists);
        if (draw.castShadows && in.cascades)
            for (const ShadowCascade& cascade : *in.cascades) {
                select(d, st.position, ranges, levels, cascade.frustum.planes, true, lists);
                draw.cascades.push_back(emit(lists));
            }
        uint32_t cameraPatches = 0;
        for (uint32_t k = 0; k < 5; ++k) cameraPatches += draw.camera.count[k];
        bool anyCascade = false;
        for (const ViewDraw& v : draw.cascades)
            for (uint32_t k = 0; k < 5; ++k) anyCascade |= v.count[k] > 0;
        if (cameraPatches == 0 && !anyCascade) continue;

        // ---- uniforms
        ParamsGpu p{};
        set4(p.origin, st.position.x, st.position.y, st.position.z, d.size());
        set4(p.grid, static_cast<float>(d.resolution()), d.cellSize(), static_cast<float>(kGridQuads), static_cast<float>(d.paintResolution()));
        set4(p.camera, in.camera.x, in.camera.y, in.camera.z, static_cast<float>(static_cast<int>(debug)));
        set4(p.material0, std::clamp(material->heightBlend, 0.0f, 1.0f), material->triplanarSlope, std::clamp(material->distanceTiling, 0.0f, 1.0f),
             std::max(material->distanceStart, 1.0f));
        set4(p.material1, std::clamp(material->macroVariation, 0.0f, 1.0f), 1.0f / std::max(material->macroScale, 1.0f),
             static_cast<float>(std::min<size_t>(material->layers.size(), TerrainMaterial::kMaxLayers)), 0.0f);
        for (uint32_t l = 0; l < kMaxLevels; ++l) {
            if (l + 1 >= levels) {
                set4(p.morph[l], 1e30f, 0.0f);  // the top level never morphs
                continue;
            }
            const float prev = l == 0 ? 0.0f : ranges[l - 1];
            const float start = prev + (ranges[l] - prev) * 0.75f, end = ranges[l] * 0.98f;
            set4(p.morph[l], start, 1.0f / std::max(end - start, 1e-3f));
        }
        LayersGpu lg{};
        for (size_t i = 0; i < material->layers.size() && i < TerrainMaterial::kMaxLayers; ++i) {
            const TerrainLayer& l = material->layers[i];
            const TerrainLayerRule& r = l.rule;
            LayerGpu& o = lg.layer[i];
            set4(o.color, srgbChannel(l.color, 0), srgbChannel(l.color, 1), srgbChannel(l.color, 2), 1.0f / std::max(l.tiling, 0.05f));
            set4(o.surface, std::clamp(l.metallic, 0.0f, 1.0f), std::clamp(l.smoothness, 0.0f, 1.0f), std::max(l.normalStrength, 0.0f),
                 std::clamp(l.heightOffset, -1.0f, 1.0f));
            set4(o.flags, l.albedo ? 1.0f : 0.0f, l.normal ? 1.0f : 0.0f, l.mask ? 1.0f : 0.0f, l.triplanar ? 1.0f : 0.0f);
            // layers with a mask rule are baked into the paint (the renderer has no masks)
            set4(o.rule0, r.enabled && !r.usesMask() ? std::clamp(r.opacity, 0.0f, 1.0f) : 0.0f, r.heightMin, r.heightMax, r.heightFalloff);
            set4(o.rule1, std::max(r.heightJitter, 0.0f), r.slopeMin, r.slopeMax, r.slopeFalloff);
            set4(o.rule2, r.curvatureMin, r.curvatureMax, r.curvatureFalloff, 1.0f / std::max(r.noiseScale, 0.1f));
            set4(o.rule3, std::clamp(r.noiseAmount, 0.0f, 1.0f), r.noiseThreshold, static_cast<float>(static_cast<uint32_t>(i) * 7919u + 1u));
        }
        VkBuffer pb, lb;
        VkDeviceSize po, lo;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), pb, po) || !post_->uploadParams(in.frameIndex, &lg, sizeof(lg), lb, lo)) continue;

        // ---- set 1
        if (f.pool == f.pools.size()) {
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool * 2},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSetsPerPool},
                                                  {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 4}};
            VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pci.maxSets = kSetsPerPool;
            pci.poolSizeCount = 3;
            pci.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(ctx_->device(), &pci, nullptr, &pool) != VK_SUCCESS) continue;
            f.pools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        while (f.pool < f.pools.size()) {
            ai.descriptorPool = f.pools[f.pool];
            if (vkAllocateDescriptorSets(ctx_->device(), &ai, &set) == VK_SUCCESS) break;
            set = VK_NULL_HANDLE;
            ++f.pool;
        }
        if (!set) continue;  // the next terrain makes a new pool
        const VkDescriptorBufferInfo params{pb, po, sizeof(ParamsGpu)}, layerInfo{lb, lo, sizeof(LayersGpu)};
        const VkDescriptorImageInfo heights{VK_NULL_HANDLE, g->heights.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo derived{VK_NULL_HANDLE, g->derived.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo paint{VK_NULL_HANDLE, g->paint.view ? g->paint.view : whiteArray_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo albedo{VK_NULL_HANDLE, gm->albedo.view ? gm->albedo.view : whiteArray_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo normal{VK_NULL_HANDLE, gm->normal.view ? gm->normal.view : whiteArray_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w[7]{};
        for (uint32_t i = 0; i < 7; ++i) {
            w[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[i].dstSet = set;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
        }
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[0].pBufferInfo = &params;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[1].pImageInfo = &heights;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[2].pImageInfo = &derived;
        w[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[3].pImageInfo = &paint;
        w[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[4].pImageInfo = &albedo;
        w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[5].pImageInfo = &normal;
        w[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[6].pBufferInfo = &layerInfo;
        vkUpdateDescriptorSets(ctx_->device(), 7, w, 0, nullptr);
        draw.set = set;
        draws_.push_back(std::move(draw));
        ++stats_.terrains;
        stats_.patches += cameraPatches;
    }

    // ---- instances of every view this frame
    if (!instances_.empty()) {
        const VkDeviceSize bytes = instances_.size() * sizeof(Patch);
        VkDeviceSize base = (f.instancesUsed + 15) & ~VkDeviceSize{15};
        if (base + bytes > f.instances.size) {
            // a new buffer: what earlier renders of this frame recorded keeps the old one until the GPU is done
            const VkDeviceSize size = std::max<VkDeviceSize>((base + bytes) * 2, 64u << 10);
            destroyBuffer(f.instances);
            if (!createBuffer(f.instances, size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true)) {
                draws_.clear();
                return false;
            }
            base = 0;
        }
        std::memcpy(static_cast<uint8_t*>(f.instances.mapped) + base, instances_.data(), bytes);
        vmaFlushAllocation(ctx_->allocator(), f.instances.allocation, base, bytes);
        f.instancesUsed = base + bytes;
        instanceBase_ = base;
    }

    // ---- what brushes changed this frame, before anything draws terrains
    if (!uploads_.empty()) {
        const VkBuffer staging = f.staging.buffer;
        in.graph->addPass("Terrain Upload", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes images the graph does not track
            std::vector<Upload> uploads = uploads_;
            return [uploads, staging](RGContext& c) {
                std::vector<VkImageMemoryBarrier2> barriers;
                for (const Upload& u : uploads)
                    barriers.push_back(imageBarrier(u.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, u.layers, true));
                VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
                dep.pImageMemoryBarriers = barriers.data();
                vkCmdPipelineBarrier2(c.cmd, &dep);
                for (const Upload& u : uploads)
                    vkCmdCopyBufferToImage(c.cmd, staging, u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(u.copies.size()), u.copies.data());
                barriers.clear();
                for (const Upload& u : uploads)
                    barriers.push_back(imageBarrier(u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, u.layers, false));
                dep.pImageMemoryBarriers = barriers.data();
                vkCmdPipelineBarrier2(c.cmd, &dep);
            };
        });
    }

    // ---- forget what was not seen for a while
    for (auto it = data_.begin(); it != data_.end();) {
        if (frameNumber > it->second->lastUsed + 600) {
            destroyImage(it->second->heights);
            destroyImage(it->second->derived);
            destroyImage(it->second->paint);
            it = data_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = materials_.begin(); it != materials_.end();) {
        if (frameNumber > it->second->lastUsed + 600) {
            destroyImage(it->second->albedo);
            destroyImage(it->second->normal);
            it = materials_.erase(it);
        } else {
            ++it;
        }
    }
    return !draws_.empty();
}

// ================================================================================ drawing

VkPipeline TerrainRenderer::pipeline(int kind, VkFormat color, VkFormat depth, uint32_t samples, bool depthClamp) {
    const uint64_t key = (uint64_t(kind) << 60) | (uint64_t(depthClamp) << 59) | (uint64_t(samples & 15) << 52) | (uint64_t(static_cast<uint32_t>(color)) << 24) |
                         static_cast<uint32_t>(depth);
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    const char* psName = kind == 0 ? "psTerrain" : kind == 1 ? "psTerrainPrepass" : "psTerrainShadow";
    VkShaderModule vs = post_->module("terrain.vsTerrain");
    VkShaderModule ps = post_->module(std::string("terrain.") + psName);
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsTerrain";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = psName;
        const VkVertexInputBindingDescription bindings[2] = {{0, 8, VK_VERTEX_INPUT_RATE_VERTEX}, {1, sizeof(Patch), VK_VERTEX_INPUT_RATE_INSTANCE}};
        const VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}};
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vertexInput.vertexBindingDescriptionCount = 2;
        vertexInput.pVertexBindingDescriptions = bindings;
        vertexInput.vertexAttributeDescriptionCount = 2;
        vertexInput.pVertexAttributeDescriptions = attributes;
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;  // seen from below through holes and caves too
        raster.lineWidth = 1.0f;
        raster.depthClampEnable = depthClamp ? VK_TRUE : VK_FALSE;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = static_cast<VkSampleCountFlagBits>(std::max(1u, samples));
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = color != VK_FORMAT_UNDEFINED ? 1 : 0;
        cb.pAttachments = &blend;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = color != VK_FORMAT_UNDEFINED ? 1 : 0;
        rendering.pColorAttachmentFormats = color != VK_FORMAT_UNDEFINED ? &color : nullptr;
        rendering.depthAttachmentFormat = depth;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.pNext = &rendering;
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vertexInput;
        pci.pInputAssemblyState = &assembly;
        pci.pViewportState = &viewport;
        pci.pRasterizationState = &raster;
        pci.pMultisampleState = &msaa;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dynamic;
        pci.layout = layout_;
        if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
        if (!pipeline) logError("terrain: pipeline {} could not be created", psName);
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

void TerrainRenderer::bindCommon(VkCommandBuffer cmd, VkDescriptorSet frameSet, uint32_t frameOffset, uint32_t materialOffset, const Draw& d) {
    const uint32_t offsets[2] = {frameOffset, materialOffset};
    VkDescriptorSet sets[2] = {frameSet, d.set};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 2, offsets);
}

void TerrainRenderer::drawView(VkCommandBuffer cmd, const Draw& d, const ViewDraw& v, bool shadow) {
    (void)d;
    for (uint32_t k = 0; k < 5; ++k) {
        if (!v.count[k]) continue;
        const uint32_t count = k == 0 ? quarterIndices_ * 4 : quarterIndices_;
        const uint32_t first = k == 0 ? 0 : (k - 1) * quarterIndices_;
        vkCmdDrawIndexed(cmd, count, v.count[k], first, 0, v.first[k]);
        if (shadow) {
            ++stats_.shadowDrawCalls;
            stats_.shadowTriangles += uint64_t{count / 3} * v.count[k];
        } else {
            ++stats_.drawCalls;
            stats_.triangles += uint64_t{count / 3} * v.count[k];
        }
    }
}

void TerrainRenderer::drawOpaque(RGContext& c, VkDescriptorSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (draws_.empty() || !frameSet) return;
    const VkPipeline p = pipeline(0, c.colorFormats[0], c.depthFormat, c.samples, false);
    if (!p) return;
    Frame& f = frames_[frameIndex_];
    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    const VkBuffer vb[2] = {gridVertices_.buffer, f.instances.buffer};
    const VkDeviceSize vo[2] = {0, instanceBase_};
    vkCmdBindVertexBuffers(c.cmd, 0, 2, vb, vo);
    vkCmdBindIndexBuffer(c.cmd, gridIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
    for (const Draw& d : draws_) {
        bindCommon(c.cmd, frameSet, frameOffset, materialOffset, d);
        drawView(c.cmd, d, d.camera, false);
    }
}

void TerrainRenderer::drawPrepass(RGContext& c, VkDescriptorSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (draws_.empty() || !frameSet) return;
    const VkPipeline p = pipeline(1, c.colorFormats[0], c.depthFormat, c.samples, false);
    if (!p) return;
    Frame& f = frames_[frameIndex_];
    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    const VkBuffer vb[2] = {gridVertices_.buffer, f.instances.buffer};
    const VkDeviceSize vo[2] = {0, instanceBase_};
    vkCmdBindVertexBuffers(c.cmd, 0, 2, vb, vo);
    vkCmdBindIndexBuffer(c.cmd, gridIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
    for (const Draw& d : draws_) {
        bindCommon(c.cmd, frameSet, frameOffset, materialOffset, d);
        for (uint32_t k = 0; k < 5; ++k) {
            if (!d.camera.count[k]) continue;
            vkCmdDrawIndexed(c.cmd, k == 0 ? quarterIndices_ * 4 : quarterIndices_, d.camera.count[k], k == 0 ? 0 : (k - 1) * quarterIndices_, 0,
                             d.camera.first[k]);
        }
    }
}

void TerrainRenderer::drawShadows(VkCommandBuffer cmd, VkDescriptorSet casterSet, uint32_t frameOffset, uint32_t materialOffset, int cascade,
                                  VkFormat depth, bool depthClamp) {
    if (draws_.empty() || !casterSet || cascade < 0) return;
    const VkPipeline p = pipeline(2, VK_FORMAT_UNDEFINED, depth, 1, depthClamp);
    if (!p) return;
    Frame& f = frames_[frameIndex_];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    const VkBuffer vb[2] = {gridVertices_.buffer, f.instances.buffer};
    const VkDeviceSize vo[2] = {0, instanceBase_};
    vkCmdBindVertexBuffers(cmd, 0, 2, vb, vo);
    vkCmdBindIndexBuffer(cmd, gridIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
    for (const Draw& d : draws_) {
        if (!d.castShadows || static_cast<size_t>(cascade) >= d.cascades.size()) continue;
        bindCommon(cmd, casterSet, frameOffset, materialOffset, d);
        drawView(cmd, d, d.cascades[static_cast<size_t>(cascade)], true);
    }
}

}  // namespace me::render
