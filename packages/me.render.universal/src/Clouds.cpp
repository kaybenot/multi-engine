#include "Clouds.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr VkFormat kHdr = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint32_t kSetsPerPool = 16;
constexpr float kPi = 3.14159265358979f;

// Must match CloudParams in shaders/clouds.slang.
struct CloudParams {
    float shell[4], shape[4], wind[4], light[4], weather[4], layer[4], layerTint[4], layerWind[4], size[4];
    float prevViewProj[16];
    float shadow[4], misc[4];
};
static_assert(sizeof(CloudParams) == 15 * 16);

float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

}  // namespace

bool Clouds::createImage(Image& out, VkImageType type, VkFormat format, uint32_t x, uint32_t y, uint32_t z, VkImageUsageFlags usage) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = type;
    ici.format = format;
    ici.extent = {x, y, z};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &out.image, &out.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(ctx_->device(), &vci, nullptr, &out.view) == VK_SUCCESS;
}

void Clouds::destroyImage(Image& image) {
    if (!image.image) return;
    Image old = image;
    image = Image{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        if (old.view) vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

bool Clouds::init(VulkanContext& context, PostProcess* post, VkDescriptorSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    bindVulkan(context);
    VkDevice device = ctx_->device();
    // the placeholder shadow map: no shadow (and a 1x1 2D texture for unused bindings)
    if (!createImage(dummyShadow_, VK_IMAGE_TYPE_2D, kHdr, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !createImage(dummy2D_, VK_IMAGE_TYPE_2D, kHdr, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        if (error) *error = "cloud placeholders";
        return false;
    }
    ctx_->immediate([&](VkCommandBuffer cmd) {
        for (VkImage image : {dummyShadow_.image, dummy2D_.image}) {
            VulkanContext::imageBarrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkClearColorValue value{};
            value.float32[0] = value.float32[1] = value.float32[2] = value.float32[3] = 1.0f;
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
            VulkanContext::imageBarrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }
    });
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSamplerCreateInfo ci = si;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &si, nullptr, &repeat_) != VK_SUCCESS || vkCreateSampler(device, &ci, nullptr, &clamp_) != VK_SUCCESS) {
        if (error) *error = "cloud samplers";
        return false;
    }
    const VkShaderStageFlags stages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[8]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
    for (uint32_t i = 2; i <= 4; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &repeat_};
    for (uint32_t i = 5; i <= 6; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &clamp_};
    b[7] = {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 8;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(device, &lci, nullptr, &setLayout_) != VK_SUCCESS) {
        if (error) *error = "cloud descriptor set layout";
        return false;
    }
    VkDescriptorSetLayout sets[2] = {frameSetLayout, setLayout_};
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device, &pli, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "cloud pipeline layout";
        return false;
    }
    if (!generateNoise()) {
        if (error) *error = "cloud noise (cloudnoise.*.spv)";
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
    march_ = compute("clouds.csClouds", "csClouds");
    shadows_ = compute("clouds.csCloudShadows", "csCloudShadows");
    ambient_ = compute("clouds.csCloudAmbient", "csCloudAmbient");
    if (!march_ || !shadows_ || !ambient_) {
        if (error) *error = "cloud shaders (clouds.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

// The tileable noise textures, once (they never change).
bool Clouds::generateNoise() {
    VkDevice device = ctx_->device();
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!createImage(shape_, VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, kShapeSize, kShapeSize, kShapeSize, usage) ||
        !createImage(detail_, VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, kDetailSize, kDetailSize, kDetailSize, usage))
        return false;
    VkShaderModule shapeModule = post_->module("cloudnoise.csShapeNoise"), detailModule = post_->module("cloudnoise.csDetailNoise");
    if (!shapeModule || !detailModule) return false;
    VkPipeline pipelines[2] = {};
    const char* names[2] = {"csShapeNoise", "csDetailNoise"};
    VkShaderModule modules[2] = {shapeModule, detailModule};
    for (int i = 0; i < 2; ++i) {
        VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = modules[i];
        cpi.stage.pName = names[i];
        cpi.layout = layout_;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipelines[i]) != VK_SUCCESS) return false;
    }
    // the noise shaders use only binding 1 (and no frame set)
    VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2},
                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 10}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 2;
    pci.poolSizeCount = 4;
    pci.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(device, &pci, nullptr, &pool) != VK_SUCCESS) return false;
    VkDescriptorSet sets[2] = {allocateSetFrom(pool), allocateSetFrom(pool)};
    const Image* targets[2] = {&shape_, &detail_};
    for (int i = 0; i < 2; ++i) {
        VkDescriptorImageInfo info{VK_NULL_HANDLE, targets[i]->view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = sets[i];
        w.dstBinding = 1;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w.pImageInfo = &info;
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
    }
    const bool ok = sets[0] && sets[1];
    if (ok)
        ctx_->immediate([&](VkCommandBuffer cmd) {
            const uint32_t sizesXyz[2] = {kShapeSize, kDetailSize};
            for (int i = 0; i < 2; ++i) {
                VulkanContext::imageBarrier(cmd, targets[i]->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                            VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[i]);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 1, 1, &sets[i], 0, nullptr);
                const float push[4] = {static_cast<float>(sizesXyz[i]), 0, 0, 0};
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, push);
                const uint32_t groups = (sizesXyz[i] + 3) / 4;
                vkCmdDispatch(cmd, groups, groups, groups);
                VulkanContext::imageBarrier(cmd, targets[i]->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                            VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            }
        });
    vkDestroyDescriptorPool(device, pool, nullptr);
    for (VkPipeline p : pipelines) vkDestroyPipeline(device, p, nullptr);
    return ok;
}

void Clouds::destroyTarget(TargetState& t) {
    destroyImage(t.clouds[0]);
    destroyImage(t.clouds[1]);
    destroyImage(t.shadow);
    t = TargetState{};
}

void Clouds::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void Clouds::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device, p, nullptr);
        f = FrameResources{};
    }
    for (auto& [k, p] : apply_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    apply_.clear();
    if (march_) vkDestroyPipeline(device, march_, nullptr);
    if (shadows_) vkDestroyPipeline(device, shadows_, nullptr);
    if (ambient_) vkDestroyPipeline(device, ambient_, nullptr);
    march_ = shadows_ = ambient_ = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (repeat_) vkDestroySampler(device, repeat_, nullptr);
    if (clamp_) vkDestroySampler(device, clamp_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    repeat_ = clamp_ = VK_NULL_HANDLE;
    for (Image* image : {&shape_, &detail_, &dummyShadow_, &dummy2D_}) {
        if (image->view) vkDestroyImageView(device, image->view, nullptr);
        if (image->image) vmaDestroyImage(ctx_->allocator(), image->image, image->allocation);
        *image = Image{};
    }
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Clouds::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
    f.pool = 0;
}

VkDescriptorSet Clouds::allocateSetFrom(VkDescriptorPool pool) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    return vkAllocateDescriptorSets(ctx_->device(), &ai, &set) == VK_SUCCESS ? set : VK_NULL_HANDLE;
}

VkDescriptorSet Clouds::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        if (f.pool == f.pools.size()) {
            VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 5},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool}};
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            ci.maxSets = kSetsPerPool;
            ci.poolSizeCount = 4;
            ci.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(ctx_->device(), &ci, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
            f.pools.push_back(pool);
        }
        VkDescriptorSet set = allocateSetFrom(f.pools[f.pool]);
        if (set) return set;
        ++f.pool;
    }
}

void Clouds::writeSet(VkDescriptorSet set, VkBuffer uniform, VkDeviceSize offset, VkImageView storage, VkImageView weather, VkImageView history,
                      VkImageView depth, VkBuffer harmonics) {
    VkDescriptorBufferInfo hb{harmonics ? harmonics : post_->dummyBuffer_.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo ub{uniform, offset, sizeof(CloudParams)};
    VkDescriptorImageInfo images[6] = {
        {VK_NULL_HANDLE, storage ? storage : post_->dummyStorage_.view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, shape_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, detail_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, weather ? weather : dummy2D_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, history ? history : dummy2D_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, depth ? depth : dummy2D_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet w[8]{};
    for (uint32_t i = 0; i < 8; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                              : i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                       : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (i == 0) w[i].pBufferInfo = &ub;
        else if (i < 7) w[i].pImageInfo = &images[i - 1];
    }
    w[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[7].pBufferInfo = &hb;
    vkUpdateDescriptorSets(ctx_->device(), 8, w, 0, nullptr);
}

VkImageView Clouds::shadowView(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.shadowActive) return dummyShadow_.view;
    return it->second.shadow.view;
}

// ================================================================================== the frame

bool Clouds::record(const Inputs& in) {
    std::memset(frameData_, 0, sizeof(frameData_));
    frameShadow_ = {};
    frameClouds_ = {};
    applyActive_ = false;
    TargetState* state = nullptr;
    if (auto it = targets_.find(in.target); it != targets_.end()) {
        state = &it->second;
        state->shadowActive = false;
    }
    if (!ready_ || !in.graph || !in.env || in.env->sky.type == static_cast<int32_t>(SkyType::None)) return false;
    const EnvironmentSettings& env = *in.env;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const VolumetricCloudsSettings& vc = env.clouds;
    const CloudLayerSettings& cl = env.cloudLayer;
    const bool volumetric = vc.enabled && quality.cloudsQuality > 0 && env.sky.type == static_cast<int32_t>(SkyType::Physical) &&
                            in.width > 0 && in.height > 0 && in.frameSet && in.frameOffset;
    const bool layer = cl.enabled && cl.opacity > 0.0f;
    if (!volumetric && !layer) return false;
    ME_PROFILE_SCOPE("Render: clouds");
    TargetState& t = state ? *state : targets_[in.target];
    RenderGraph& g = *in.graph;
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);

    // ---- parameters
    CloudParams p{};
    const float base = std::max(vc.bottomAltitude, 0.0f), top = base + std::max(vc.thickness, 10.0f);
    set4(p.shell, base, top, std::max(env.physicalSky.planetRadius, 1.0f) * 1000.0f, 0.04f);
    set4(p.shape, std::clamp(vc.coverage, 0.0f, 1.0f), std::max(vc.shapeScale, 0.01f) / 8000.0f, std::clamp(vc.erosion, 0.0f, 1.0f),
         std::max(vc.erosionScale, 0.01f) / 1200.0f);
    const float windAngle = vc.windDirection * kPi / 180.0f, windDistance = vc.windSpeed / 3.6f * in.time;
    // the wind's offset also brings render-space positions back to the world: the clouds stay put when the render origin moves
    set4(p.wind, -std::cos(windAngle) * windDistance + in.renderOrigin.x, -std::sin(windAngle) * windDistance + in.renderOrigin.z,
         std::max(vc.ambientDimmer, 0.0f), std::max(vc.sunDimmer, 0.0f));
    const uint32_t q = std::clamp<uint32_t>(quality.cloudsQuality, 1, 3);
    const uint32_t steps = q == 1 ? 32 : q == 2 ? 48 : 64, lightSteps = q == 1 ? 4 : 6;
    set4(p.light, std::clamp(vc.powderEffect, 0.0f, 1.0f), static_cast<float>(steps), static_cast<float>(lightSteps),
         halton(t.frame++ % 16 + 1, 2));
    set4(p.weather, in.weatherMap ? 1.0f : 0.0f, 1.0f / (std::max(vc.weatherMapSize, 0.1f) * 1000.0f), std::max(vc.density, 0.0f), in.time);
    const float layerAngle = cl.windDirection * kPi / 180.0f, layerDistance = cl.windSpeed / 3.6f * in.time;
    set4(p.layer, std::max(cl.altitude, 100.0f), std::max(cl.scale, 0.01f) / 20000.0f, std::clamp(cl.coverage, 0.0f, 1.0f),
         std::clamp(cl.opacity, 0.0f, 1.0f));
    set4(p.layerTint, cl.tint[0], cl.tint[1], cl.tint[2], layer ? 1.0f : 0.0f);
    set4(p.layerWind, -std::cos(layerAngle) * layerDistance + in.renderOrigin.x, -std::sin(layerAngle) * layerDistance + in.renderOrigin.z,
         volumetric ? 1.0f : 0.0f, 0.0f);
    set4(p.misc, 1.0f, in.layerTexture ? 1.0f : 0.0f, in.cubeScale / std::max(in.preExposure, 1e-30f));

    const VkDescriptorSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    const uint32_t frameIndex = in.frameIndex;
    const VkPipelineLayout layout = layout_;
    const auto reads = in.reads;
    auto bind = [this, frameSet, frameOffset, frameIndex, layout](VkCommandBuffer cmd, VkBuffer ub, VkDeviceSize uo, VkImageView storage,
                                                                  VkImageView weather, VkImageView history) {
        VkDescriptorSet set = allocateSet(frameIndex);
        if (!set || !*frameSet) return false;
        writeSet(set, ub, uo, storage, weather, history, VK_NULL_HANDLE);
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        VkDescriptorSet sets[2] = {*frameSet, set};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 2, sets, 2, dynamicOffsets);
        return true;
    };
    auto importImage = [&](const char* name, const Image& image, uint32_t w, uint32_t h, bool valid) {
        RGImportedTexture s;
        s.image = image.image;
        s.view = image.view;
        s.layout = valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        s.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        s.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        s.finalStages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        return g.importTexture(name, {w, h, kHdr}, s);
    };

    if (volumetric) {
        // ---- the shadow map on the ground, around the camera (snapped to its texels)
        if (vc.shadows && vc.shadowOpacity > 0.0f) {
            if (!t.shadow.image &&
                !createImage(t.shadow, VK_IMAGE_TYPE_2D, kHdr, kShadowSize, kShadowSize, 1, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
                return false;
            const float texel = kShadowExtent / kShadowSize;
            const float cx = std::round(in.cameraPosition.x / texel) * texel, cz = std::round(in.cameraPosition.z / texel) * texel;
            CloudParams sp = p;
            set4(sp.size, static_cast<float>(kShadowSize), static_cast<float>(kShadowSize), 1.0f / kShadowSize, 1.0f / kShadowSize);
            set4(sp.shadow, cx, cz, kShadowExtent, std::clamp(vc.shadowOpacity, 0.0f, 1.0f));
            VkBuffer sb;
            VkDeviceSize so;
            if (!post_->uploadParams(in.frameIndex, &sp, sizeof(sp), sb, so)) return false;
            const RGTexture shadow = importImage("Cloud Shadows", t.shadow, kShadowSize, kShadowSize, t.shadowValid);
            const VkPipeline pipeline = shadows_;
            const VkImageView weather = in.weatherMap;
            g.addPass("Cloud Shadows", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                if (reads) reads(b);
                b.write(shadow, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                    if (!bind(c.cmd, sb, so, c.view(shadow), weather, VK_NULL_HANDLE)) return;
                    vkCmdDispatch(c.cmd, (kShadowSize + 7) / 8, (kShadowSize + 7) / 8, 1);
                };
            });
            t.shadowValid = true;
            t.shadowActive = true;
            frameShadow_ = shadow;
            frameData_[0] = 1.0f;
            frameData_[1] = cx;
            frameData_[2] = cz;
            frameData_[3] = 1.0f / kShadowExtent;
            frameData_[4] = base;
        }

        // ---- the sky's ambient light and reflections under the clouds
        if (in.skyHarmonics) {
            VkBuffer ab;
            VkDeviceSize ao;
            if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), ab, ao)) return false;
            const RGBuffer harmonics = in.skyHarmonics;
            const VkPipeline pipeline = ambient_;
            const VkImageView weather = in.weatherMap;
            g.addPass("Cloud Ambient", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(harmonics, RGUsage::StorageReadWrite);
                return [=, this](RGContext& c) {
                    vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                    VkDescriptorSet set = allocateSet(frameIndex);
                    if (!set || !*frameSet) return;
                    writeSet(set, ab, ao, VK_NULL_HANDLE, weather, VK_NULL_HANDLE, VK_NULL_HANDLE, c.buffer(harmonics));
                    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                    VkDescriptorSet sets[2] = {*frameSet, set};
                    vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 2, sets, 2, dynamicOffsets);
                    vkCmdDispatch(c.cmd, 1, 1, 1);
                };
            });
        }

        // ---- the clouds at a reduced resolution, accumulated over frames
        const uint32_t divisor = q == 1 ? 4 : 2;
        const uint32_t w = std::max(1u, (in.width + divisor - 1) / divisor), h = std::max(1u, (in.height + divisor - 1) / divisor);
        if (t.width != w || t.height != h || !t.clouds[0].image) {
            destroyImage(t.clouds[0]);
            destroyImage(t.clouds[1]);
            const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (!createImage(t.clouds[0], VK_IMAGE_TYPE_2D, kHdr, w, h, 1, usage) || !createImage(t.clouds[1], VK_IMAGE_TYPE_2D, kHdr, w, h, 1, usage)) {
                logError("clouds: cannot create their images ({} x {})", w, h);
                destroyTarget(t);
                return false;
            }
            t.width = w;
            t.height = h;
            t.historyValid = false;
        }
        const bool history = t.historyValid && t.prevPreExposure > 0.0f;
        set4(p.size, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
        const Mat4& prev = history ? t.prevViewProj : in.viewProj;
        std::memcpy(p.prevViewProj, &prev.m[0][0], sizeof(p.prevViewProj));
        p.layerWind[3] = history ? 0.85f : 0.0f;
        p.misc[0] = history ? in.preExposure / t.prevPreExposure : 1.0f;
        VkBuffer cb;
        VkDeviceSize co;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), cb, co)) return false;
        const uint32_t cur = t.current;
        t.current = 1 - t.current;
        const RGTexture clouds = importImage("Clouds", t.clouds[cur], w, h, false);
        const RGTexture historyTex = history ? importImage("Clouds History", t.clouds[1 - cur], w, h, true) : RGTexture{};
        const VkPipeline pipeline = march_;
        const VkImageView weather = in.weatherMap;
        g.addPass("Clouds", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            if (historyTex) b.read(historyTex);
            b.write(clouds, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                if (!bind(c.cmd, cb, co, c.view(clouds), weather, historyTex ? c.view(historyTex) : VK_NULL_HANDLE)) return;
                vkCmdDispatch(c.cmd, (w + 7) / 8, (h + 7) / 8, 1);
            };
        });
        frameClouds_ = clouds;
        t.historyValid = true;
        t.prevViewProj = in.viewProj;
        t.prevPreExposure = in.preExposure;
    } else {
        t.historyValid = false;
    }

    // ---- what the apply pass needs
    if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), applyUniform_, applyOffset_)) return false;
    applyLayerTexture_ = in.layerTexture;
    reads_ = in.reads;
    frameSet_ = in.frameSet;
    frameOffset_ = in.frameOffset;
    applyActive_ = true;
    return true;
}

// ================================================================================== applying them

VkPipeline Clouds::applyPipeline(VkFormat color) {
    if (auto it = apply_.find(static_cast<uint32_t>(color)); it != apply_.end()) return it->second;
    VkShaderModule vs = post_->module("clouds.vsClouds"), ps = post_->module("clouds.psClouds");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsClouds";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psClouds";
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

void Clouds::recordApply(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!applyActive_ || !color || !depth || !frameSet_ || !frameOffset_) return;
    const VkPipeline pipeline = applyPipeline(g.desc(color).format);
    if (!pipeline) return;
    const RGTexture clouds = frameClouds_;
    const VkBuffer ub = applyUniform_;
    const VkDeviceSize uo = applyOffset_;
    const VkImageView layerTexture = applyLayerTexture_;
    const VkDescriptorSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const VkPipelineLayout layout = layout_;
    const auto reads = reads_;
    g.addPass("Clouds (apply)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        if (clouds) b.read(clouds);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set || !*frameSet) return;
            writeSet(set, ub, uo, VK_NULL_HANDLE, layerTexture, clouds ? c.view(clouds) : VK_NULL_HANDLE, c.view(depth));
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            VkDescriptorSet sets[2] = {*frameSet, set};
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 2, dynamicOffsets);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
