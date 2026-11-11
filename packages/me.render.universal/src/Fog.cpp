#include "Fog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr VkFormat kHdr = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint32_t kSetsPerPool = 16;

// Must match FogParams in shaders/lib/me_fog_params.slang.
struct FogParams {
    float grid[4];
    float prevCamera[4];
    float prevViewProj[16];
    float scatter[4];
    float mult[4];
    float noise[4];
    float wind[4];
    float prevForward[4];
};
static_assert(sizeof(FogParams) == 11 * 16);

// Must match FogVolume (std430).
struct FogVolumeGpu {
    float worldToLocal[12];
    float halfSize[4];
    float albedoExtinction[4];
    float noise[4];
    float scroll[4];
};
static_assert(sizeof(FogVolumeGpu) == 112);

float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

}  // namespace

bool Fog::init(VulkanContext& context, PostProcess* post, VkDescriptorSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    bindVulkan(context);
    VkDevice device = ctx_->device();
    // the placeholder: no fog (in-scattering 0, transmittance 1)
    if (!createVolume(dummy_, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        if (error) *error = "fog placeholder";
        return false;
    }
    const VkImage dummy = dummy_.image;
    ctx_->immediate([&](VkCommandBuffer cmd) {
        VulkanContext::imageBarrier(cmd, dummy, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearColorValue value{};
        value.float32[3] = 1.0f;
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, dummy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
        VulkanContext::imageBarrier(cmd, dummy, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &si, nullptr, &sampler_) != VK_SUCCESS) {
        if (error) *error = "fog sampler";
        return false;
    }
    const VkShaderStageFlags stages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[4]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &sampler_};
    b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 4;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(device, &lci, nullptr, &setLayout_) != VK_SUCCESS) {
        if (error) *error = "fog descriptor set layout";
        return false;
    }
    VkDescriptorSetLayout sets[2] = {frameSetLayout, setLayout_};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    if (vkCreatePipelineLayout(device, &pli, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "fog pipeline layout";
        return false;
    }
    auto compute = [&](const char* entry, const char* name) {
        VkShaderModule module = post_->module(entry);
        if (!module) return VkPipeline{VK_NULL_HANDLE};
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = name;
        ci.layout = layout_;
        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &p) != VK_SUCCESS) return VkPipeline{VK_NULL_HANDLE};
        return p;
    };
    inject_ = compute("fog.csInject", "csInject");
    integrate_ = compute("fog.csIntegrate", "csIntegrate");
    if (!inject_ || !integrate_) {
        if (error) *error = "fog shaders (fog.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

bool Fog::createVolume(Volume3D& v, uint32_t x, uint32_t y, uint32_t z, VkImageUsageFlags usage) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_3D;
    ici.format = kHdr;
    ici.extent = {x, y, z};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &v.image, &v.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = v.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_3D;
    vci.format = kHdr;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(ctx_->device(), &vci, nullptr, &v.view) == VK_SUCCESS;
}

void Fog::destroyVolume(Volume3D& v) {
    if (!v.image) return;
    Volume3D old = v;
    v = Volume3D{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        if (old.view) vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

void Fog::destroyTarget(TargetState& t) {
    destroyVolume(t.scatter[0]);
    destroyVolume(t.scatter[1]);
    destroyVolume(t.integrated);
    t = TargetState{};
}

void Fog::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void Fog::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device, p, nullptr);
        f.pools.clear();
        if (f.volumes.buffer) vmaDestroyBuffer(ctx_->allocator(), f.volumes.buffer, f.volumes.allocation);
        f = FrameResources{};
    }
    for (auto& [k, p] : apply_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    apply_.clear();
    if (inject_) vkDestroyPipeline(device, inject_, nullptr);
    if (integrate_) vkDestroyPipeline(device, integrate_, nullptr);
    inject_ = integrate_ = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (sampler_) vkDestroySampler(device, sampler_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    if (dummy_.view) vkDestroyImageView(device, dummy_.view, nullptr);
    if (dummy_.image) vmaDestroyImage(ctx_->allocator(), dummy_.image, dummy_.allocation);
    dummy_ = Volume3D{};
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Fog::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
    f.pool = 0;
}

VkDescriptorSet Fog::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        if (f.pool == f.pools.size()) {
            VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool}};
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
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkResult r = vkAllocateDescriptorSets(ctx_->device(), &ai, &set);
        if (r == VK_SUCCESS) return set;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) return VK_NULL_HANDLE;
        ++f.pool;
    }
}

void Fog::writeSet(VkDescriptorSet set, VkBuffer uniform, VkDeviceSize offset, VkImageView storage, VkImageView sampled,
                   VkImageLayout sampledLayout, VkBuffer volumes) {
    VkDescriptorBufferInfo ub{uniform, offset, sizeof(FogParams)};
    VkDescriptorImageInfo st{VK_NULL_HANDLE, storage ? storage : post_->dummyStorage_.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo sa{VK_NULL_HANDLE, sampled ? sampled : dummy_.view, sampled ? sampledLayout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo vb{volumes ? volumes : post_->dummyBuffer_.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &ub;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[1].pImageInfo = &st;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[2].pImageInfo = &sa;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[3].pBufferInfo = &vb;
    vkUpdateDescriptorSets(ctx_->device(), 4, w, 0, nullptr);
}

VkImageView Fog::volumeView(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.active) return dummy_.view;
    return it->second.integrated.view;
}

// ================================================================================== the frame

bool Fog::record(const Inputs& in) {
    std::memset(frameData_, 0, sizeof(frameData_));
    frameVolume_ = {};
    frameTarget_ = in.target;
    if (!ready_ || !in.graph || !in.env || !in.env->fog.enabled) {
        if (auto it = targets_.find(in.target); it != targets_.end()) it->second.active = false;
        return false;
    }
    ME_PROFILE_SCOPE("Render: fog");
    const FogSettings& f = in.env->fog;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    TargetState& t = targets_[in.target];
    t.active = false;

    // ---- frame data: the analytic fog (and where the volume is)
    float* fd = frameData_;
    fd[0] = 1.0f;
    fd[1] = 1.0f / std::max(f.meanFreePath, 0.01f);
    fd[2] = f.baseHeight;
    fd[3] = std::max(f.maxHeight - f.baseHeight, 0.01f);
    if (f.colorMode == static_cast<int32_t>(FogColorMode::Constant)) {
        const float k = std::max(f.colorIntensity, 0.0f) * in.preExposure;
        fd[4] = f.color[0] * k;
        fd[5] = f.color[1] * k;
        fd[6] = f.color[2] * k;
        fd[7] = 1.0f;
    } else {
        fd[4] = f.tint[0];
        fd[5] = f.tint[1];
        fd[6] = f.tint[2];
        fd[7] = 0.0f;
    }
    const float maxDistance = std::max(f.maxDistance, 0.1f);
    fd[8] = maxDistance;
    const bool volumetric = f.volumetric && quality.volumetricFog && in.width > 0 && in.height > 0 && in.frameSet && in.frameOffset;
    if (!volumetric) {
        t.historyValid = false;
        return true;
    }

    // ---- the froxel grid
    const uint32_t tile = quality.fogTileSize <= 8 ? 8u : 16u;
    const uint32_t gx = (in.width + tile - 1) / tile, gy = (in.height + tile - 1) / tile;
    const uint32_t slices = std::clamp<uint32_t>(quality.fogSlices, 16, 256);
    if (t.gx != gx || t.gy != gy || t.slices != slices || !t.integrated.image) {
        destroyVolume(t.scatter[0]);
        destroyVolume(t.scatter[1]);
        destroyVolume(t.integrated);
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!createVolume(t.scatter[0], gx, gy, slices, usage) || !createVolume(t.scatter[1], gx, gy, slices, usage) ||
            !createVolume(t.integrated, gx, gy, slices, usage)) {
            logError("fog: cannot create the froxel volume ({} x {} x {})", gx, gy, slices);
            destroyTarget(t);
            return true;
        }
        t.gx = gx;
        t.gy = gy;
        t.slices = slices;
        t.historyValid = false;
        t.integratedValid = false;
    }
    const float distance = std::min(std::max(f.volumetricDistance, 1.0f), maxDistance);
    fd[9] = distance;
    fd[10] = 1.0f + 2.0f * std::clamp(f.sliceDistribution, 0.0f, 1.0f);
    fd[11] = static_cast<float>(slices);
    fd[12] = static_cast<float>(in.width) / static_cast<float>(gx * tile);
    fd[13] = static_cast<float>(in.height) / static_cast<float>(gy * tile);

    RenderGraph& g = *in.graph;
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);
    FrameResources& fr = frames_[in.frameIndex];

    // ---- local fog volumes
    uint32_t volumeCount = 0;
    if (in.volumes && !in.volumes->empty()) {
        if (!fr.volumes.buffer &&
            !post_->createBuffer(fr.volumes, kMaxVolumes * sizeof(FogVolumeGpu), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true))
            return true;
        auto* out = static_cast<FogVolumeGpu*>(fr.volumes.mapped);
        for (const SceneFogVolume& v : *in.volumes) {
            if (volumeCount >= kMaxVolumes) break;
            FogVolumeGpu gv{};
            const Vec3 axes[3] = {v.right, v.up, v.forward};
            for (int r = 0; r < 3; ++r) {
                gv.worldToLocal[r * 4 + 0] = axes[r].x;
                gv.worldToLocal[r * 4 + 1] = axes[r].y;
                gv.worldToLocal[r * 4 + 2] = axes[r].z;
                gv.worldToLocal[r * 4 + 3] = -(axes[r].x * v.position.x + axes[r].y * v.position.y + axes[r].z * v.position.z);
            }
            gv.halfSize[0] = std::abs(v.size.x) * 0.5f;
            gv.halfSize[1] = std::abs(v.size.y) * 0.5f;
            gv.halfSize[2] = std::abs(v.size.z) * 0.5f;
            gv.halfSize[3] = std::max(v.blendDistance, 0.0f);
            for (int c = 0; c < 3; ++c) gv.albedoExtinction[c] = v.albedo[c];
            gv.albedoExtinction[3] = 1.0f / std::max(v.meanFreePath, 0.01f);
            gv.noise[0] = std::clamp(v.noiseIntensity, 0.0f, 1.0f);
            gv.noise[1] = 1.0f / std::max(v.noiseScale, 0.01f);
            gv.scroll[0] = v.noiseScroll.x;
            gv.scroll[1] = v.noiseScroll.y;
            gv.scroll[2] = v.noiseScroll.z;
            out[volumeCount++] = gv;
        }
        vmaFlushAllocation(ctx_->allocator(), fr.volumes.allocation, 0, volumeCount * sizeof(FogVolumeGpu));
    }

    // ---- parameters
    FogParams p{};
    const uint32_t jitterIndex = t.frame++ % 16 + 1;
    p.grid[0] = static_cast<float>(gx);
    p.grid[1] = static_cast<float>(gy);
    p.grid[2] = static_cast<float>(slices);
    p.grid[3] = halton(jitterIndex, 2) - 0.5f;
    const bool history = t.historyValid && f.temporalBlend > 0.0f && t.prevPreExposure > 0.0f;
    const Mat4& prev = history ? t.prevViewProj : in.viewProj;
    std::memcpy(p.prevViewProj, &prev.m[0][0], sizeof(p.prevViewProj));
    p.prevCamera[0] = t.prevCamera.x;
    p.prevCamera[1] = t.prevCamera.y;
    p.prevCamera[2] = t.prevCamera.z;
    p.prevCamera[3] = t.prevOrthographic ? 1.0f : 0.0f;
    p.prevForward[0] = t.prevForward.x;
    p.prevForward[1] = t.prevForward.y;
    p.prevForward[2] = t.prevForward.z;
    for (int c = 0; c < 3; ++c) p.scatter[c] = std::clamp(f.albedo[static_cast<size_t>(c)], 0.0f, 1.0f);
    p.scatter[3] = std::clamp(f.anisotropy, -0.95f, 0.95f);
    p.mult[0] = std::max(f.sunIntensity, 0.0f);
    p.mult[1] = std::max(f.lightsIntensity, 0.0f);
    p.mult[2] = std::max(f.ambientIntensity, 0.0f);
    p.mult[3] = history ? std::clamp(f.temporalBlend, 0.0f, 0.98f) : 0.0f;
    p.noise[0] = std::clamp(f.noiseIntensity, 0.0f, 1.0f);
    p.noise[1] = 1.0f / std::max(f.noiseScale, 0.01f);
    p.noise[2] = in.time;
    p.noise[3] = static_cast<float>(volumeCount);
    p.wind[0] = f.wind[0];
    p.wind[1] = f.wind[1];
    p.wind[2] = f.wind[2];
    p.wind[3] = history ? in.preExposure / t.prevPreExposure : 1.0f;
    VkBuffer ub = VK_NULL_HANDLE;
    VkDeviceSize uo = 0;
    if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), ub, uo)) return true;

    // ---- the passes
    const uint32_t cur = t.current, prv = 1 - t.current;
    t.current = prv;  // next frame writes the other one
    auto import = [&](const char* name, const Volume3D& v, bool valid) {
        RGImportedTexture s;
        s.image = v.image;
        s.view = v.view;
        s.layout = valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        s.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        s.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        s.finalStages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        return g.importTexture(name, {gx, gy, kHdr}, s);
    };
    const RGTexture froxels = import("Fog Froxels", t.scatter[cur], false);
    const RGTexture historyTex = history ? import("Fog History", t.scatter[prv], true) : RGTexture{};
    const RGTexture integrated = import("Fog Volume", t.integrated, t.integratedValid);
    const VkBuffer volumesBuffer = volumeCount ? fr.volumes.buffer : VK_NULL_HANDLE;
    const VkDescriptorSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    const uint32_t frameIndex = in.frameIndex;
    const VkPipelineLayout layout = layout_;
    const VkPipeline inject = inject_, integratePipe = integrate_;
    auto bindSets = [this, frameSet, frameOffset, frameIndex, layout](VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkImageView storage,
                                                                        VkImageView sampled, VkImageLayout sampledLayout, VkBuffer volumes) {
        VkDescriptorSet set = allocateSet(frameIndex);
        if (!set || !*frameSet) return false;
        writeSet(set, buffer, offset, storage, sampled, sampledLayout, volumes);
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        VkDescriptorSet sets[2] = {*frameSet, set};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 2, sets, 2, dynamicOffsets);
        return true;
    };
    const auto reads = in.reads;
    g.addPass("Fog Inject", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        if (historyTex) b.read(historyTex);
        b.write(froxels, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, inject);
            if (!bindSets(c.cmd, ub, uo, c.view(froxels), historyTex ? c.view(historyTex) : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          volumesBuffer))
                return;
            vkCmdDispatch(c.cmd, (gx + 7) / 8, (gy + 7) / 8, slices);
        };
    });
    g.addPass("Fog Integrate", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(froxels);
        b.write(integrated, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, integratePipe);
            if (!bindSets(c.cmd, ub, uo, c.view(integrated), c.view(froxels), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE)) return;
            vkCmdDispatch(c.cmd, (gx + 7) / 8, (gy + 7) / 8, 1);
        };
    });
    g.setTexture("FogVolume", integrated);
    frameVolume_ = integrated;
    t.active = true;
    t.integratedValid = true;
    t.historyValid = true;
    t.prevViewProj = in.viewProj;
    t.prevCamera = in.cameraPosition;
    t.prevForward = in.cameraForward;
    t.prevOrthographic = in.orthographic;
    t.prevPreExposure = in.preExposure;
    return true;
}

// ================================================================================== applying it

VkPipeline Fog::applyPipeline(VkFormat color) {
    if (auto it = apply_.find(static_cast<uint32_t>(color)); it != apply_.end()) return it->second;
    VkShaderModule vs = post_->module("fogapply.vsFog"), ps = post_->module("fogapply.psFog");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsFog";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psFog";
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
    apply_[static_cast<uint32_t>(color)] = pipeline;
    return pipeline;
}

void Fog::recordApply(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth, const VkDescriptorSet* frameSet,
                      const size_t* frameOffset) {
    if (!ready_ || frameData_[0] < 0.5f || !color || !depth || !frameSet || !frameOffset) return;
    const VkPipeline pipeline = applyPipeline(g.desc(color).format);
    if (!pipeline) return;
    VkBuffer ub = VK_NULL_HANDLE;
    VkDeviceSize uo = 0;
    const FogParams p{};
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture volume = frameVolume_;
    const VkPipelineLayout layout = layout_;
    g.addPass("Fog", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (volume) b.read(volume);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set || !*frameSet) return;
            writeSet(set, ub, uo, VK_NULL_HANDLE, c.view(depth), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE);
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            VkDescriptorSet sets[2] = {*frameSet, set};
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 2, dynamicOffsets);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
