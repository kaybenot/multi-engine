#include "Water.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr VkFormat kHdr = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint32_t kN = WaterSimulation::kSize;
constexpr uint32_t kBands = WaterSimulation::kBands;
constexpr uint32_t kSetsPerPool = 16;
constexpr size_t kModes = size_t{kBands} * kN * kN;

// Must match WaterParams in shaders/water.slang.
struct WaterParams {
    float transform[4], extent[4], waves[4], bands[4], color[4], looks[4], misc[4], camera[4], size[4];
};
static_assert(sizeof(WaterParams) == 9 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

float srgbChannel(uint32_t rgba, int i) {
    const float c = static_cast<float>((rgba >> (i * 8)) & 255) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

}  // namespace

bool Water::createBuffer(Buffer& out, size_t bytes, VkBufferUsageFlags usage, bool hostVisible) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    if (hostVisible) aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx_->allocator(), &bci, &aci, &out.buffer, &out.allocation, &info) != VK_SUCCESS) return false;
    out.mapped = info.pMappedData;
    return true;
}

void Water::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    const Buffer old = b;
    b = Buffer{};
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([allocator, old] { vmaDestroyBuffer(allocator, old.buffer, old.allocation); });
}

bool Water::createArray(ImageArray& out, uint32_t layers) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kHdr;
    ici.extent = {kN, kN, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = layers;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &out.image, &out.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vci.format = kHdr;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    return vkCreateImageView(ctx_->device(), &vci, nullptr, &out.view) == VK_SUCCESS;
}

void Water::destroyArray(ImageArray& a) {
    if (!a.image) return;
    const ImageArray old = a;
    a = ImageArray{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        if (old.view) vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

bool Water::createGrid(Grid& grid, uint32_t resolution) {
    const uint32_t side = resolution + 1;
    std::vector<float> vertices;
    vertices.reserve(size_t{side} * side * 2);
    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t x = 0; x < side; ++x) {
            vertices.push_back(static_cast<float>(x) / resolution * 2.0f - 1.0f);
            vertices.push_back(static_cast<float>(z) / resolution * 2.0f - 1.0f);
        }
    std::vector<uint32_t> indices;
    indices.reserve(size_t{resolution} * resolution * 6);
    for (uint32_t z = 0; z < resolution; ++z)
        for (uint32_t x = 0; x < resolution; ++x) {
            const uint32_t i = z * side + x;
            indices.insert(indices.end(), {i, i + side, i + 1, i + 1, i + side, i + side + 1});
        }
    if (!createBuffer(grid.vertices, vertices.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true) ||
        !createBuffer(grid.indices, indices.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true))
        return false;
    std::memcpy(grid.vertices.mapped, vertices.data(), vertices.size() * sizeof(float));
    std::memcpy(grid.indices.mapped, indices.data(), indices.size() * sizeof(uint32_t));
    vmaFlushAllocation(ctx_->allocator(), grid.vertices.allocation, 0, VK_WHOLE_SIZE);
    vmaFlushAllocation(ctx_->allocator(), grid.indices.allocation, 0, VK_WHOLE_SIZE);
    grid.indexCount = static_cast<uint32_t>(indices.size());
    grid.resolution = resolution;
    return true;
}

bool Water::init(VulkanContext& context, PostProcess* post, VkDescriptorSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    bindVulkan(context);
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    VkDevice device = ctx_->device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSamplerCreateInfo ci = si;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &si, nullptr, &repeat_) != VK_SUCCESS || vkCreateSampler(device, &ci, nullptr, &clamp_) != VK_SUCCESS) {
        if (error) *error = "water samplers";
        return false;
    }
    const VkShaderStageFlags stages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[9]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    b[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &repeat_};
    b[5] = {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &repeat_};
    b[6] = {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &clamp_};
    b[7] = {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &clamp_};
    b[8] = {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 9;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(device, &lci, nullptr, &setLayout_) != VK_SUCCESS) {
        if (error) *error = "water descriptor set layout";
        return false;
    }
    VkDescriptorSetLayout sets[2] = {frameSetLayout, setLayout_};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    if (vkCreatePipelineLayout(device, &pli, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "water pipeline layout";
        return false;
    }
    auto compute = [&](const char* entry, const char* name) {
        VkShaderModule module = post_->module(entry);
        if (!module) return VkPipeline{VK_NULL_HANDLE};
        VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = module;
        cpi.stage.pName = name;
        cpi.layout = layout_;
        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &p) != VK_SUCCESS) return VkPipeline{VK_NULL_HANDLE};
        return p;
    };
    rows_ = compute("waterfft.csWaterRows", "csWaterRows");
    columns_ = compute("waterfft.csWaterColumns", "csWaterColumns");
    derivatives_ = compute("waterfft.csWaterNormals", "csWaterNormals");
    if (!rows_ || !columns_ || !derivatives_) {
        if (error) *error = "water shaders (waterfft.*.spv)";
        return false;
    }
    if (!createGrid(oceanGrid_[0], 128) || !createGrid(oceanGrid_[1], 256) || !createGrid(localGrid_, 128)) {
        if (error) *error = "water grids";
        return false;
    }
    ready_ = true;
    return true;
}

void Water::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    for (auto& s : spectra_) {
        destroyBuffer(s->amplitudes);
        destroyBuffer(s->rows);
        destroyArray(s->displacement);
        destroyArray(s->derivatives);
    }
    spectra_.clear();
    for (FramePools& f : frames_) {
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device, p, nullptr);
        for (Buffer& b : f.phases) destroyBuffer(b);
        f = FramePools{};
    }
    for (Grid* g : {&oceanGrid_[0], &oceanGrid_[1], &localGrid_}) {
        destroyBuffer(g->vertices);
        destroyBuffer(g->indices);
        *g = Grid{};
    }
    for (auto& [k, p] : graphics_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    graphics_.clear();
    for (VkPipeline* p : {&rows_, &columns_, &derivatives_}) {
        if (*p) vkDestroyPipeline(device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (repeat_) vkDestroySampler(device, repeat_, nullptr);
    if (clamp_) vkDestroySampler(device, clamp_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    repeat_ = clamp_ = VK_NULL_HANDLE;
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Water::beginFrame(uint32_t frameIndex) {
    FramePools& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
    f.pool = 0;
    f.phase = 0;
}

VkDescriptorSet Water::writeSet(uint32_t frameIndex, VkBuffer uniform, VkDeviceSize offset, VkImageView storage, VkBuffer amplitudes, VkBuffer rows,
                                VkImageView displacement, VkImageView derivatives, VkImageView color, VkImageView depth, VkBuffer phases) {
    FramePools& f = frames_[frameIndex];
    VkDescriptorSet set = VK_NULL_HANDLE;
    for (;;) {
        if (f.pool == f.pools.size()) {
            VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool * 3},
                                             {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 4}};
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            ci.maxSets = kSetsPerPool;
            ci.poolSizeCount = 4;
            ci.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(ctx_->device(), &ci, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
            f.pools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = f.pools[f.pool];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout_;
        const VkResult r = vkAllocateDescriptorSets(ctx_->device(), &ai, &set);
        if (r == VK_SUCCESS) break;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) return VK_NULL_HANDLE;
        ++f.pool;
    }
    const VkBuffer dummyBuffer = post_->dummyBuffer_.buffer;
    const VkImageView dummyImage = post_->dummySampled_.view;
    VkDescriptorBufferInfo ub{uniform, offset, VK_WHOLE_SIZE};
    ub.range = sizeof(WaterParams);
    VkDescriptorImageInfo st{VK_NULL_HANDLE, storage ? storage : post_->dummyStorage_.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo b2{amplitudes ? amplitudes : dummyBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo b3{rows ? rows : dummyBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo b8{phases ? phases : dummyBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo images[4] = {
        {VK_NULL_HANDLE, displacement ? displacement : dummyImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, derivatives ? derivatives : dummyImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, color ? color : dummyImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, depth ? depth : dummyImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet w[9]{};
    for (uint32_t i = 0; i < 9; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &ub;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[1].pImageInfo = &st;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[2].pBufferInfo = &b2;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[3].pBufferInfo = &b3;
    for (uint32_t i = 4; i < 8; ++i) {
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &images[i - 4];
    }
    w[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[8].pBufferInfo = &b8;
    vkUpdateDescriptorSets(ctx_->device(), 9, w, 0, nullptr);
    return set;
}

Water::Spectrum* Water::spectrumFor(const WaterSpectrum& key) {
    for (auto& s : spectra_)
        if (s->key == key) return s.get();
    // at most 4 kept: the least recently used goes
    if (spectra_.size() >= 4) {
        auto oldest = std::min_element(spectra_.begin(), spectra_.end(), [](const auto& a, const auto& b) { return a->lastUsed < b->lastUsed; });
        Spectrum& s = **oldest;
        destroyBuffer(s.amplitudes);
        destroyBuffer(s.rows);
        destroyArray(s.displacement);
        destroyArray(s.derivatives);
        spectra_.erase(oldest);
    }
    auto s = std::make_unique<Spectrum>();
    s->key = key;
    s->simulation = WaterSimulation::get(key);
    if (!createBuffer(s->amplitudes, kModes * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) ||
        !createBuffer(s->rows, kModes * 3 * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false) || !createArray(s->displacement, kBands) ||
        !createArray(s->derivatives, kBands)) {
        logError("water: cannot create the wave maps");
        destroyBuffer(s->amplitudes);
        destroyBuffer(s->rows);
        destroyArray(s->displacement);
        destroyArray(s->derivatives);
        return nullptr;
    }
    // h0(k) and h0(-k): the CPU simulation's own amplitudes
    auto* out = static_cast<float*>(s->amplitudes.mapped);
    for (uint32_t b = 0; b < kBands; ++b) {
        const auto& h0 = s->simulation->amplitudes(b);
        for (uint32_t m = 0; m < kN; ++m)
            for (uint32_t n = 0; n < kN; ++n) {
                const std::complex<float> a = h0[size_t{m} * kN + n], minus = h0[size_t{(kN - m) % kN} * kN + (kN - n) % kN];
                float* v = out + ((size_t{b} * kN + m) * kN + n) * 4;
                v[0] = a.real();
                v[1] = a.imag();
                v[2] = minus.real();
                v[3] = minus.imag();
            }
    }
    vmaFlushAllocation(ctx_->allocator(), s->amplitudes.allocation, 0, VK_WHOLE_SIZE);
    spectra_.push_back(std::move(s));
    return spectra_.back().get();
}

// ================================================================================== the frame

bool Water::record(const Inputs& in) {
    draws_.clear();
    underwater_ = -1;
    if (!ready_ || !in.graph || !in.waters || in.waters->empty()) return false;
    ME_PROFILE_SCOPE("Render: water");
    RenderGraph& g = *in.graph;
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);
    frameIndex_ = in.frameIndex;
    frameSet_ = in.frameSet;
    frameOffset_ = in.frameOffset;
    reads_ = in.reads;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const uint32_t bandCount = quality.waterQuality == 0 ? 2u : kBands;
    gridLevel_ = quality.waterQuality >= 2 ? 1u : 0u;
    const uint64_t frame = ctx_->frameNumber();
    FramePools& fp = frames_[in.frameIndex];
    float bestUnderwater = 1e30f;
    for (auto& sp : spectra_) sp->frameDisplacement = sp->frameDerivatives = RGTexture{};  // handles of another graph

    for (const SceneWater& w : *in.waters) {
        if (draws_.size() >= 16) break;
        const WaterSurface& s = w.surface;
        const WaterSpectrum key = WaterSpectrum::of(s);
        Spectrum* spectrum = spectrumFor(key);
        if (!spectrum) continue;
        spectrum->lastUsed = frame;
        // ---- the waves of this spectrum at this time (once per view and spectrum)
        if (!spectrum->frameDisplacement) {
            if (fp.phase == fp.phases.size()) {
                fp.phases.emplace_back();
                if (!createBuffer(fp.phases.back(), kModes * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true)) {
                    fp.phases.pop_back();
                    continue;
                }
            }
            Buffer& phases = fp.phases[fp.phase++];
            auto* e = static_cast<float*>(phases.mapped);
            for (uint32_t b = 0; b < kBands; ++b) {
                const double dk = 6.283185307179586 / spectrum->simulation->patchSize(b);
                for (uint32_t m = 0; m < kN; ++m)
                    for (uint32_t n = 0; n < kN; ++n) {
                        const double kx = dk * (static_cast<double>(n) - kN / 2.0), kz = dk * (static_cast<double>(m) - kN / 2.0);
                        const double phase = std::sqrt(WaterSimulation::kGravity * std::sqrt(kx * kx + kz * kz)) * in.time;
                        float* v = e + ((size_t{b} * kN + m) * kN + n) * 2;
                        v[0] = static_cast<float>(std::cos(phase));
                        v[1] = static_cast<float>(std::sin(phase));
                    }
            }
            vmaFlushAllocation(ctx_->allocator(), phases.allocation, 0, VK_WHOLE_SIZE);
            const float fftParams[4] = {static_cast<float>(kBands), spectrum->simulation->patchSize(0), spectrum->simulation->patchSize(1),
                                        spectrum->simulation->patchSize(2)};
            VkBuffer fb;
            VkDeviceSize fo;
            if (!post_->uploadParams(in.frameIndex, fftParams, sizeof(fftParams), fb, fo)) continue;
            auto import = [&](const char* name, const ImageArray& a) {
                RGImportedTexture t;
                t.image = a.image;
                t.view = a.view;
                t.layout = VK_IMAGE_LAYOUT_UNDEFINED;  // rewritten
                t.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                t.finalStages = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                return g.importTexture(name, {kN, kN, kHdr, kBands}, t);
            };
            const RGTexture displacement = import("Water Displacement", spectrum->displacement);
            const RGTexture derivatives = import("Water Derivatives", spectrum->derivatives);
            RGImportedBuffer rb;
            rb.buffer = spectrum->rows.buffer;
            rb.size = kModes * 3 * 8;
            const RGBuffer rowsBuffer = g.importBuffer("Water Rows", rb);
            const VkBuffer amplitudes = spectrum->amplitudes.buffer, phaseBuffer = phases.buffer;
            const VkPipelineLayout layout = layout_;
            const VkPipeline rowsPipe = rows_, columnsPipe = columns_, derivativesPipe = derivatives_;
            const uint32_t frameIndex = in.frameIndex;
            Water* self = this;
            auto bindCompute = [layout](VkCommandBuffer cmd, VkDescriptorSet set) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 1, &set, 0, nullptr);
            };
            g.addPass("Water Spectrum", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(rowsBuffer, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    VkDescriptorSet set = self->writeSet(frameIndex, fb, fo, VK_NULL_HANDLE, amplitudes, c.buffer(rowsBuffer), VK_NULL_HANDLE,
                                                         VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, phaseBuffer);
                    if (!set) return;
                    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rowsPipe);
                    bindCompute(c.cmd, set);
                    vkCmdDispatch(c.cmd, kN / 8, kN / 8, kBands);
                };
            });
            g.addPass("Water Waves", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(rowsBuffer, RGUsage::StorageRead);
                b.write(displacement, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    VkDescriptorSet set = self->writeSet(frameIndex, fb, fo, c.view(displacement), amplitudes, c.buffer(rowsBuffer), VK_NULL_HANDLE,
                                                         VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, phaseBuffer);
                    if (!set) return;
                    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, columnsPipe);
                    bindCompute(c.cmd, set);
                    vkCmdDispatch(c.cmd, kN / 8, kN / 8, kBands);
                };
            });
            g.addPass("Water Slopes", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(displacement);
                b.write(derivatives, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    VkDescriptorSet set = self->writeSet(frameIndex, fb, fo, c.view(derivatives), amplitudes, c.buffer(rowsBuffer), c.view(displacement),
                                                         VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, phaseBuffer);
                    if (!set) return;
                    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, derivativesPipe);
                    bindCompute(c.cmd, set);
                    vkCmdDispatch(c.cmd, kN / 8, kN / 8, kBands);
                };
            });
            spectrum->frameDisplacement = displacement;
            spectrum->frameDerivatives = derivatives;
            spectrum->valid = true;
        }

        // ---- the surface's parameters
        const bool ocean = s.type == static_cast<uint32_t>(WaterType::Ocean);
        WaterParams p{};
        set4(p.transform, w.position.x, w.position.y, w.position.z, w.yaw);
        set4(p.extent, std::abs(s.size.x) * 0.5f, std::abs(s.size.y), std::abs(s.size.z) * 0.5f, ocean ? 0.0f : 1.0f);
        set4(p.waves, std::max(s.amplitude, 0.0f), std::max(s.choppiness, 0.0f), static_cast<float>(std::fmod(s.currentSpeed * in.time, 1.0e5)), 3.0f);
        set4(p.bands, spectrum->simulation->patchSize(0), spectrum->simulation->patchSize(1), spectrum->simulation->patchSize(2),
             static_cast<float>(bandCount));
        set4(p.color, srgbChannel(s.scatteringColor, 0), srgbChannel(s.scatteringColor, 1), srgbChannel(s.scatteringColor, 2),
             std::max(s.absorptionDistance, 0.05f));
        set4(p.looks, std::clamp(s.smoothness, 0.0f, 1.0f), std::clamp(s.refraction, 0.0f, 1.0f), std::clamp(s.foam, 0.0f, 1.0f),
             std::max(s.shoreFoam, 0.0f));
        // under this water? (the CPU simulation: the same waves)
        bool under = false;
        {
            const Vec3 d = in.cameraPosition - w.position;
            const Vec3 right{std::cos(w.yaw), 0.0f, -std::sin(w.yaw)}, back{std::sin(w.yaw), 0.0f, std::cos(w.yaw)};
            const float lx = ocean ? in.cameraPosition.x : d.x * right.x + d.z * right.z;
            const float lz = ocean ? in.cameraPosition.z : d.x * back.x + d.z * back.z;
            const bool inside = ocean || (std::abs(lx) < std::abs(s.size.x) * 0.5f && std::abs(lz) < std::abs(s.size.z) * 0.5f &&
                                          in.cameraPosition.y > w.position.y - std::abs(s.size.y));
            if (inside && in.cameraPosition.y < w.position.y + 50.0f) {
                const float amplitude = std::max(s.amplitude, 0.0f) * waterEdgeFade(s, lx, lz);
                const float flow = ocean ? 0.0f : static_cast<float>(s.currentSpeed * in.time);
                const float h = w.position.y + spectrum->simulation->height(lx, lz + flow, in.time, std::max(s.choppiness, 0.0f), amplitude);
                // lakes and rivers win over the ocean (smaller first)
                const float size = ocean ? 1e20f : std::abs(s.size.x * s.size.z);
                if (in.cameraPosition.y < h && size < bestUnderwater) {
                    under = true;
                    bestUnderwater = size;
                }
            }
        }
        set4(p.misc, quality.waterQuality >= 2 ? std::clamp(s.caustics, 0.0f, 1.0f) : 0.0f, std::min(in.farPlane * 0.9f, 6000.0f), 0.0f,
             in.reflections ? 1.0f : 0.0f);
        set4(p.camera, in.cameraPosition.x, 0.0f, in.cameraPosition.z);
        set4(p.size, static_cast<float>(in.width), static_cast<float>(in.height), 1.0f / std::max(in.width, 1u), 1.0f / std::max(in.height, 1u));
        if (under) underwater_ = static_cast<int>(draws_.size());  // the smallest water the camera is in
        Draw draw;
        draw.spectrum = spectrum;
        draw.ocean = ocean;
        if (under) p.misc[2] = 1.0f;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), draw.uniform, draw.offset)) continue;
        draws_.push_back(draw);
    }
    return !draws_.empty();
}

// ================================================================================== drawing

VkPipeline Water::surfacePipeline(VkFormat color, VkFormat depth) {
    const uint64_t key = (uint64_t{1} << 48) | (uint64_t{static_cast<uint32_t>(color)} << 16) | static_cast<uint32_t>(depth);
    if (auto it = graphics_.find(key); it != graphics_.end()) return it->second;
    VkShaderModule vs = post_->module("water.vsWater"), ps = post_->module("water.psWater");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsWater";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psWater";
        VkVertexInputBindingDescription binding{0, 8, VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32_SFLOAT, 0};
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = 1;
        vertexInput.pVertexAttributeDescriptions = &attribute;
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;  // seen from below too
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &color;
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
    }
    graphics_[key] = pipeline;
    return pipeline;
}

VkPipeline Water::underwaterPipeline(VkFormat color) {
    const uint64_t key = (uint64_t{2} << 48) | static_cast<uint32_t>(color);
    if (auto it = graphics_.find(key); it != graphics_.end()) return it->second;
    VkShaderModule vs = post_->module("water.vsUnderwater"), ps = post_->module("water.psUnderwater");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsUnderwater";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psUnderwater";
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &color;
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
    }
    graphics_[key] = pipeline;
    return pipeline;
}

void Water::recordSurfaces(RenderGraph& g, RGTexture color, RGTexture depth) {
    if (draws_.empty() || !color || !depth || !frameSet_ || !frameOffset_) return;
    const VkPipeline pipeline = surfacePipeline(g.desc(color).format, g.desc(depth).format);
    if (!pipeline) return;
    // what is behind the water: a copy of the camera color and depth
    const RGTextureDesc colorDesc = g.desc(color), depthDesc = g.desc(depth);
    const RGTexture colorCopy = g.createTexture("Water Background", colorDesc);
    const RGTexture depthCopy = g.createTexture("Water Background Depth", depthDesc);
    g.addPass("Water Background", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(color, RGUsage::TransferSrc);
        b.read(depth, RGUsage::TransferSrc);
        b.write(colorCopy, RGUsage::TransferDst);
        b.write(depthCopy, RGUsage::TransferDst);
        return [=](RGContext& c) {
            VkImageCopy copy{};
            copy.extent = {colorDesc.width, colorDesc.height, 1};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            vkCmdCopyImage(c.cmd, c.image(color), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.image(colorCopy), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            copy.extent = {depthDesc.width, depthDesc.height, 1};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            vkCmdCopyImage(c.cmd, c.image(depth), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.image(depthCopy), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        };
    });
    const std::vector<Draw> draws = draws_;
    const uint32_t frameIndex = frameIndex_;
    const VkDescriptorSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const VkPipelineLayout layout = layout_;
    const Grid& oceanGrid = oceanGrid_[gridLevel_];
    const Grid& localGrid = localGrid_;
    const auto reads = reads_;
    Water* self = this;
    g.addPass("Water", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(colorCopy);
        b.read(depthCopy);
        for (const Draw& d : draws) {
            b.read(d.spectrum->frameDisplacement);
            b.read(d.spectrum->frameDerivatives);
        }
        b.setColor(0, color, RGLoad::Load);
        b.setDepth(depth, RGLoad::Load, 1.0f, true);
        std::vector<std::pair<RGTexture, RGTexture>> maps;
        for (const Draw& d : draws) maps.emplace_back(d.spectrum->frameDisplacement, d.spectrum->frameDerivatives);
        return [=](RGContext& c) {
            if (!*frameSet) return;
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            for (size_t i = 0; i < draws.size(); ++i) {
                const Draw& d = draws[i];
                VkDescriptorSet set = self->writeSet(frameIndex, d.uniform, d.offset, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                                     c.view(maps[i].first), c.view(maps[i].second), c.view(colorCopy), c.view(depthCopy), VK_NULL_HANDLE);
                if (!set) continue;
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                VkDescriptorSet sets[2] = {*frameSet, set};
                vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 2, dynamicOffsets);
                const Grid& grid = d.ocean ? oceanGrid : localGrid;
                const VkDeviceSize zero = 0;
                vkCmdBindVertexBuffers(c.cmd, 0, 1, &grid.vertices.buffer, &zero);
                vkCmdBindIndexBuffer(c.cmd, grid.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(c.cmd, grid.indexCount, 1, 0, 0, 0);
            }
        };
    });
}

void Water::recordUnderwater(RenderGraph& g, RGTexture color, RGTexture depth) {
    if (underwater_ < 0 || underwater_ >= static_cast<int>(draws_.size()) || !color || !depth || !frameSet_ || !frameOffset_) return;
    const VkPipeline pipeline = underwaterPipeline(g.desc(color).format);
    if (!pipeline) return;
    const Draw d = draws_[static_cast<size_t>(underwater_)];
    const uint32_t frameIndex = frameIndex_;
    const VkDescriptorSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const VkPipelineLayout layout = layout_;
    const auto reads = reads_;
    Water* self = this;
    g.addPass("Underwater", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=](RGContext& c) {
            if (!*frameSet) return;
            VkDescriptorSet set = self->writeSet(frameIndex, d.uniform, d.offset, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                                 VK_NULL_HANDLE, VK_NULL_HANDLE, c.view(depth), VK_NULL_HANDLE);
            if (!set) return;
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            VkDescriptorSet sets[2] = {*frameSet, set};
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 2, dynamicOffsets);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
