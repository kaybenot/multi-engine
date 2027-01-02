// The Vulkan backend of the RHI: objects (buffers, textures, pipelines, resource sets) and the
// translation of command lists. rhi:: enum values are Vulkan's, so most translation is a cast.
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "me/core/Log.h"
#include "me/render/VulkanContext.h"
#include "me/rhi/Debug.h"

namespace me::render {
namespace {

// What a buffer / texture handle points to (the handle's value is the record's address).
struct BufferRec {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    void* mapped = nullptr;
    uint64_t size = 0;
};
struct TextureRec {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    rhi::TextureDesc desc;
};

BufferRec* rec(rhi::Buffer b) { return reinterpret_cast<BufferRec*>(static_cast<uintptr_t>(b.value)); }
TextureRec* rec(rhi::Texture t) { return reinterpret_cast<TextureRec*>(static_cast<uintptr_t>(t.value)); }
struct AccelerationRec {
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    uint64_t size = 0, scratch = 0;
    bool fastBuild = false;
};
AccelerationRec* rec(rhi::AccelerationStructure s) { return reinterpret_cast<AccelerationRec*>(static_cast<uintptr_t>(s.value)); }
VkBuffer vk(rhi::Buffer b) { return b ? rec(b)->buffer : VK_NULL_HANDLE; }
VkImage vk(rhi::Texture t) { return t ? rec(t)->image : VK_NULL_HANDLE; }
template <class T>
T vkHandle(uint64_t value) {
    return reinterpret_cast<T>(static_cast<uintptr_t>(value));
}
VkImageView vk(rhi::TextureView v) { return vkHandle<VkImageView>(v.value); }
VkSampler vk(rhi::Sampler s) { return vkHandle<VkSampler>(s.value); }
VkShaderModule vk(rhi::ShaderModule m) { return vkHandle<VkShaderModule>(m.value); }
VkDescriptorSetLayout vk(rhi::ResourceSetLayout l) { return vkHandle<VkDescriptorSetLayout>(l.value); }
VkPipelineLayout vk(rhi::PipelineLayout l) { return vkHandle<VkPipelineLayout>(l.value); }
VkDescriptorSet vk(rhi::ResourceSet s) { return vkHandle<VkDescriptorSet>(s.value); }
VkDescriptorPool vk(rhi::ResourceSetPool p) { return vkHandle<VkDescriptorPool>(p.value); }
VkQueryPool vk(rhi::QueryPool q) { return vkHandle<VkQueryPool>(q.value); }
template <class H, class T>
H handle(T vkObject) {
    return H{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vkObject))};
}

VkFormat vk(rhi::Format f) { return static_cast<VkFormat>(f); }
VkImageLayout vk(rhi::Layout l) { return static_cast<VkImageLayout>(l); }

VkImageSubresourceRange range(rhi::Aspect aspect, uint32_t baseMip, uint32_t mips, uint32_t baseLayer, uint32_t layers) {
    return {aspect, baseMip, mips == UINT32_MAX ? VK_REMAINING_MIP_LEVELS : mips, baseLayer, layers == UINT32_MAX ? VK_REMAINING_ARRAY_LAYERS : layers};
}
VkImageSubresourceLayers layers(const rhi::TextureRegion& r) { return {r.aspect, r.mip, r.baseLayer, r.layerCount}; }

}  // namespace

void VulkanContext::fillCaps(bool shaderInt64, bool resourceTables) {
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    VkPhysicalDeviceDescriptorIndexingProperties indexing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
    if (apiVersion_ >= VK_API_VERSION_1_2) {  // core in 1.2
        props2.pNext = &driver;
        driver.pNext = &indexing;
    }
    VkPhysicalDeviceAccelerationStructurePropertiesKHR acceleration{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    if (caps_.rayQuery) {
        acceleration.pNext = props2.pNext;
        props2.pNext = &acceleration;
    }
    vkGetPhysicalDeviceProperties2(gpu_, &props2);
    const VkPhysicalDeviceProperties& props = props2.properties;
    caps_.driver = std::string(driver.driverName) + " " + driver.driverInfo;
    caps_.backend = rhi::Backend::Vulkan;
    caps_.nativeRenderPasses = !useDynamicRendering_;
    caps_.legacyBarriers = !useSync2_;
    caps_.adapterName = gpuName_;
    caps_.shaderInt64 = shaderInt64 && caps_.tier == rhi::Tier::Full;
    caps_.bufferDeviceAddress = caps_.tier == rhi::Tier::Full;
    caps_.timestamps = props.limits.timestampComputeAndGraphics == VK_TRUE;
    caps_.timestampPeriodNs = props.limits.timestampPeriod;
    caps_.uniformOffsetAlignment = static_cast<uint32_t>(props.limits.minUniformBufferOffsetAlignment);
    caps_.storageOffsetAlignment = static_cast<uint32_t>(props.limits.minStorageBufferOffsetAlignment);
    caps_.maxStorageBufferRange = props.limits.maxStorageBufferRange;
    if (caps_.rayQuery) caps_.accelerationScratchAlignment = std::max(acceleration.minAccelerationStructureScratchOffsetAlignment, 1u);
    caps_.maxAnisotropy = props.limits.maxSamplerAnisotropy;
    maxLodBias_ = props.limits.maxSamplerLodBias;
    maxIndirectDraws_ = std::max(props.limits.maxDrawIndirectCount, 1u);
    caps_.maxIndirectDraws = maxIndirectDraws_;
    // Mesa's CPU driver (lavapipe, still in its source of December 2026) keeps the count buffer of a draw with a count for the
    // indirect draws after it that have none: after a count of 0 they draw nothing. There every indirect draw brings a count,
    // one that limits nothing.
    if (caps_.drawIndirectCount && driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE) {
        everyDraw_ = createBuffer({sizeof(uint32_t), rhi::buffer_usage::Indirect, rhi::Memory::Upload, "Count of indirect draws without one"});
        if (void* count = everyDraw_ ? mapped(everyDraw_) : nullptr) {
            std::memcpy(count, &maxIndirectDraws_, sizeof(maxIndirectDraws_));
            flush(everyDraw_, 0, sizeof(maxIndirectDraws_));
        }
    }
    if (resourceTables) {
        // the limits count every resource of a pipeline's layout: some are kept for its other sets. Devices with room for
        // few samplers (Metal's argument buffers: about a thousand) do without tables: a game would run out of them.
        constexpr uint32_t kOthers = 1024, kLeast = 16384;
        const uint32_t most = std::min({indexing.maxDescriptorSetUpdateAfterBindSampledImages, indexing.maxPerStageDescriptorUpdateAfterBindSampledImages,
                                        indexing.maxDescriptorSetUpdateAfterBindSamplers, indexing.maxPerStageDescriptorUpdateAfterBindSamplers,
                                        indexing.maxPerStageUpdateAfterBindResources, indexing.maxUpdateAfterBindDescriptorsInAllPools});
        caps_.resourceTables = most >= kLeast ? most - kOthers : 0;
    }
    caps_.msaaSampleCounts = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts &
                             props.limits.sampledImageColorSampleCounts & props.limits.sampledImageDepthSampleCounts;
}

VkImage VulkanContext::nativeImage(rhi::Texture texture) const { return vk(texture); }
VkImageView VulkanContext::nativeView(rhi::TextureView view) const { return vk(view); }

void VulkanContext::nameObject(rhi::ObjectType type, uint64_t handle, const char* name) {
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.pObjectName = name;
    switch (type) {
        case rhi::ObjectType::Buffer:
            info.objectType = VK_OBJECT_TYPE_BUFFER;
            info.objectHandle = reinterpret_cast<uint64_t>(vk(rhi::Buffer{handle}));
            break;
        case rhi::ObjectType::Texture:
            info.objectType = VK_OBJECT_TYPE_IMAGE;
            info.objectHandle = reinterpret_cast<uint64_t>(vk(rhi::Texture{handle}));
            break;
        case rhi::ObjectType::Shader: info.objectType = VK_OBJECT_TYPE_SHADER_MODULE; info.objectHandle = handle; break;
        case rhi::ObjectType::SetLayout: info.objectType = VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT; info.objectHandle = handle; break;
        case rhi::ObjectType::PipelineLayout: info.objectType = VK_OBJECT_TYPE_PIPELINE_LAYOUT; info.objectHandle = handle; break;
        case rhi::ObjectType::Pipeline:
            info.objectType = VK_OBJECT_TYPE_PIPELINE;
            info.objectHandle = reinterpret_cast<uint64_t>(nativePipeline(rhi::Pipeline{handle}));  // none while it compiles
            break;
        case rhi::ObjectType::AccelerationStructure:
            info.objectType = VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR;
            info.objectHandle = reinterpret_cast<uint64_t>(rec(rhi::AccelerationStructure{handle})->structure);
            break;
        default: return;
    }
    if (info.objectHandle) vkSetDebugUtilsObjectNameEXT(device_, &info);
}
VkBuffer VulkanContext::nativeBuffer(rhi::Buffer buffer) const { return vk(buffer); }

// ================================================================================ buffers

rhi::Buffer VulkanContext::createBufferImpl(const rhi::BufferDesc& desc) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = desc.size;
    bci.usage = desc.usage;
    if (!caps_.bufferDeviceAddress) bci.usage &= ~VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;  // Compat: no device addresses
    if (!caps_.rayQuery) bci.usage &= ~VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    VmaAllocationCreateInfo aci{};
    switch (desc.memory) {
        case rhi::Memory::GpuOnly: aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE; break;
        case rhi::Memory::Upload:
            aci.usage = VMA_MEMORY_USAGE_AUTO;
            aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
        case rhi::Memory::Readback:
            aci.usage = VMA_MEMORY_USAGE_AUTO;
            aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            break;
    }
    auto* r = new BufferRec;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(allocator_, &bci, &aci, &r->buffer, &r->allocation, &info) != VK_SUCCESS) {
        delete r;
        return {};
    }
    r->mapped = info.pMappedData;
    r->size = desc.size;
    return rhi::Buffer{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r))};
}

void VulkanContext::destroyBufferImpl(rhi::Buffer buffer) {
    if (!buffer) return;
    BufferRec* r = rec(buffer);
    VmaAllocator allocator = allocator_;
    defer([allocator, r] {
        vmaDestroyBuffer(allocator, r->buffer, r->allocation);
        delete r;
    });
}

void* VulkanContext::mapped(rhi::Buffer buffer) const { return buffer ? rec(buffer)->mapped : nullptr; }
void VulkanContext::flush(rhi::Buffer buffer, uint64_t offset, uint64_t size) {
    if (buffer) vmaFlushAllocation(allocator_, rec(buffer)->allocation, offset, size == UINT64_MAX ? VK_WHOLE_SIZE : size);
}
void VulkanContext::invalidate(rhi::Buffer buffer, uint64_t offset, uint64_t size) {
    if (buffer) vmaInvalidateAllocation(allocator_, rec(buffer)->allocation, offset, size == UINT64_MAX ? VK_WHOLE_SIZE : size);
}
uint64_t VulkanContext::bufferSize(rhi::Buffer buffer) const { return buffer ? rec(buffer)->size : 0; }
uint64_t VulkanContext::bufferAddress(rhi::Buffer buffer) const {
    if (!buffer) return 0;
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = rec(buffer)->buffer;
    return vkGetBufferDeviceAddress(device_, &info);
}

// ================================================================================ textures

rhi::Texture VulkanContext::createTextureImpl(const rhi::TextureDesc& desc) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = desc.type == rhi::TextureType::Tex3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    if (desc.type == rhi::TextureType::Cube) ici.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.format = vk(desc.format);
    ici.extent = {desc.width, desc.height, desc.type == rhi::TextureType::Tex3D ? desc.depth : 1u};
    ici.mipLevels = std::max(desc.mips, 1u);
    ici.arrayLayers = desc.type == rhi::TextureType::Tex3D ? 1u : std::max(desc.layers, 1u);
    ici.samples = static_cast<VkSampleCountFlagBits>(std::max(desc.samples, 1u));
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = desc.usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (desc.dedicated) aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    auto* r = new TextureRec;
    if (vmaCreateImage(allocator_, &ici, &aci, &r->image, &r->allocation, nullptr) != VK_SUCCESS) {
        delete r;
        return {};
    }
    r->desc = desc;
    r->desc.name = nullptr;
    return rhi::Texture{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r))};
}

void VulkanContext::destroyTextureImpl(rhi::Texture texture) {
    if (!texture) return;
    TextureRec* r = rec(texture);
    VmaAllocator allocator = allocator_;
    defer([allocator, r] {
        vmaDestroyImage(allocator, r->image, r->allocation);
        delete r;
    });
}

const rhi::TextureDesc& VulkanContext::textureDesc(rhi::Texture texture) const { return rec(texture)->desc; }

rhi::TextureView VulkanContext::createViewImpl(rhi::Texture texture, const rhi::ViewDesc& desc) {
    if (!texture) return {};
    const TextureRec* r = rec(texture);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = r->image;
    vci.viewType = static_cast<VkImageViewType>(desc.type);
    vci.format = vk(desc.format == rhi::Format::Undefined ? r->desc.format : desc.format);
    const rhi::Aspect aspect = desc.aspect ? desc.aspect : (rhi::isDepthFormat(r->desc.format) ? rhi::aspect::Depth : rhi::aspect::Color);
    vci.subresourceRange = range(aspect, desc.baseMip, desc.mipCount, desc.baseLayer, desc.layerCount);
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device_, &vci, nullptr, &view) != VK_SUCCESS) return {};
    return handle<rhi::TextureView>(view);
}

void VulkanContext::destroyViewImpl(rhi::TextureView view) {
    if (!view) return;
    VkDevice device = device_;
    VkImageView v = vk(view);
    // render passes without dynamic rendering: framebuffers that use the view go with it
    std::vector<VkFramebuffer> framebuffers;
    for (size_t i = 0; i < framebuffers_.size();) {
        const FramebufferEntry& e = framebuffers_[i];
        if (std::find(e.views, e.views + e.count, v) != e.views + e.count) {
            framebuffers.push_back(e.framebuffer);
            framebuffers_[i] = framebuffers_.back();
            framebuffers_.pop_back();
        } else {
            ++i;
        }
    }
    defer([device, v, framebuffers] {
        for (VkFramebuffer fb : framebuffers) vkDestroyFramebuffer(device, fb, nullptr);
        vkDestroyImageView(device, v, nullptr);
    });
}

rhi::Sampler VulkanContext::createSampler(const rhi::SamplerDesc& d) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = static_cast<VkFilter>(d.magFilter);
    si.minFilter = static_cast<VkFilter>(d.minFilter);
    si.mipmapMode = static_cast<VkSamplerMipmapMode>(d.mipmapMode);
    si.addressModeU = static_cast<VkSamplerAddressMode>(d.addressU);
    si.addressModeV = static_cast<VkSamplerAddressMode>(d.addressV);
    si.addressModeW = static_cast<VkSamplerAddressMode>(d.addressW);
    si.mipLodBias = std::clamp(d.mipLodBias, -maxLodBias_, maxLodBias_);
    si.maxAnisotropy = std::min(d.maxAnisotropy, caps_.maxAnisotropy);
    si.anisotropyEnable = si.maxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;
    si.compareEnable = d.compare ? VK_TRUE : VK_FALSE;
    si.compareOp = static_cast<VkCompareOp>(d.compareOp);
    si.minLod = d.minLod;
    si.maxLod = d.maxLod;
    si.borderColor = static_cast<VkBorderColor>(d.border);
    VkSampler s = VK_NULL_HANDLE;
    if (vkCreateSampler(device_, &si, nullptr, &s) != VK_SUCCESS) return {};
    return handle<rhi::Sampler>(s);
}

void VulkanContext::destroySampler(rhi::Sampler sampler) {
    if (!sampler) return;
    VkDevice device = device_;
    VkSampler s = vk(sampler);
    defer([this, device, s] {
        std::lock_guard lock(jobUsesMutex_);
        if (jobUses_.empty()) vkDestroySampler(device, s, nullptr);
        else doomedSamplers_.push_back(s);  // a layout a background compile uses may have it as an immutable sampler
    });
}

bool VulkanContext::linearFilter(rhi::Format format) const {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(gpu_, vk(format), &props);
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
}

// ================================================================================ pipelines

rhi::ShaderModule VulkanContext::createShaderImpl(const rhi::ShaderCode& code, const char* name) {
    if (code.spirv.empty()) {
        logError("shader {}: no SPIR-V", name ? name : "");
        return {};
    }
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.spirv.size_bytes();
    ci.pCode = code.spirv.data();
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &ci, nullptr, &m) != VK_SUCCESS) return {};
    return handle<rhi::ShaderModule>(m);
}

void VulkanContext::destroyShaderImpl(rhi::ShaderModule module) {
    if (!module || postponeDestroy(module.value, false)) return;  // a background compile still reads it
    vkDestroyShaderModule(device_, vk(module), nullptr);
}

rhi::ResourceSetLayout VulkanContext::createSetLayoutImpl(std::span<const rhi::ResourceBinding> bindings) {
    std::vector<VkDescriptorSetLayoutBinding> b(bindings.size());
    std::vector<VkSampler> samplers(bindings.size());
    std::vector<VkDescriptorBindingFlags> flags(bindings.size(), 0);
    bool table = false;
    for (size_t i = 0; i < bindings.size(); ++i) {
        const rhi::ResourceBinding& in = bindings[i];
        b[i].binding = in.binding;
        b[i].descriptorType = static_cast<VkDescriptorType>(in.type);
        b[i].descriptorCount = in.count;
        b[i].stageFlags = in.stages;
        if (in.immutableSampler) {
            samplers[i] = vk(in.immutableSampler);
            b[i].pImmutableSamplers = &samplers[i];
        }
        if (in.table) {
            if (in.count > caps_.resourceTables) return {};
            table = true;
            flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                       VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
        }
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flagInfo.bindingCount = static_cast<uint32_t>(flags.size());
    flagInfo.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    if (table) {
        ci.pNext = &flagInfo;
        ci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    }
    ci.bindingCount = static_cast<uint32_t>(b.size());
    ci.pBindings = b.data();
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device_, &ci, nullptr, &layout) != VK_SUCCESS) return {};
    return handle<rhi::ResourceSetLayout>(layout);
}

void VulkanContext::destroySetLayoutImpl(rhi::ResourceSetLayout layout) {
    if (layout) vkDestroyDescriptorSetLayout(device_, vk(layout), nullptr);
}

rhi::PipelineLayout VulkanContext::createPipelineLayoutImpl(const rhi::PipelineLayoutDesc& desc) {
    std::vector<VkDescriptorSetLayout> sets(desc.sets.size());
    for (size_t i = 0; i < sets.size(); ++i) sets[i] = vk(desc.sets[i]);
    std::vector<VkPushConstantRange> ranges(desc.pushConstants.size());
    for (size_t i = 0; i < ranges.size(); ++i) ranges[i] = {desc.pushConstants[i].stages, desc.pushConstants[i].offset, desc.pushConstants[i].size};
    VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    ci.setLayoutCount = static_cast<uint32_t>(sets.size());
    ci.pSetLayouts = sets.data();
    ci.pushConstantRangeCount = static_cast<uint32_t>(ranges.size());
    ci.pPushConstantRanges = ranges.data();
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(device_, &ci, nullptr, &layout) != VK_SUCCESS) return {};
    return handle<rhi::PipelineLayout>(layout);
}

void VulkanContext::destroyPipelineLayoutImpl(rhi::PipelineLayout layout) {
    if (!layout || postponeDestroy(layout.value, true)) return;  // a background compile still uses it
    vkDestroyPipelineLayout(device_, vk(layout), nullptr);
}

VkPipeline VulkanContext::compileGraphics(const rhi::GraphicsPipelineDesc& d, int8_t& cacheHit) {
    cacheHit = -1;
    VkPipelineShaderStageCreateInfo stages[2]{};
    uint32_t stageCount = 0;
    stages[stageCount++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vk(d.vertex), d.vertexEntry, nullptr};
    if (d.fragment)
        stages[stageCount++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, vk(d.fragment),
                                d.fragmentEntry, nullptr};

    std::vector<VkVertexInputBindingDescription> vb(d.vertexBuffers.size());
    for (size_t i = 0; i < vb.size(); ++i)
        vb[i] = {d.vertexBuffers[i].binding, d.vertexBuffers[i].stride, static_cast<VkVertexInputRate>(d.vertexBuffers[i].rate)};
    std::vector<VkVertexInputAttributeDescription> va(d.vertexAttributes.size());
    for (size_t i = 0; i < va.size(); ++i)
        va[i] = {d.vertexAttributes[i].location, d.vertexAttributes[i].binding, vk(d.vertexAttributes[i].format), d.vertexAttributes[i].offset};
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(vb.size());
    vertexInput.pVertexBindingDescriptions = vb.data();
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(va.size());
    vertexInput.pVertexAttributeDescriptions = va.data();

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = static_cast<VkPrimitiveTopology>(d.topology);
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.depthClampEnable = d.depthClamp && caps_.depthClamp ? VK_TRUE : VK_FALSE;
    raster.polygonMode = static_cast<VkPolygonMode>(d.polygonMode);
    raster.cullMode = static_cast<VkCullModeFlags>(d.cull);
    raster.frontFace = static_cast<VkFrontFace>(d.frontFace);
    raster.depthBiasEnable = d.depthBias ? VK_TRUE : VK_FALSE;
    raster.depthBiasConstantFactor = d.depthBiasConstant;
    raster.depthBiasSlopeFactor = d.depthBiasSlope;
    raster.depthBiasClamp = d.depthBiasClamp;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = static_cast<VkSampleCountFlagBits>(std::max(d.samples, 1u));
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = d.depthTest ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = d.depthWrite ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = static_cast<VkCompareOp>(d.depthCompare);

    std::vector<VkPipelineColorBlendAttachmentState> blend(d.colorFormats.size());
    for (size_t i = 0; i < blend.size(); ++i) {
        const rhi::BlendState b = i < d.blend.size() ? d.blend[i] : rhi::BlendState{};
        blend[i].blendEnable = b.enable ? VK_TRUE : VK_FALSE;
        blend[i].srcColorBlendFactor = static_cast<VkBlendFactor>(b.srcColor);
        blend[i].dstColorBlendFactor = static_cast<VkBlendFactor>(b.dstColor);
        blend[i].colorBlendOp = static_cast<VkBlendOp>(b.colorOp);
        blend[i].srcAlphaBlendFactor = static_cast<VkBlendFactor>(b.srcAlpha);
        blend[i].dstAlphaBlendFactor = static_cast<VkBlendFactor>(b.dstAlpha);
        blend[i].alphaBlendOp = static_cast<VkBlendOp>(b.alphaOp);
        blend[i].colorWriteMask = b.writeMask;
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlend.attachmentCount = static_cast<uint32_t>(blend.size());
    colorBlend.pAttachments = blend.data();
    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    std::vector<VkFormat> colorFormats(d.colorFormats.size());
    for (size_t i = 0; i < colorFormats.size(); ++i) colorFormats[i] = vk(d.colorFormats[i]);
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = static_cast<uint32_t>(colorFormats.size());
    rendering.pColorAttachmentFormats = colorFormats.data();
    rendering.depthAttachmentFormat = vk(d.depthFormat);
    if (rhi::hasStencil(d.depthFormat)) rendering.stencilAttachmentFormat = vk(d.depthFormat);

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    if (useDynamicRendering_) ci.pNext = &rendering;
    else {
        std::lock_guard lock(passMutex_);
        ci.renderPass = compatiblePass(d.colorFormats, d.depthFormat, d.samples);
    }
    ci.stageCount = stageCount;
    ci.pStages = stages;
    ci.pVertexInputState = &vertexInput;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState = &multisample;
    ci.pDepthStencilState = &depth;
    ci.pColorBlendState = &colorBlend;
    ci.pDynamicState = &dynamic;
    ci.layout = vk(d.layout);
    VkPipelineCreationFeedback feedback{}, stageFeedback[2]{};
    VkPipelineCreationFeedbackCreateInfo feedbackInfo{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    if (creationFeedback_) {
        feedbackInfo.pPipelineCreationFeedback = &feedback;
        feedbackInfo.pipelineStageCreationFeedbackCount = stageCount;
        feedbackInfo.pPipelineStageCreationFeedbacks = stageFeedback;
        feedbackInfo.pNext = ci.pNext;
        ci.pNext = &feedbackInfo;
    }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(device_, pipelineCache_, 1, &ci, nullptr, &p) != VK_SUCCESS) {
        logError("graphics pipeline {} could not be created", d.name ? d.name : "");
        return VK_NULL_HANDLE;
    }
    if (creationFeedback_ && (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT))
        cacheHit = (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? 1 : 0;
    return p;
}

VkPipeline VulkanContext::compileCompute(const rhi::ComputePipelineDesc& d, int8_t& cacheHit) {
    cacheHit = -1;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = vk(d.shader);
    ci.stage.pName = d.entry;
    ci.layout = vk(d.layout);
    VkPipelineCreationFeedback feedback{}, stageFeedback{};
    VkPipelineCreationFeedbackCreateInfo feedbackInfo{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    if (creationFeedback_) {
        feedbackInfo.pPipelineCreationFeedback = &feedback;
        feedbackInfo.pipelineStageCreationFeedbackCount = 1;
        feedbackInfo.pPipelineStageCreationFeedbacks = &stageFeedback;
        ci.pNext = &feedbackInfo;
    }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(device_, pipelineCache_, 1, &ci, nullptr, &p) != VK_SUCCESS) {
        logError("compute pipeline {} could not be created", d.name ? d.name : "");
        return VK_NULL_HANDLE;
    }
    if (creationFeedback_ && (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT))
        cacheHit = (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? 1 : 0;
    return p;
}

namespace {
// A pipeline handle points at this record: the native pipeline arrives later when it compiles in the
// background (docs/design/pipeline-cache.md). Destroying it while it compiles leaves it to the job.
struct VulkanPipeline : rhi::PipelineRecordBase {
    VkPipeline native = VK_NULL_HANDLE;  // written before status turns Ready (release)
    uint64_t job = 0;                    // the compile job while Pending
    bool destroyed = false;              // destroyPipeline() while Pending (guarded by jobUsesMutex_)
};
VulkanPipeline* pipelineRec(rhi::Pipeline p) { return reinterpret_cast<VulkanPipeline*>(static_cast<uintptr_t>(p.value)); }
void nameNative(VkDevice device, VkPipeline pipeline, const std::string& name) {
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.objectType = VK_OBJECT_TYPE_PIPELINE;
    info.objectHandle = reinterpret_cast<uint64_t>(pipeline);
    info.pObjectName = name.c_str();
    vkSetDebugUtilsObjectNameEXT(device, &info);
}
}  // namespace

rhi::Pipeline VulkanContext::createGraphicsPipelineImpl(const rhi::GraphicsPipelineDesc& d) {
    VkPipeline native = compileGraphics(d, lastCacheHit_);
    if (!native) return {};
    auto* rec = new VulkanPipeline;
    rec->native = native;
    return rhi::Pipeline{reinterpret_cast<uint64_t>(rec)};
}

rhi::Pipeline VulkanContext::createComputePipelineImpl(const rhi::ComputePipelineDesc& d) {
    VkPipeline native = compileCompute(d, lastCacheHit_);
    if (!native) return {};
    auto* rec = new VulkanPipeline;
    rec->native = native;
    return rhi::Pipeline{reinterpret_cast<uint64_t>(rec)};
}

namespace {
// A description with everything it points at copied (the caller's arrays and strings are gone by the
// time a background compile runs).
struct GraphicsCopy {
    rhi::GraphicsPipelineDesc desc;
    std::string vertexEntry, fragmentEntry, name;
    std::vector<rhi::VertexBufferLayout> vertexBuffers;
    std::vector<rhi::VertexAttribute> vertexAttributes;
    std::vector<rhi::Format> colorFormats;
    std::vector<rhi::BlendState> blend;
    explicit GraphicsCopy(const rhi::GraphicsPipelineDesc& d)
        : desc(d), vertexEntry(d.vertexEntry ? d.vertexEntry : "main"), fragmentEntry(d.fragmentEntry ? d.fragmentEntry : "main"),
          name(d.name ? d.name : ""), vertexBuffers(d.vertexBuffers.begin(), d.vertexBuffers.end()),
          vertexAttributes(d.vertexAttributes.begin(), d.vertexAttributes.end()), colorFormats(d.colorFormats.begin(), d.colorFormats.end()),
          blend(d.blend.begin(), d.blend.end()) {
        desc.vertexEntry = vertexEntry.c_str();
        desc.fragmentEntry = fragmentEntry.c_str();
        desc.name = d.name ? name.c_str() : nullptr;
        desc.vertexBuffers = vertexBuffers;
        desc.vertexAttributes = vertexAttributes;
        desc.colorFormats = colorFormats;
        desc.blend = blend;
    }
};
}  // namespace

void VulkanContext::retainForJob(uint64_t a, uint64_t b, uint64_t layout) {
    std::lock_guard lock(jobUsesMutex_);
    for (uint64_t h : {a, b, layout})
        if (h) ++jobUses_[h];
}

void VulkanContext::releaseAfterJob(uint64_t a, uint64_t b, uint64_t layout) {
    std::lock_guard lock(jobUsesMutex_);
    for (uint64_t h : {a, b, layout}) {
        if (!h) continue;
        auto it = jobUses_.find(h);
        if (it == jobUses_.end() || --it->second > 0) continue;
        jobUses_.erase(it);
        if (doomedShaders_.erase(h)) vkDestroyShaderModule(device_, vkHandle<VkShaderModule>(h), nullptr);
        if (doomedLayouts_.erase(h)) vkDestroyPipelineLayout(device_, vkHandle<VkPipelineLayout>(h), nullptr);
    }
    if (!jobUses_.empty()) return;
    for (VkSampler s : doomedSamplers_) vkDestroySampler(device_, s, nullptr);
    doomedSamplers_.clear();
}

bool VulkanContext::postponeDestroy(uint64_t handle, bool layout) {
    std::lock_guard lock(jobUsesMutex_);
    if (!jobUses_.contains(handle)) return false;
    (layout ? doomedLayouts_ : doomedShaders_).insert(handle);
    return true;
}

rhi::Pipeline VulkanContext::createGraphicsPipelineAsyncImpl(const rhi::GraphicsPipelineDesc& d) {
    auto* rec = new VulkanPipeline;
    rec->status.store(rhi::PipelineRecordBase::Pending, std::memory_order_relaxed);
    auto copy = std::make_shared<GraphicsCopy>(d);
    const uint64_t vs = d.vertex.value, fs = d.fragment.value, layout = d.layout.value;
    retainForJob(vs, fs, layout);
    const bool name = debugUtils_ && vkSetDebugUtilsObjectNameEXT && d.name;
    rec->job = queuePipelineJob([this, rec, copy, vs, fs, layout, name]() {
        PipelineJobResult r;
        VkPipeline native = compileGraphics(copy->desc, r.cacheHit);
        r.ok = native != VK_NULL_HANDLE;
        if (native && name) nameNative(device_, native, copy->name);
        releaseAfterJob(vs, fs, layout);
        std::lock_guard lock(jobUsesMutex_);
        if (rec->destroyed) {  // nobody wants it any more
            if (native) vkDestroyPipeline(device_, native, nullptr);
            delete rec;
            return r;
        }
        rec->native = native;
        rec->status.store(native ? rhi::PipelineRecordBase::Ready : rhi::PipelineRecordBase::Failed, std::memory_order_release);
        return r;
    });
    return rhi::Pipeline{reinterpret_cast<uint64_t>(rec)};
}

rhi::Pipeline VulkanContext::createComputePipelineAsyncImpl(const rhi::ComputePipelineDesc& d) {
    auto* rec = new VulkanPipeline;
    rec->status.store(rhi::PipelineRecordBase::Pending, std::memory_order_relaxed);
    struct ComputeCopy {
        rhi::ComputePipelineDesc desc;
        std::string entry, name;
    };
    auto copy = std::make_shared<ComputeCopy>();
    copy->desc = d;
    copy->entry = d.entry ? d.entry : "main";
    copy->name = d.name ? d.name : copy->entry;
    copy->desc.entry = copy->entry.c_str();
    copy->desc.name = copy->name.c_str();
    const uint64_t cs = d.shader.value, layout = d.layout.value;
    retainForJob(cs, 0, layout);
    const bool name = debugUtils_ && vkSetDebugUtilsObjectNameEXT && d.name;
    rec->job = queuePipelineJob([this, rec, copy, cs, layout, name]() {
        PipelineJobResult r;
        VkPipeline native = compileCompute(copy->desc, r.cacheHit);
        r.ok = native != VK_NULL_HANDLE;
        if (native && name) nameNative(device_, native, copy->name);
        releaseAfterJob(cs, 0, layout);
        std::lock_guard lock(jobUsesMutex_);
        if (rec->destroyed) {
            if (native) vkDestroyPipeline(device_, native, nullptr);
            delete rec;
            return r;
        }
        rec->native = native;
        rec->status.store(native ? rhi::PipelineRecordBase::Ready : rhi::PipelineRecordBase::Failed, std::memory_order_release);
        return r;
    });
    return rhi::Pipeline{reinterpret_cast<uint64_t>(rec)};
}

VkPipeline VulkanContext::nativePipeline(rhi::Pipeline pipeline) const {
    if (!pipeline) return VK_NULL_HANDLE;
    const VulkanPipeline* rec = pipelineRec(pipeline);
    return rec->status.load(std::memory_order_acquire) == rhi::PipelineRecordBase::Ready ? rec->native : VK_NULL_HANDLE;
}

void VulkanContext::destroyPipelineImpl(rhi::Pipeline pipeline) {
    if (!pipeline) return;
    VulkanPipeline* rec = pipelineRec(pipeline);
    {
        std::lock_guard lock(jobUsesMutex_);
        if (rec->status.load(std::memory_order_acquire) == rhi::PipelineRecordBase::Pending) {
            rec->destroyed = true;  // the compile job destroys it when it is done
            return;
        }
    }
    VkDevice device = device_;
    VkPipeline p = rec->native;
    defer([device, p, rec] {
        if (p) vkDestroyPipeline(device, p, nullptr);
        delete rec;
    });
}

// ================================================================================ resource sets

rhi::ResourceSetPool VulkanContext::createSetPoolImpl(uint32_t maxSets, std::span<const rhi::PoolSize> sizes, bool freeable) {
    std::vector<VkDescriptorPoolSize> s(sizes.size());
    for (size_t i = 0; i < s.size(); ++i) s[i] = {static_cast<VkDescriptorType>(sizes[i].type), sizes[i].count};
    VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    if (freeable) ci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    ci.maxSets = maxSets;
    ci.poolSizeCount = static_cast<uint32_t>(s.size());
    ci.pPoolSizes = s.data();
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(device_, &ci, nullptr, &pool) != VK_SUCCESS) return {};
    return handle<rhi::ResourceSetPool>(pool);
}

void VulkanContext::destroySetPoolImpl(rhi::ResourceSetPool pool) {
    if (!pool) return;
    VkDevice device = device_;
    VkDescriptorPool p = vk(pool);
    defer([device, p] { vkDestroyDescriptorPool(device, p, nullptr); });
}

void VulkanContext::resetSetPoolImpl(rhi::ResourceSetPool pool) {
    if (pool) vkResetDescriptorPool(device_, vk(pool), 0);
}

rhi::ResourceSet VulkanContext::allocateSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSetLayout layout) {
    if (!pool) return {};
    VkDescriptorSetLayout l = vk(layout);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = vk(pool);
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &l;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(device_, &ai, &set) != VK_SUCCESS) return {};
    return handle<rhi::ResourceSet>(set);
}

void VulkanContext::freeSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSet set) {
    if (!pool || !set) return;
    VkDescriptorSet s = vk(set);
    vkFreeDescriptorSets(device_, vk(pool), 1, &s);
}

void VulkanContext::updateSetImpl(rhi::ResourceSet set, std::span<const rhi::ResourceWrite> writes) {
    if (!set || writes.empty()) return;
    // small updates: on the stack
    constexpr size_t kMax = 32;
    VkWriteDescriptorSet w[kMax];
    VkDescriptorBufferInfo buffers[kMax];
    VkDescriptorImageInfo images[kMax];
    VkWriteDescriptorSetAccelerationStructureKHR structures[kMax];
    for (size_t first = 0; first < writes.size(); first += kMax) {
        const size_t n = std::min(kMax, writes.size() - first);
        for (size_t i = 0; i < n; ++i) {
            const rhi::ResourceWrite& in = writes[first + i];
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[i].dstSet = vk(set);
            w[i].dstBinding = in.binding;
            w[i].dstArrayElement = in.arrayElement;
            w[i].descriptorCount = 1;
            w[i].descriptorType = static_cast<VkDescriptorType>(in.type);
            switch (in.type) {
                case rhi::ResourceType::UniformBuffer:
                case rhi::ResourceType::StorageBuffer:
                case rhi::ResourceType::UniformBufferDynamic:
                case rhi::ResourceType::StorageBufferDynamic:
                    buffers[i] = {vk(in.buffer), in.offset, in.range == UINT64_MAX ? VK_WHOLE_SIZE : in.range};
                    w[i].pBufferInfo = &buffers[i];
                    break;
                case rhi::ResourceType::AccelerationStructure:
                    structures[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
                    structures[i].accelerationStructureCount = 1;
                    structures[i].pAccelerationStructures = &rec(in.accelerationStructure)->structure;
                    w[i].pNext = &structures[i];
                    break;
                default:
                    images[i] = {vk(in.sampler), vk(in.view), vk(in.layout)};
                    w[i].pImageInfo = &images[i];
                    break;
            }
        }
        vkUpdateDescriptorSets(device_, static_cast<uint32_t>(n), w, 0, nullptr);
    }
}

rhi::ResourceSet VulkanContext::createTableImpl(rhi::ResourceSetLayout layout, uint32_t size) {
    if (!layout || size == 0 || size > caps_.resourceTables) return {};
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, size};
    VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    ci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    ci.maxSets = 1;
    ci.poolSizeCount = 1;
    ci.pPoolSizes = &poolSize;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(device_, &ci, nullptr, &pool) != VK_SUCCESS) return {};
    VkDescriptorSetVariableDescriptorCountAllocateInfo count{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
    count.descriptorSetCount = 1;
    count.pDescriptorCounts = &size;
    VkDescriptorSetLayout l = vk(layout);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.pNext = &count;
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &l;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(device_, &ai, &set) != VK_SUCCESS) {
        vkDestroyDescriptorPool(device_, pool, nullptr);
        return {};
    }
    const rhi::ResourceSet out = handle<rhi::ResourceSet>(set);
    tablePools_[out.value] = pool;
    return out;
}

void VulkanContext::destroyTableImpl(rhi::ResourceSet table) {
    auto it = tablePools_.find(table.value);
    if (it == tablePools_.end()) return;
    destroySetPoolImpl(handle<rhi::ResourceSetPool>(it->second));
    tablePools_.erase(it);
}

// ================================================================================ acceleration structures

namespace {
VkAccelerationStructureGeometryKHR trianglesOf(const rhi::AccelerationGeometry& g, VkDeviceAddress vertices, VkDeviceAddress indices, VkDeviceAddress transforms) {
    VkAccelerationStructureGeometryKHR o{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    o.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    o.flags = g.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
    VkAccelerationStructureGeometryTrianglesDataKHR& t = o.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = vertices ? vertices + g.vertexOffset : 0;
    t.vertexStride = g.vertexStride;
    t.maxVertex = g.vertexCount ? g.vertexCount - 1 : 0;
    t.indexType = VK_INDEX_TYPE_UINT32;
    t.indexData.deviceAddress = indices ? indices + g.indexOffset : 0;
    t.transformData.deviceAddress = transforms ? transforms + g.transformOffset : 0;
    return o;
}
VkAccelerationStructureGeometryKHR instancesAt(VkDeviceAddress address) {
    VkAccelerationStructureGeometryKHR o{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    o.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    o.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    o.geometry.instances.data.deviceAddress = address;
    return o;
}
VkAccelerationStructureBuildGeometryInfoKHR buildInfo(bool top, bool fastBuild, uint32_t count, const VkAccelerationStructureGeometryKHR* geometries) {
    VkAccelerationStructureBuildGeometryInfoKHR b{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    b.type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    b.flags = fastBuild ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    b.geometryCount = count;
    b.pGeometries = geometries;
    return b;
}
}  // namespace

rhi::AccelerationStructure VulkanContext::createAccelerationStructureImpl(const rhi::AccelerationStructureDesc& desc) {
    std::vector<VkAccelerationStructureGeometryKHR> geometries;
    std::vector<uint32_t> counts;
    if (desc.topLevel) {
        geometries.push_back(instancesAt(0));
        counts.push_back(desc.maxInstances);
    } else {
        for (const rhi::AccelerationGeometry& g : desc.geometries) {
            geometries.push_back(trianglesOf(g, 0, 0, g.transforms ? bufferAddress(g.transforms) : 0));
            counts.push_back(g.indexCount / 3);
        }
    }
    const VkAccelerationStructureBuildGeometryInfoKHR info =
        buildInfo(desc.topLevel, desc.fastBuild, static_cast<uint32_t>(geometries.size()), geometries.data());
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(device_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts.data(), &sizes);

    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = std::max<VkDeviceSize>(sizes.accelerationStructureSize, 256);
    bci.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    auto r = std::make_unique<AccelerationRec>();
    if (vmaCreateBuffer(allocator_, &bci, &aci, &r->buffer, &r->allocation, nullptr) != VK_SUCCESS) return {};
    VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = r->buffer;
    ci.size = bci.size;
    ci.type = info.type;
    if (vkCreateAccelerationStructureKHR(device_, &ci, nullptr, &r->structure) != VK_SUCCESS) {
        vmaDestroyBuffer(allocator_, r->buffer, r->allocation);
        return {};
    }
    VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    ai.accelerationStructure = r->structure;
    r->address = vkGetAccelerationStructureDeviceAddressKHR(device_, &ai);
    r->size = bci.size;
    r->scratch = sizes.buildScratchSize;
    r->fastBuild = desc.fastBuild;
    return rhi::AccelerationStructure{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r.release()))};
}

void VulkanContext::destroyAccelerationStructureImpl(rhi::AccelerationStructure structure) {
    AccelerationRec* r = rec(structure);
    VkDevice device = device_;
    VmaAllocator allocator = allocator_;
    defer([device, allocator, r] {
        vkDestroyAccelerationStructureKHR(device, r->structure, nullptr);
        vmaDestroyBuffer(allocator, r->buffer, r->allocation);
        delete r;
    });
}

uint64_t VulkanContext::accelerationStructureAddress(rhi::AccelerationStructure s) const { return s ? rec(s)->address : 0; }
uint64_t VulkanContext::accelerationScratchSize(rhi::AccelerationStructure s) const { return s ? rec(s)->scratch : 0; }
uint64_t VulkanContext::accelerationStructureSize(rhi::AccelerationStructure s) const { return s ? rec(s)->size : 0; }

void VulkanContext::buildAccelerationStructure(VkCommandBuffer cmd, rhi::cmd::Op op, const uint8_t* d) {
    std::vector<VkAccelerationStructureGeometryKHR> geometries;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    rhi::AccelerationStructure target;
    VkDeviceAddress scratch = 0;
    if (op == rhi::cmd::Op::BuildTopLevel) {
        const auto c = rhi::readCmd<rhi::cmd::BuildTopLevel>(d);
        target = c.structure;
        scratch = bufferAddress(c.scratch) + c.scratchOffset;
        geometries.push_back(instancesAt(bufferAddress(c.instances) + c.instancesOffset));
        ranges.push_back({c.count, 0, 0, 0});
    } else {
        const auto c = rhi::readCmd<rhi::cmd::BuildBottomLevel>(d);
        target = c.structure;
        scratch = bufferAddress(c.scratch) + c.scratchOffset;
        for (uint32_t i = 0; i < c.count; ++i) {
            const auto g = rhi::readCmd<rhi::AccelerationGeometry>(d + sizeof(rhi::cmd::BuildBottomLevel) + i * sizeof(rhi::AccelerationGeometry));
            geometries.push_back(trianglesOf(g, bufferAddress(g.vertices), bufferAddress(g.indices), g.transforms ? bufferAddress(g.transforms) : 0));
            ranges.push_back({g.indexCount / 3, 0, 0, 0});
        }
    }
    VkAccelerationStructureBuildGeometryInfoKHR info =
        buildInfo(op == rhi::cmd::Op::BuildTopLevel, rec(target)->fastBuild, static_cast<uint32_t>(geometries.size()), geometries.data());
    info.dstAccelerationStructure = rec(target)->structure;
    info.scratchData.deviceAddress = scratch;
    const VkAccelerationStructureBuildRangeInfoKHR* r = ranges.data();
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &r);
}

// ================================================================================ queries

rhi::QueryPool VulkanContext::createTimestampPool(uint32_t count) {
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = count;
    VkQueryPool pool = VK_NULL_HANDLE;
    if (vkCreateQueryPool(device_, &qi, nullptr, &pool) != VK_SUCCESS) return {};
    return handle<rhi::QueryPool>(pool);
}

void VulkanContext::destroyQueryPool(rhi::QueryPool pool) {
    if (!pool) return;
    VkDevice device = device_;
    VkQueryPool p = vk(pool);
    defer([device, p] { vkDestroyQueryPool(device, p, nullptr); });
}

bool VulkanContext::timestamps(rhi::QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) {
    return vkGetQueryPoolResults(device_, vk(pool), first, count, size_t{count} * sizeof(uint64_t), out, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) ==
           VK_SUCCESS;
}

// ================================================================================ without dynamic rendering / synchronization2
// Vulkan 1.1 devices (the Compat tier): render passes and framebuffers made from what a pass
// declares, classic pipeline barriers. Decided once at device creation, not per command.

namespace {

// synchronization2 stage / access bits -> Vulkan 1.0 ones (the low bits are the same)
VkPipelineStageFlags legacyStages(rhi::Stages s, bool src) {
    VkPipelineStageFlags out = static_cast<VkPipelineStageFlags>(s & 0x1FFFFull);
    if (s & (rhi::stage::Copy | rhi::stage::Resolve | rhi::stage::Blit | rhi::stage::Clear)) out |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (s & (rhi::stage::IndexInput | rhi::stage::VertexAttributeInput)) out |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    if (!out) out = src ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    return out;
}
VkAccessFlags legacyAccess(rhi::Access a) {
    VkAccessFlags out = static_cast<VkAccessFlags>(a & 0x1FFFFull);
    if (a & (rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead)) out |= VK_ACCESS_SHADER_READ_BIT;
    if (a & rhi::access::ShaderStorageWrite) out |= VK_ACCESS_SHADER_WRITE_BIT;
    return out;
}

}  // namespace

bool VulkanContext::PassKey::operator==(const PassKey& o) const {
    if (count != o.count || samples != o.samples || hasDepth != o.hasDepth) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (formats[i] != o.formats[i] || load[i] != o.load[i] || store[i] != o.store[i] || layouts[i] != o.layouts[i]) return false;
    return true;
}

VkRenderPass VulkanContext::renderPassFor(const PassKey& key) {
    for (const auto& [k, pass] : renderPasses_)
        if (k == key) return pass;
    VkAttachmentDescription att[9]{};
    VkAttachmentReference colors[8]{};
    VkAttachmentReference depth{};
    const uint32_t colorCount = key.hasDepth ? key.count - 1 : key.count;
    for (uint32_t i = 0; i < key.count; ++i) {
        att[i].format = key.formats[i];
        att[i].samples = static_cast<VkSampleCountFlagBits>(key.samples);
        att[i].loadOp = static_cast<VkAttachmentLoadOp>(key.load[i]);
        // STORE_OP_NONE (read-only depth) needs an extension: storing keeps the content the same way
        att[i].storeOp = key.store[i] == 1 ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        att[i].stencilLoadOp = rhi::hasStencil(static_cast<rhi::Format>(key.formats[i])) ? att[i].loadOp : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[i].stencilStoreOp = rhi::hasStencil(static_cast<rhi::Format>(key.formats[i])) ? att[i].storeOp : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        // the render graph puts images in the attachment layout before the pass and expects them there after it
        att[i].initialLayout = key.layouts[i];
        att[i].finalLayout = key.layouts[i];
        if (i < colorCount) colors[i] = {i, key.layouts[i]};
        else depth = {i, key.layouts[i]};
    }
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = colorCount;
    sub.pColorAttachments = colors;
    sub.pDepthStencilAttachment = key.hasDepth ? &depth : nullptr;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = key.count;
    ci.pAttachments = att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (vkCreateRenderPass(device_, &ci, nullptr, &pass) != VK_SUCCESS) logError("Vulkan: render pass could not be created");
    renderPasses_.emplace_back(key, pass);
    return pass;
}

VkRenderPass VulkanContext::compatiblePass(std::span<const rhi::Format> colors, rhi::Format depth, uint32_t samples) {
    // compatibility only looks at formats and sample counts: load / store / layouts are the usual ones
    PassKey key;
    key.samples = std::max(samples, 1u);
    for (rhi::Format f : colors) {
        key.formats[key.count] = vk(f);
        key.load[key.count] = VK_ATTACHMENT_LOAD_OP_LOAD;
        key.layouts[key.count++] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (depth != rhi::Format::Undefined) {
        key.hasDepth = true;
        key.formats[key.count] = vk(depth);
        key.load[key.count] = VK_ATTACHMENT_LOAD_OP_LOAD;
        key.layouts[key.count++] = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    return renderPassFor(key);
}

VkFramebuffer VulkanContext::framebufferFor(VkRenderPass pass, const VkImageView* views, uint32_t count, uint32_t width, uint32_t height) {
    for (const FramebufferEntry& e : framebuffers_)
        if (e.pass == pass && e.count == count && e.width == width && e.height == height &&
            std::equal(views, views + count, e.views))
            return e.framebuffer;
    FramebufferEntry e;
    e.pass = pass;
    e.count = count;
    e.width = width;
    e.height = height;
    std::copy(views, views + count, e.views);
    VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    ci.renderPass = pass;
    ci.attachmentCount = count;
    ci.pAttachments = views;
    ci.width = width;
    ci.height = height;
    ci.layers = 1;
    if (vkCreateFramebuffer(device_, &ci, nullptr, &e.framebuffer) != VK_SUCCESS) logError("Vulkan: framebuffer could not be created");
    framebuffers_.push_back(e);
    return e.framebuffer;
}

void VulkanContext::beginLegacyPass(VkCommandBuffer cmd, const rhi::RenderingInfo& info) {
    PassKey key;
    key.samples = std::max(info.samples, 1u);
    VkImageView views[9];
    VkClearValue clears[9]{};
    for (uint32_t i = 0; i < info.colorCount; ++i) {
        const rhi::ColorTarget& t = info.colors[i];
        if (!t.view) continue;  // an empty slot: not an attachment of the render pass
        key.formats[key.count] = vk(info.colorFormats[i]);
        key.load[key.count] = static_cast<uint8_t>(t.load);
        key.store[key.count] = t.store == rhi::StoreOp::DontCare ? 1 : 0;
        key.layouts[key.count] = vk(t.layout);
        std::memcpy(clears[key.count].color.float32, t.clear, sizeof t.clear);
        views[key.count++] = vk(t.view);
    }
    if (info.hasDepth) {
        key.hasDepth = true;
        key.formats[key.count] = vk(info.depthFormat);
        key.load[key.count] = static_cast<uint8_t>(info.depth.load);
        key.store[key.count] = info.depth.store == rhi::StoreOp::DontCare ? 1 : 0;
        key.layouts[key.count] = vk(info.depth.layout);
        clears[key.count].depthStencil = {info.depth.clearDepth, info.depth.clearStencil};
        views[key.count++] = vk(info.depth.view);
    }
    const VkRenderPass pass = renderPassFor(key);
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = pass;
    bi.framebuffer = framebufferFor(pass, views, key.count, info.width, info.height);
    bi.renderArea = {{0, 0}, {info.width, info.height}};
    bi.clearValueCount = key.count;
    bi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
}

void VulkanContext::legacyBarrier(VkCommandBuffer cmd, const uint8_t* d) {
    const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
    const uint8_t* p = d + sizeof(rhi::cmd::BarrierCmd);
    VkPipelineStageFlags src = 0, dst = 0;
    imageBarriersV1_.resize(c.textures);
    for (uint32_t i = 0; i < c.textures; ++i, p += sizeof(rhi::TextureBarrier)) {
        const auto b = rhi::readCmd<rhi::TextureBarrier>(p);
        VkImageMemoryBarrier& o = imageBarriersV1_[i];
        o = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        o.srcAccessMask = legacyAccess(b.srcAccess);
        o.dstAccessMask = legacyAccess(b.dstAccess);
        o.oldLayout = vk(b.oldLayout);
        o.newLayout = vk(b.newLayout);
        o.srcQueueFamilyIndex = o.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        o.image = vk(b.texture);
        o.subresourceRange = range(b.aspect, b.baseMip, b.mipCount, b.baseLayer, b.layerCount);
        src |= legacyStages(b.srcStages, true);
        dst |= legacyStages(b.dstStages, false);
    }
    bufferBarriersV1_.resize(c.buffers);
    for (uint32_t i = 0; i < c.buffers; ++i, p += sizeof(rhi::BufferBarrier)) {
        const auto b = rhi::readCmd<rhi::BufferBarrier>(p);
        VkBufferMemoryBarrier& o = bufferBarriersV1_[i];
        o = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        o.srcAccessMask = legacyAccess(b.srcAccess);
        o.dstAccessMask = legacyAccess(b.dstAccess);
        o.srcQueueFamilyIndex = o.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        o.buffer = vk(b.buffer);
        o.offset = b.offset;
        o.size = b.size == UINT64_MAX ? VK_WHOLE_SIZE : b.size;
        src |= legacyStages(b.srcStages, true);
        dst |= legacyStages(b.dstStages, false);
    }
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    for (uint32_t i = 0; i < c.memory; ++i, p += sizeof(rhi::MemoryBarrier)) {
        const auto b = rhi::readCmd<rhi::MemoryBarrier>(p);
        memory.srcAccessMask |= legacyAccess(b.srcAccess);
        memory.dstAccessMask |= legacyAccess(b.dstAccess);
        src |= legacyStages(b.srcStages, true);
        dst |= legacyStages(b.dstStages, false);
    }
    vkCmdPipelineBarrier(cmd, src, dst, 0, c.memory ? 1 : 0, c.memory ? &memory : nullptr, c.buffers, bufferBarriersV1_.data(), c.textures,
                         imageBarriersV1_.data());
}

// ================================================================================ command lists

void VulkanContext::record(VkCommandBuffer cmd, const rhi::CommandList& list) { translate(cmd, list, 0, nullptr); }

// What stays bound from one pass to the next. A command that replaces an earlier one entirely takes it out; the others keep
// their order, so that binding them again gives the same state.
void VulkanContext::keepState(rhi::cmd::Op op, const uint8_t* d) {
    using namespace rhi::cmd;
    const auto replaces = [&](const RecordedCommand& old) {
        if (old.op != op) return false;
        switch (op) {
            case Op::BindPipeline: return rhi::readCmd<BindPipeline>(d).point == rhi::readCmd<BindPipeline>(old.data).point;
            case Op::BindSets: {
                const auto a = rhi::readCmd<BindSets>(d), b = rhi::readCmd<BindSets>(old.data);
                return a.point == b.point && a.firstSet <= b.firstSet && a.firstSet + a.setCount >= b.firstSet + b.setCount;
            }
            case Op::PushConstants: {
                const auto a = rhi::readCmd<PushConstants>(d), b = rhi::readCmd<PushConstants>(old.data);
                return a.stages == b.stages && a.offset <= b.offset && a.offset + a.size >= b.offset + b.size;
            }
            case Op::BindVertexBuffers: {
                const auto a = rhi::readCmd<BindVertexBuffers>(d), b = rhi::readCmd<BindVertexBuffers>(old.data);
                return a.first <= b.first && a.first + a.count >= b.first + b.count;
            }
            default: return true;  // the index buffer, the viewport, the scissor: one each
        }
    };
    std::erase_if(boundState_, replaces);
    boundState_.push_back({op, d});
}

VkCommandBuffer VulkanContext::translate(VkCommandBuffer cmd, const rhi::CommandList& list, uint32_t parts, uint32_t* split) {
    using namespace rhi::cmd;
    rhi::CommandList::Reader reader(list);
    Op op;
    const uint8_t* d;
    skipGraphics_ = skipCompute_ = false;
    const uint32_t perPart = split ? std::max(1u, (frameWork_ + parts - 1) / parts) : 0;
    uint32_t work = 0, inPart = 0;
    bool rendering = false;
    size_t next = 0;  // in again_
    boundState_.clear();
    again_.clear();
    for (;;) {
        if (next < again_.size()) {  // a new part: first what was bound, then the command it begins with
            op = again_[next].op;
            d = again_[next++].data;
        } else {
            if (!reader.next(op, d)) break;
            if (split) {
                switch (op) {
                    case Op::BindPipeline:
                    case Op::BindSets:
                    case Op::PushConstants:
                    case Op::BindVertexBuffers:
                    case Op::BindIndexBuffer:
                    case Op::SetViewport:
                    case Op::SetScissor: keepState(op, d); break;
                    case Op::Barrier:
                    case Op::BeginRendering:
                    case Op::BeginLabel:
                        if (!rendering && inPart >= perPart) {
                            vkEndCommandBuffer(cmd);
                            cmd = beginPart((*split)++);
                            inPart = 0;
                            again_ = boundState_;
                            again_.push_back({op, d});
                            next = 0;
                        }
                        if (op == Op::BeginRendering) rendering = true, ++inPart, ++work;
                        if (next < again_.size()) continue;
                        break;
                    case Op::EndRendering: rendering = false; break;
                    case Op::Dispatch:
                    case Op::DispatchIndirect:
                    case Op::CopyBuffer:
                    case Op::CopyBufferToTexture:
                    case Op::CopyTextureToBuffer:
                    case Op::CopyTexture:
                    case Op::BuildBottomLevel:
                    case Op::BuildTopLevel:
                    case Op::Native: ++inPart, ++work; break;
                    default: break;
                }
            }
        }
        switch (op) {
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<BindPipeline>(d);
                VulkanPipeline* p = pipelineRec(c.pipeline);
                uint8_t status = p->status.load(std::memory_order_acquire);
                if (status == rhi::PipelineRecordBase::Pending) {  // still compiling: this frame needs it now
                    waitPipelineJob(p->job);
                    status = p->status.load(std::memory_order_acquire);
                }
                const bool usable = status == rhi::PipelineRecordBase::Ready;  // a failed compile: its draws are skipped
                (c.point == rhi::BindPoint::Compute ? skipCompute_ : skipGraphics_) = !usable;
                if (usable) vkCmdBindPipeline(cmd, static_cast<VkPipelineBindPoint>(c.point), p->native);
                break;
            }
            case Op::BindSets: {
                const auto c = rhi::readCmd<BindSets>(d);
                const uint8_t* p = d + sizeof(BindSets);
                sets_.resize(c.setCount);
                for (uint32_t i = 0; i < c.setCount; ++i) sets_[i] = vk(rhi::readCmd<rhi::ResourceSet>(p + i * sizeof(rhi::ResourceSet)));
                const uint32_t* offsets = reinterpret_cast<const uint32_t*>(p + c.setCount * sizeof(rhi::ResourceSet));
                vkCmdBindDescriptorSets(cmd, static_cast<VkPipelineBindPoint>(c.point), vk(c.layout), c.firstSet, c.setCount, sets_.data(),
                                        c.offsetCount, c.offsetCount ? offsets : nullptr);
                break;
            }
            case Op::PushConstants: {
                const auto c = rhi::readCmd<PushConstants>(d);
                vkCmdPushConstants(cmd, vk(c.layout), c.stages, c.offset, c.size, d + sizeof(PushConstants));
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<BindVertexBuffers>(d);
                const uint8_t* p = d + sizeof(BindVertexBuffers);
                vertexBuffers_.resize(c.count);
                vertexOffsets_.resize(c.count);
                for (uint32_t i = 0; i < c.count; ++i) vertexBuffers_[i] = vk(rhi::readCmd<rhi::Buffer>(p + i * sizeof(rhi::Buffer)));
                std::memcpy(vertexOffsets_.data(), p + c.count * sizeof(rhi::Buffer), c.count * sizeof(uint64_t));
                vkCmdBindVertexBuffers(cmd, c.first, c.count, vertexBuffers_.data(), vertexOffsets_.data());
                break;
            }
            case Op::BindIndexBuffer: {
                const auto c = rhi::readCmd<BindIndexBuffer>(d);
                vkCmdBindIndexBuffer(cmd, vk(c.buffer), c.offset, static_cast<VkIndexType>(c.type));
                break;
            }
            case Op::Draw: {
                if (skipGraphics_) break;
                const auto c = rhi::readCmd<Draw>(d);
                vkCmdDraw(cmd, c.vertexCount, c.instanceCount, c.firstVertex, c.firstInstance);
                break;
            }
            case Op::DrawIndexed: {
                if (skipGraphics_) break;
                const auto c = rhi::readCmd<DrawIndexed>(d);
                vkCmdDrawIndexed(cmd, c.indexCount, c.instanceCount, c.firstIndex, c.vertexOffset, c.firstInstance);
                break;
            }
            case Op::DrawIndirect: {
                if (skipGraphics_) break;
                const auto c = rhi::readCmd<DrawIndirect>(d);
                if (c.drawCount > 1 && !caps_.multiDrawIndirect) {  // one call per record (Caps::multiDrawIndirect)
                    for (uint32_t i = 0; i < c.drawCount; ++i) vkCmdDrawIndirect(cmd, vk(c.buffer), c.offset + uint64_t{i} * c.stride, 1, c.stride);
                    break;
                }
                if (everyDraw_) {  // (see fillCaps)
                    vkCmdDrawIndirectCount(cmd, vk(c.buffer), c.offset, vk(everyDraw_), 0, std::min(c.drawCount, maxIndirectDraws_), c.stride);
                    break;
                }
                for (uint32_t i = 0; i < c.drawCount; i += maxIndirectDraws_)
                    vkCmdDrawIndirect(cmd, vk(c.buffer), c.offset + uint64_t{i} * c.stride, std::min(c.drawCount - i, maxIndirectDraws_), c.stride);
                break;
            }
            case Op::DrawIndexedIndirect: {
                if (skipGraphics_) break;
                const auto c = rhi::readCmd<DrawIndirect>(d);
                if (c.drawCount > 1 && !caps_.multiDrawIndirect) {
                    for (uint32_t i = 0; i < c.drawCount; ++i)
                        vkCmdDrawIndexedIndirect(cmd, vk(c.buffer), c.offset + uint64_t{i} * c.stride, 1, c.stride);
                    break;
                }
                if (everyDraw_) {  // (see fillCaps)
                    vkCmdDrawIndexedIndirectCount(cmd, vk(c.buffer), c.offset, vk(everyDraw_), 0, std::min(c.drawCount, maxIndirectDraws_), c.stride);
                    break;
                }
                for (uint32_t i = 0; i < c.drawCount; i += maxIndirectDraws_)
                    vkCmdDrawIndexedIndirect(cmd, vk(c.buffer), c.offset + uint64_t{i} * c.stride, std::min(c.drawCount - i, maxIndirectDraws_), c.stride);
                break;
            }
            case Op::DrawIndexedIndirectCount: {
                if (skipGraphics_ || !caps_.drawIndirectCount) break;
                const auto c = rhi::readCmd<DrawIndirectCount>(d);
                vkCmdDrawIndexedIndirectCount(cmd, vk(c.buffer), c.offset, vk(c.countBuffer), c.countOffset, std::min(c.maxDraws, maxIndirectDraws_), c.stride);
                break;
            }
            case Op::Dispatch: {
                if (skipCompute_) break;
                const auto c = rhi::readCmd<Dispatch>(d);
                vkCmdDispatch(cmd, c.x, c.y, c.z);
                break;
            }
            case Op::DispatchIndirect: {
                if (skipCompute_) break;
                const auto c = rhi::readCmd<DispatchIndirect>(d);
                vkCmdDispatchIndirect(cmd, vk(c.buffer), c.offset);
                break;
            }
            case Op::SetViewport: {
                const auto v = rhi::readCmd<rhi::Viewport>(d);
                const VkViewport vp{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
                vkCmdSetViewport(cmd, 0, 1, &vp);
                break;
            }
            case Op::SetScissor: {
                const auto r = rhi::readCmd<rhi::Rect>(d);
                const VkRect2D sc{{r.x, r.y}, {r.width, r.height}};
                vkCmdSetScissor(cmd, 0, 1, &sc);
                break;
            }
            case Op::BeginRendering: {
                const auto info = rhi::readCmd<rhi::RenderingInfo>(d);
                if (!useDynamicRendering_) {
                    beginLegacyPass(cmd, info);
                    break;
                }
                VkRenderingAttachmentInfo colors[8];
                for (uint32_t i = 0; i < info.colorCount; ++i) {
                    const rhi::ColorTarget& t = info.colors[i];
                    colors[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                    colors[i].imageView = vk(t.view);
                    colors[i].imageLayout = vk(t.layout);
                    colors[i].loadOp = static_cast<VkAttachmentLoadOp>(t.load);
                    colors[i].storeOp = static_cast<VkAttachmentStoreOp>(t.store);
                    std::memcpy(colors[i].clearValue.color.float32, t.clear, sizeof t.clear);
                }
                VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                ri.renderArea = {{0, 0}, {info.width, info.height}};
                ri.layerCount = 1;
                ri.colorAttachmentCount = info.colorCount;
                ri.pColorAttachments = colors;
                if (info.hasDepth) {
                    depth.imageView = vk(info.depth.view);
                    depth.imageLayout = vk(info.depth.layout);
                    depth.loadOp = static_cast<VkAttachmentLoadOp>(info.depth.load);
                    depth.storeOp = static_cast<VkAttachmentStoreOp>(info.depth.store);
                    depth.clearValue.depthStencil = {info.depth.clearDepth, info.depth.clearStencil};
                    ri.pDepthAttachment = &depth;
                    if (info.depth.stencil) ri.pStencilAttachment = &depth;
                }
                vkCmdBeginRendering(cmd, &ri);
                break;
            }
            case Op::EndRendering:
                if (useDynamicRendering_) vkCmdEndRendering(cmd);
                else vkCmdEndRenderPass(cmd);
                break;
            case Op::Barrier: {
                if (!useSync2_) {
                    legacyBarrier(cmd, d);
                    break;
                }
                const auto c = rhi::readCmd<BarrierCmd>(d);
                const uint8_t* p = d + sizeof(BarrierCmd);
                imageBarriers_.resize(c.textures);
                for (uint32_t i = 0; i < c.textures; ++i, p += sizeof(rhi::TextureBarrier)) {
                    const auto b = rhi::readCmd<rhi::TextureBarrier>(p);
                    VkImageMemoryBarrier2& o = imageBarriers_[i];
                    o = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                    o.srcStageMask = b.srcStages;
                    o.srcAccessMask = b.srcAccess;
                    o.dstStageMask = b.dstStages;
                    o.dstAccessMask = b.dstAccess;
                    o.oldLayout = vk(b.oldLayout);
                    o.newLayout = vk(b.newLayout);
                    o.srcQueueFamilyIndex = o.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    o.image = vk(b.texture);
                    o.subresourceRange = range(b.aspect, b.baseMip, b.mipCount, b.baseLayer, b.layerCount);
                }
                bufferBarriers_.resize(c.buffers);
                for (uint32_t i = 0; i < c.buffers; ++i, p += sizeof(rhi::BufferBarrier)) {
                    const auto b = rhi::readCmd<rhi::BufferBarrier>(p);
                    VkBufferMemoryBarrier2& o = bufferBarriers_[i];
                    o = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
                    o.srcStageMask = b.srcStages;
                    o.srcAccessMask = b.srcAccess;
                    o.dstStageMask = b.dstStages;
                    o.dstAccessMask = b.dstAccess;
                    o.srcQueueFamilyIndex = o.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    o.buffer = vk(b.buffer);
                    o.offset = b.offset;
                    o.size = b.size == UINT64_MAX ? VK_WHOLE_SIZE : b.size;
                }
                memoryBarriers_.resize(c.memory);
                for (uint32_t i = 0; i < c.memory; ++i, p += sizeof(rhi::MemoryBarrier)) {
                    const auto b = rhi::readCmd<rhi::MemoryBarrier>(p);
                    VkMemoryBarrier2& o = memoryBarriers_[i];
                    o = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                    o.srcStageMask = b.srcStages;
                    o.srcAccessMask = b.srcAccess;
                    o.dstStageMask = b.dstStages;
                    o.dstAccessMask = b.dstAccess;
                }
                VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dep.imageMemoryBarrierCount = c.textures;
                dep.pImageMemoryBarriers = imageBarriers_.data();
                dep.bufferMemoryBarrierCount = c.buffers;
                dep.pBufferMemoryBarriers = bufferBarriers_.data();
                dep.memoryBarrierCount = c.memory;
                dep.pMemoryBarriers = memoryBarriers_.data();
                vkCmdPipelineBarrier2(cmd, &dep);
                break;
            }
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<CopyBuffer>(d);
                bufferCopies_.resize(c.count);
                for (uint32_t i = 0; i < c.count; ++i) {
                    const auto r = rhi::readCmd<rhi::BufferCopy>(d + sizeof(CopyBuffer) + i * sizeof(rhi::BufferCopy));
                    bufferCopies_[i] = {r.srcOffset, r.dstOffset, r.size};
                }
                vkCmdCopyBuffer(cmd, vk(c.src), vk(c.dst), c.count, bufferCopies_.data());
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<CopyBufferTexture>(d);
                bufferImageCopies_.resize(c.count);
                for (uint32_t i = 0; i < c.count; ++i) {
                    const auto r = rhi::readCmd<rhi::BufferTextureCopy>(d + sizeof(CopyBufferTexture) + i * sizeof(rhi::BufferTextureCopy));
                    VkBufferImageCopy& o = bufferImageCopies_[i];
                    o.bufferOffset = r.bufferOffset;
                    o.bufferRowLength = r.bufferRowLength;
                    o.bufferImageHeight = r.bufferImageHeight;
                    o.imageSubresource = layers(r.texture);
                    o.imageOffset = {r.texture.x, r.texture.y, r.texture.z};
                    o.imageExtent = {r.texture.width, r.texture.height, r.texture.depth};
                }
                if (op == Op::CopyBufferToTexture)
                    vkCmdCopyBufferToImage(cmd, vk(c.buffer), vk(c.texture), vk(c.layout), c.count, bufferImageCopies_.data());
                else
                    vkCmdCopyImageToBuffer(cmd, vk(c.texture), vk(c.layout), vk(c.buffer), c.count, bufferImageCopies_.data());
                break;
            }
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<CopyTexture>(d);
                imageCopies_.resize(c.count);
                for (uint32_t i = 0; i < c.count; ++i) {
                    const auto r = rhi::readCmd<rhi::TextureCopy>(d + sizeof(CopyTexture) + i * sizeof(rhi::TextureCopy));
                    VkImageCopy& o = imageCopies_[i];
                    o.srcSubresource = layers(r.src);
                    o.srcOffset = {r.src.x, r.src.y, r.src.z};
                    o.dstSubresource = layers(r.dst);
                    o.dstOffset = {r.dst.x, r.dst.y, r.dst.z};
                    o.extent = {r.src.width, r.src.height, r.src.depth};
                }
                vkCmdCopyImage(cmd, vk(c.src), vk(c.srcLayout), vk(c.dst), vk(c.dstLayout), c.count, imageCopies_.data());
                break;
            }
            case Op::BuildBottomLevel:
            case Op::BuildTopLevel:
                if (caps_.rayQuery) buildAccelerationStructure(cmd, op, d);
                break;
            case Op::FillBuffer: {
                const auto c = rhi::readCmd<FillBuffer>(d);
                vkCmdFillBuffer(cmd, vk(c.buffer), c.offset, c.size == UINT64_MAX ? VK_WHOLE_SIZE : c.size, c.value);
                break;
            }
            case Op::UpdateBuffer: {
                const auto c = rhi::readCmd<UpdateBuffer>(d);
                vkCmdUpdateBuffer(cmd, vk(c.buffer), c.offset, c.size, d + sizeof(UpdateBuffer));
                break;
            }
            case Op::ClearColor: {
                const auto c = rhi::readCmd<ClearColor>(d);
                VkClearColorValue value;
                std::memcpy(value.float32, c.color, sizeof c.color);
                const VkImageSubresourceRange r = range(rhi::aspect::Color, c.baseMip, c.mipCount, c.baseLayer, c.layerCount);
                vkCmdClearColorImage(cmd, vk(c.texture), vk(c.layout), &value, 1, &r);
                break;
            }
            case Op::ClearDepth: {
                const auto c = rhi::readCmd<ClearDepth>(d);
                const VkClearDepthStencilValue value{c.depth, c.stencil};
                const VkImageSubresourceRange r = range(c.aspect, 0, UINT32_MAX, 0, UINT32_MAX);
                vkCmdClearDepthStencilImage(cmd, vk(c.texture), vk(c.layout), &value, 1, &r);
                break;
            }
            case Op::ClearAttachments: {
                const auto c = rhi::readCmd<ClearAttachments>(d);
                VkClearAttachment a[9];
                const uint8_t* p = d + sizeof(ClearAttachments);
                const uint32_t na = std::min(c.attachments, 9u);
                for (uint32_t i = 0; i < na; ++i) {
                    const auto in = rhi::readCmd<rhi::ClearAttachment>(p + i * sizeof(rhi::ClearAttachment));
                    a[i].aspectMask = in.aspect;
                    a[i].colorAttachment = in.colorIndex;
                    if (in.aspect & rhi::aspect::Color) std::memcpy(a[i].clearValue.color.float32, in.color, sizeof in.color);
                    else a[i].clearValue.depthStencil = {in.depth, in.stencil};
                }
                p += c.attachments * sizeof(rhi::ClearAttachment);
                VkClearRect rects[8];
                const uint32_t nr = std::min(c.rects, 8u);
                for (uint32_t i = 0; i < nr; ++i) {
                    const auto in = rhi::readCmd<rhi::ClearRect>(p + i * sizeof(rhi::ClearRect));
                    rects[i] = {{{in.rect.x, in.rect.y}, {in.rect.width, in.rect.height}}, in.baseLayer, in.layerCount};
                }
                vkCmdClearAttachments(cmd, na, a, nr, rects);
                break;
            }
            case Op::ResetQueries: {
                const auto c = rhi::readCmd<ResetQueries>(d);
                vkCmdResetQueryPool(cmd, vk(c.pool), c.first, c.count);
                break;
            }
            case Op::WriteTimestamp: {
                const auto c = rhi::readCmd<WriteTimestamp>(d);
                if (useSync2_) vkCmdWriteTimestamp2(cmd, c.stages, vk(c.pool), c.index);
                else vkCmdWriteTimestamp(cmd, static_cast<VkPipelineStageFlagBits>(c.stages == rhi::stage::TopOfPipe ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT), vk(c.pool), c.index);
                break;
            }
            case Op::Native: {
                const auto c = rhi::readCmd<Native>(d);
                c.fn(cmd, c.user);
                break;
            }
            case Op::BeginLabel:
            case Op::Marker: {
                if (!caps_.debugMarkers) break;
                const auto c = rhi::readCmd<Label>(d);
                VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
                label.pLabelName = rhi::cmd::labelText(d);
                if (c.color)
                    for (int i = 0; i < 4; ++i) label.color[i] = static_cast<float>((c.color >> (24 - 8 * i)) & 0xFF) / 255.0f;
                if (op == Op::BeginLabel) vkCmdBeginDebugUtilsLabelEXT(cmd, &label);
                else vkCmdInsertDebugUtilsLabelEXT(cmd, &label);
                break;
            }
            case Op::EndLabel:
                if (caps_.debugMarkers) vkCmdEndDebugUtilsLabelEXT(cmd);
                break;
            case Op::ObjectTag: break;  // for the Frame Debugger only
        }
    }
    if (split) frameWork_ = work;
    return cmd;
}

}  // namespace me::render
