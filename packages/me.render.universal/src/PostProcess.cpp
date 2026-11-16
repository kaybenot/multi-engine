#include "PostProcess.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

// Must match PostParams in shaders/post.slang (float4s only).
struct PostParams {
    float screen[4];
    float exposureA[4], exposureB[4], exposureC[4];
    float histogram[4];
    float bloomA[4], bloomB[4];
    float dirt[4];
    float grade0[4], grade1[4], grade2[4];
    float lift[4], gamma[4], gain[4];
    float smhShadows[4], smhMidtones[4], smhHighlights[4], smhRanges[4];
    float splitShadows[4], splitHighlights[4];
    float tonemap[4];
    float lutParams[4];
    float vignette0[4], vignette1[4];
    float lens[4];
    float grain[4];
    float output[4];
};
static_assert(sizeof(PostParams) == 27 * 16);

struct PostPush {
    float a[4];
    float b[4];
};

constexpr uint32_t kBins = 128;
constexpr uint32_t kSetsPerPool = 32;
constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

std::vector<uint32_t> readSpirv(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const size_t size = static_cast<size_t>(file.tellg());
    if (size == 0 || size % 4 != 0) return {};
    std::vector<uint32_t> words(size / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(size));
    return words;
}

float luma(const std::array<float, 4>& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

// A trackball (rgb around 1, w offset) as a multiplier: the color's hue at constant brightness,
// scaled by 2^w.
void trackballMultiplier(const std::array<float, 4>& t, float out[4]) {
    const float l = std::max(luma(t), 1e-4f);
    for (int i = 0; i < 3; ++i) out[i] = std::max((1.0f + (t[static_cast<size_t>(i)] / l - 1.0f) * 0.5f) * std::exp2(t[3]), 0.0f);
    out[3] = 0;
}

// White balance as LMS coefficients (chromatic adaptation in LMS cone space).
void whiteBalanceCoefficients(float temperature, float tint, float out[4]) {
    const float t1 = temperature / 65.0f, t2 = tint / 65.0f;
    const float x = 0.31271f - t1 * (t1 < 0.0f ? 0.1f : 0.05f);
    const float y = 2.87f * x - 3.0f * x * x - 0.27509507f + t2 * 0.05f;
    auto xyToLms = [](float x, float y, float lms[3]) {
        const float Y = 1.0f, X = Y * x / y, Z = Y * (1.0f - x - y) / y;
        lms[0] = 0.7328f * X + 0.4296f * Y - 0.1624f * Z;
        lms[1] = -0.7036f * X + 1.6975f * Y + 0.0061f * Z;
        lms[2] = 0.0030f * X + 0.0136f * Y + 0.9834f * Z;
    };
    const float w1[3] = {0.949237f, 1.03542f, 1.08728f};  // D65
    float w2[3];
    xyToLms(x, y, w2);
    for (int i = 0; i < 3; ++i) out[i] = w1[i] / w2[i];
    out[3] = 0;
}

uint64_t hashBytes(const void* data, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

float fixedExposure(const ExposureSettings& e) {
    const float ev = e.mode == static_cast<int32_t>(ExposureMode::PhysicalCamera) ? ev100FromCamera(e.aperture, e.shutterSpeed, e.iso) : e.fixedEV;
    return exposureFromEV100(ev - e.compensation);
}

}  // namespace

PostProcess::~PostProcess() = default;

// ================================================================================== resources

bool PostProcess::createBuffer(Buffer& out, size_t bytes, VkBufferUsageFlags usage, bool hostVisible, bool readback) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    if (hostVisible) {
        ai.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                   (readback ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    }
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx_->allocator(), &bi, &ai, &out.buffer, &out.allocation, &info) != VK_SUCCESS) return false;
    out.mapped = info.pMappedData;
    out.size = bytes;
    return true;
}

void PostProcess::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    Buffer old = b;
    b = Buffer{};
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([allocator, old] { vmaDestroyBuffer(allocator, old.buffer, old.allocation); });
}

bool PostProcess::createImage(Image& out, VkFormat format, VkImageUsageFlags usage, uint32_t width, uint32_t height) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &out.image, &out.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(ctx_->device(), &vci, nullptr, &out.view) == VK_SUCCESS;
}

void PostProcess::destroyImage(Image& image) {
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

// ================================================================================== init

bool PostProcess::init(VulkanContext& context, const std::string& shaderDirectory, std::string* error) {
    bindVulkan(context);
    ctx_ = &context;
    VkDevice device = ctx_->device();
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(ctx_->physicalDevice(), &props);
    uniformAlignment_ = std::max<size_t>(16, props.limits.minUniformBufferOffsetAlignment);

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.0f;
    if (vkCreateSampler(device, &si, nullptr, &linear_) != VK_SUCCESS) {
        if (error) *error = "vkCreateSampler (post-processing)";
        return false;
    }
    const VkShaderStageFlags stages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[8]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    for (uint32_t i = 1; i <= 4; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, &linear_};
    b[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
    b[6] = {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    b[7] = {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 8;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(device, &lci, nullptr, &setLayout_) != VK_SUCCESS) {
        if (error) *error = "vkCreateDescriptorSetLayout (post-processing)";
        return false;
    }
    VkPushConstantRange range{stages, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &setLayout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device, &pli, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "vkCreatePipelineLayout (post-processing)";
        return false;
    }

    shaderDirectory_ = shaderDirectory;
    histogram_ = computePipeline("post.csHistogram");
    exposure_ = computePipeline("post.csExposure");
    bloomDown_ = computePipeline("post.csBloomDown");
    bloomUp_ = computePipeline("post.csBloomUp");
    lut_ = computePipeline("post.csLut");
    if (!histogram_ || !exposure_ || !bloomDown_ || !bloomUp_ || !lut_ || !module("post.vsPost") || !module("post.psUber")) {
        if (error) *error = "post-processing shaders (post.*.spv)";
        return false;
    }

    // placeholders for unused bindings
    if (!createImage(dummySampled_, kHdrFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1, 1) ||
        !createImage(dummyStorage_, kHdrFormat, VK_IMAGE_USAGE_STORAGE_BIT, 1, 1) ||
        !createBuffer(dummyBuffer_, 1024, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false)) {
        if (error) *error = "post-processing placeholders";
        return false;
    }
    ctx_->immediate([&](VkCommandBuffer cmd) {
        VulkanContext::imageBarrier(cmd, dummySampled_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearColorValue black{};
        VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, dummySampled_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &r);
        VulkanContext::imageBarrier(cmd, dummySampled_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        VulkanContext::imageBarrier(cmd, dummyStorage_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                    VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdFillBuffer(cmd, dummyBuffer_.buffer, 0, VK_WHOLE_SIZE, 0);
    });
    ready_ = true;
    return true;
}

void PostProcess::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    for (auto& [id, t] : targets_) {
        destroyBuffer(t.exposure);
        for (Buffer& r : t.readback) destroyBuffer(r);
        destroyImage(t.lut);
        for (Image& h : t.history) destroyImage(h);
    }
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device, p, nullptr);
        f.pools.clear();
        for (Buffer& b : f.uniforms) destroyBuffer(b);
        f.uniforms.clear();
    }
    destroyImage(dummySampled_);
    destroyImage(dummyStorage_);
    destroyBuffer(dummyBuffer_);
    for (auto& [key, p] : graphics_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    graphics_.clear();
    for (auto& [key, p] : compute_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    compute_.clear();
    histogram_ = exposure_ = bloomDown_ = bloomUp_ = lut_ = VK_NULL_HANDLE;
    for (auto& [key, m] : modules_)
        if (m) vkDestroyShaderModule(device, m, nullptr);
    modules_.clear();
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (linear_) vkDestroySampler(device, linear_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    linear_ = VK_NULL_HANDLE;
    ready_ = false;
}

void PostProcess::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyBuffer(it->second.exposure);
    for (Buffer& r : it->second.readback) destroyBuffer(r);
    destroyImage(it->second.lut);
    for (Image& h : it->second.history) destroyImage(h);
    targets_.erase(it);
}

VkShaderModule PostProcess::module(const std::string& entry) {
    if (auto it = modules_.find(entry); it != modules_.end()) return it->second;
    const std::vector<uint32_t> code = readSpirv(shaderDirectory_ + "/" + entry + ".spv");
    VkShaderModule m = VK_NULL_HANDLE;
    if (!code.empty()) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = code.size() * 4;
        ci.pCode = code.data();
        if (vkCreateShaderModule(ctx_->device(), &ci, nullptr, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
    }
    if (!m) logError("post-processing: shader {}.spv is missing or invalid", entry);
    modules_[entry] = m;
    return m;
}

static std::string entryName(const std::string& entry) { return entry.substr(entry.find('.') + 1); }

VkPipeline PostProcess::computePipeline(const std::string& entry) {
    if (auto it = compute_.find(entry); it != compute_.end()) return it->second;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (VkShaderModule m = module(entry)) {
        const std::string name = entryName(entry);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = m;
        ci.stage.pName = name.c_str();
        ci.layout = layout_;
        if (vkCreateComputePipelines(ctx_->device(), VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    }
    compute_[entry] = pipeline;
    return pipeline;
}

VkPipeline PostProcess::graphicsPipeline(const std::string& entry, VkFormat format, VkFormat depthFormat, bool writeColor) {
    std::string key = entry + "/" + std::to_string(static_cast<int>(format));
    if (depthFormat != VK_FORMAT_UNDEFINED) key += "/d" + std::to_string(static_cast<int>(depthFormat));
    if (!writeColor) key += "/nc";
    if (auto it = graphics_.find(key); it != graphics_.end()) return it->second;
    VkShaderModule vs = module("post.vsPost"), ps = module(entry);
    const std::string psName = entryName(entry);
    if (!vs || !ps) {
        graphics_[key] = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "vsPost";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps;
    stages[1].pName = psName.c_str();
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (depthFormat != VK_FORMAT_UNDEFINED) {
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    }
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask =
        writeColor ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT : 0;
    VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blend;
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    rendering.depthAttachmentFormat = depthFormat;
    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.pNext = &rendering;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vertexInput;
    pci.pInputAssemblyState = &assembly;
    pci.pViewportState = &viewport;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState = &msaa;
    pci.pDepthStencilState = &depth;
    pci.pColorBlendState = &colorBlend;
    pci.pDynamicState = &dynamic;
    pci.layout = layout_;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline) != VK_SUCCESS) {
        logError("post-processing: vkCreateGraphicsPipelines ({}) failed", entry);
        pipeline = VK_NULL_HANDLE;
    }
    graphics_[key] = pipeline;
    return pipeline;
}

// ================================================================================== per frame

void PostProcess::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
    f.pool = 0;
    f.chunk = 0;
    f.used = 0;
}

VkDescriptorSet PostProcess::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        if (f.pool == f.pools.size()) {
            VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 4},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool * 2}};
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

bool PostProcess::uploadParams(uint32_t frameIndex, const void* data, size_t bytes, VkBuffer& buffer, VkDeviceSize& offset) {
    FrameResources& f = frames_[frameIndex];
    constexpr size_t kChunk = 64 * 1024;
    for (;;) {
        if (f.chunk == f.uniforms.size()) {
            Buffer b;
            if (!createBuffer(b, kChunk, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true)) return false;
            f.uniforms.push_back(b);
        }
        const size_t start = (f.used + uniformAlignment_ - 1) / uniformAlignment_ * uniformAlignment_;
        if (start + bytes <= f.uniforms[f.chunk].size) {
            Buffer& b = f.uniforms[f.chunk];
            std::memcpy(static_cast<uint8_t*>(b.mapped) + start, data, bytes);
            vmaFlushAllocation(ctx_->allocator(), b.allocation, start, bytes);
            f.used = start + bytes;
            buffer = b.buffer;
            offset = start;
            return true;
        }
        ++f.chunk;
        f.used = 0;
    }
}

void PostProcess::writeSet(VkDescriptorSet set, const SetBindings& b) {
    VkDescriptorBufferInfo uniform{b.uniform, b.uniformOffset, b.uniformSize ? b.uniformSize : sizeof(PostParams)};
    VkDescriptorImageInfo images[4];
    for (int i = 0; i < 4; ++i)
        images[i] = {VK_NULL_HANDLE, b.textures[i] ? b.textures[i] : dummySampled_.view,
                     b.textures[i] && b.layouts[i] ? b.layouts[i] : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo storage{VK_NULL_HANDLE, b.storage ? b.storage : dummyStorage_.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo histogram{b.histogram ? b.histogram : dummyBuffer_.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo exposure{b.exposure ? b.exposure : dummyBuffer_.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[8]{};
    for (uint32_t i = 0; i < 8; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &uniform;
    for (uint32_t i = 1; i <= 4; ++i) {
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &images[i - 1];
    }
    w[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[5].pImageInfo = &storage;
    w[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[6].pBufferInfo = &histogram;
    w[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[7].pBufferInfo = &exposure;
    vkUpdateDescriptorSets(ctx_->device(), 8, w, 0, nullptr);
}

// ================================================================================== exposure

float PostProcess::preExposure(uint32_t target, const EnvironmentSettings& env, uint32_t frameIndex) {
    const ExposureSettings& e = env.exposure;
    TargetState& t = targets_[target];
    if (e.mode != static_cast<int32_t>(ExposureMode::Automatic)) {
        t.lastExposure = fixedExposure(e);
        return t.lastExposure;
    }
    if (frameIndex < VulkanContext::kFramesInFlight && t.readbackWritten[frameIndex] && t.readback[frameIndex].mapped) {
        vmaInvalidateAllocation(ctx_->allocator(), t.readback[frameIndex].allocation, 0, VK_WHOLE_SIZE);
        float v[4];
        std::memcpy(v, t.readback[frameIndex].mapped, sizeof(v));
        if (v[3] > 0.5f && v[0] > 0.0f && std::isfinite(v[0])) t.lastExposure = v[0];
    }
    if (t.lastExposure > 0.0f) return t.lastExposure;
    return exposureFromEV100(std::clamp(12.0f, e.minEV, std::max(e.minEV, e.maxEV)) - e.compensation);
}

// ================================================================================== passes

bool PostProcess::record(const Inputs& in) {
    if (!ready_ || !in.graph || !in.env || !in.hdr || !in.destination) return false;
    ME_PROFILE_SCOPE("Render: post-processing");
    RenderGraph& g = *in.graph;
    const EnvironmentSettings& env = *in.env;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const bool fullPost = quality.postProcessing;
    beginFrame(in.frameIndex);
    TargetState& t = targets_[in.target];

    // ---- persistent per-target resources
    if (!t.exposure.buffer) {
        if (!createBuffer(t.exposure, 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          false))
            return false;
        t.reset = true;
    }
    if (!t.readback[in.frameIndex].buffer &&
        !createBuffer(t.readback[in.frameIndex], 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        return false;
    const uint32_t lutSize = quality.lutSize <= 16 ? 16 : quality.lutSize <= 32 ? 32 : 64;
    if (t.lutSize != lutSize || !t.lut.image) {
        destroyImage(t.lut);
        if (!createImage(t.lut, kHdrFormat, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, lutSize * lutSize, lutSize)) return false;
        t.lutSize = lutSize;
        t.lutValid = false;
    }

    const RGTextureDesc hdrDesc = g.desc(in.hdr);
    const RGTextureDesc outDesc = g.desc(in.destination);
    const uint32_t width = hdrDesc.width, height = hdrDesc.height;

    // ---- parameters
    PostParams p{};
    set4(p.screen, static_cast<float>(width), static_cast<float>(height), 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    set4(p.output, static_cast<float>(outDesc.width), static_cast<float>(outDesc.height), 1.0f / static_cast<float>(outDesc.width),
         1.0f / static_cast<float>(outDesc.height));
    const ExposureSettings& ex = env.exposure;
    const bool automatic = ex.mode == static_cast<int32_t>(ExposureMode::Automatic);
    set4(p.exposureA, automatic ? 1.0f : 0.0f, fixedExposure(ex), in.preExposure, std::clamp(in.deltaTime, 0.0f, 0.5f));
    const float minEV = std::min(ex.minEV, ex.maxEV), maxEV = std::max(ex.minEV, ex.maxEV);
    set4(p.exposureB, minEV, maxEV, std::max(ex.speedUp, 0.01f), std::max(ex.speedDown, 0.01f));
    const float lowP = std::clamp(ex.histogramLow, 0.0f, 99.0f) / 100.0f;
    const float highP = std::clamp(std::max(ex.histogramHigh, ex.histogramLow + 1.0f), 1.0f, 100.0f) / 100.0f;
    set4(p.exposureC, lowP, highP, ex.compensation, static_cast<float>(ex.metering));
    const float histLo = minEV - 4.0f, histHi = maxEV + 4.0f;
    const uint32_t stride = width * height > 1920u * 1080u ? 4u : 2u;
    set4(p.histogram, histLo, static_cast<float>(kBins) / (histHi - histLo), static_cast<float>(kBins), static_cast<float>(stride));

    const BloomSettings& bl = env.bloom;
    const bool bloom = fullPost && bl.intensity > 0.0f;
    set4(p.bloomA, std::max(bl.threshold, 0.0f), std::clamp(bl.knee, 0.0f, 1.0f), std::max(bl.clamp, 1.0f), std::clamp(bl.scatter, 0.0f, 1.0f));
    set4(p.bloomB, bl.tint[0] * bl.intensity, bl.tint[1] * bl.intensity, bl.tint[2] * bl.intensity, bloom ? 1.0f : 0.0f);
    const bool dirt = bloom && in.dirtTexture && bl.dirtIntensity > 0.0f;
    set4(p.dirt, bl.dirtIntensity, dirt ? 1.0f : 0.0f);

    // color grading (neutral when post-processing is off: tonemapping only)
    EnvironmentSettings neutral;
    const EnvironmentSettings& gs = fullPost ? env : neutral;
    whiteBalanceCoefficients(gs.whiteBalance.temperature, gs.whiteBalance.tint, p.grade0);
    const auto& ca = gs.colorAdjustments;
    set4(p.grade1, ca.colorFilter[0], ca.colorFilter[1], ca.colorFilter[2], 1);
    set4(p.grade2, ca.hueShift / 360.0f, std::max(ca.saturation / 100.0f + 1.0f, 0.0f), std::max(ca.contrast / 100.0f + 1.0f, 0.0f));
    {
        const auto& lgg = gs.liftGammaGain;
        const float ll = std::max(luma(lgg.lift), 1e-4f);
        for (int i = 0; i < 3; ++i) p.lift[i] = ((lgg.lift[static_cast<size_t>(i)] / ll - 1.0f) * 0.5f + lgg.lift[3]) * 0.05f;
        float gm[4];
        trackballMultiplier(lgg.gamma, gm);
        for (int i = 0; i < 3; ++i) p.gamma[i] = 1.0f / std::max(gm[i], 0.05f);
        trackballMultiplier(lgg.gain, p.gain);
    }
    {
        const auto& smh = gs.shadowsMidtonesHighlights;
        trackballMultiplier(smh.shadows, p.smhShadows);
        trackballMultiplier(smh.midtones, p.smhMidtones);
        trackballMultiplier(smh.highlights, p.smhHighlights);
        set4(p.smhRanges, smh.shadowsStart, std::max(smh.shadowsEnd, smh.shadowsStart + 1e-3f), smh.highlightsStart,
             std::max(smh.highlightsEnd, smh.highlightsStart + 1e-3f));
    }
    {
        const auto& st = gs.splitToning;
        for (int i = 0; i < 3; ++i) {
            p.splitShadows[i] = std::pow(std::max(st.shadows[static_cast<size_t>(i)], 0.0f), 1.0f / 2.2f);
            p.splitHighlights[i] = std::pow(std::max(st.highlights[static_cast<size_t>(i)], 0.0f), 1.0f / 2.2f);
        }
        p.splitShadows[3] = std::clamp(st.balance, -100.0f, 100.0f) / 100.0f;
    }
    set4(p.tonemap, static_cast<float>(std::clamp(env.tonemapping.mode, 0, 4)), static_cast<float>(env.tonemapping.agxLook),
         static_cast<float>(lutSize), 1.0f / static_cast<float>(lutSize - 1));
    set4(p.lutParams, 1.0f / static_cast<float>(lutSize * lutSize), 1.0f / static_cast<float>(lutSize), static_cast<float>(lutSize - 1),
         std::exp2(gs.colorAdjustments.postExposure));
    const auto& vg = env.vignette;
    const float aspect = static_cast<float>(outDesc.width) / static_cast<float>(std::max(outDesc.height, 1u));
    set4(p.vignette0, vg.color[0], vg.color[1], vg.color[2], fullPost ? std::clamp(vg.intensity, 0.0f, 1.0f) * 3.0f : 0.0f);
    set4(p.vignette1, vg.center[0], vg.center[1], std::max(vg.smoothness, 0.01f), vg.rounded ? aspect : 1.0f);
    set4(p.lens, fullPost ? std::clamp(env.chromaticAberration.intensity, 0.0f, 1.0f) : 0.0f,
         fullPost ? std::clamp(env.lensDistortion.intensity, -1.0f, 1.0f) : 0.0f, std::clamp(env.lensDistortion.scale, 0.1f, 4.0f),
         in.encodeSRGB ? 1.0f : 0.0f);
    set4(p.grain, fullPost ? std::clamp(env.filmGrain.intensity, 0.0f, 1.0f) : 0.0f, std::clamp(env.filmGrain.response, 0.0f, 1.0f),
         std::max(env.filmGrain.size, 0.5f), std::fmod(in.time * 7.31f, 97.0f));

    // the LUT depends on the grading parameters only: re-baked when they change
    const size_t gradeBegin = offsetof(PostParams, grade0), gradeEnd = offsetof(PostParams, lutParams);
    const uint64_t lutHash = hashBytes(reinterpret_cast<const uint8_t*>(&p) + gradeBegin, gradeEnd - gradeBegin);
    const bool bakeLut = !t.lutValid || t.lutHash != lutHash;

    VkBuffer uniform = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return false;

    // ---- graph resources
    RGImportedBuffer exposureState;
    exposureState.buffer = t.exposure.buffer;
    exposureState.size = 16;
    exposureState.stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    exposureState.access = VK_ACCESS_2_MEMORY_WRITE_BIT;
    const RGBuffer exposureBuf = g.importBuffer("Exposure", exposureState);
    RGImportedTexture lutState;
    lutState.image = t.lut.image;
    lutState.view = t.lut.view;
    lutState.layout = t.lutValid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    lutState.stages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    lutState.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    lutState.finalStages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    lutState.finalAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    const RGTexture lutTex = g.importTexture("Color Grading LUT", {lutSize * lutSize, lutSize, kHdrFormat}, lutState);
    const RGTexture hdr = in.hdr;
    const uint32_t frameIndex = in.frameIndex;
    PostProcess* self = this;
    auto bindCompute = [self, frameIndex, uniform, uniformOffset](RGContext& c, VkPipeline pipeline, SetBindings b, const PostPush& push) {
        VkDescriptorSet set = self->allocateSet(frameIndex);
        if (!set) return false;
        b.uniform = uniform;
        b.uniformOffset = uniformOffset;
        self->writeSet(set, b);
        vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self->layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(c.cmd, self->layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT, 0,
                           sizeof(push), &push);
        return true;
    };

    // ---- exposure: clear the histogram, fill it, average + adapt, copy for the CPU
    if (t.reset || in.resetExposure) {
        g.addPass("Exposure Reset", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.write(exposureBuf, RGUsage::TransferDst);
            return [exposureBuf](RGContext& c) { vkCmdFillBuffer(c.cmd, c.buffer(exposureBuf), c.bufferOffset(exposureBuf), 16, 0); };
        });
        t.reset = false;
    }
    RGBuffer histogramBuf;
    if (automatic) {
        g.addPass("Exposure Histogram Clear", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            histogramBuf = b.createBuffer("Exposure Histogram", kBins * 4);
            b.write(histogramBuf, RGUsage::TransferDst);
            return [histogramBuf](RGContext& c) { vkCmdFillBuffer(c.cmd, c.buffer(histogramBuf), c.bufferOffset(histogramBuf), kBins * 4, 0); };
        });
        const uint32_t gx = (width / stride + 15) / 16, gy = (height / stride + 15) / 16;
        g.addPass("Exposure Histogram", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(hdr);
            b.write(histogramBuf, RGUsage::StorageReadWrite);
            return [=, this](RGContext& c) {
                SetBindings sb;
                sb.textures[0] = c.view(hdr);
                sb.histogram = c.buffer(histogramBuf);
                if (bindCompute(c, histogram_, sb, PostPush{})) vkCmdDispatch(c.cmd, std::max(gx, 1u), std::max(gy, 1u), 1);
            };
        });
    }
    g.addPass("Exposure", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (histogramBuf) b.read(histogramBuf, RGUsage::StorageRead);
        b.write(exposureBuf, RGUsage::StorageReadWrite);
        return [=, this](RGContext& c) {
            SetBindings sb;
            if (histogramBuf) sb.histogram = c.buffer(histogramBuf);
            sb.exposure = c.buffer(exposureBuf);
            if (bindCompute(c, exposure_, sb, PostPush{})) vkCmdDispatch(c.cmd, 1, 1, 1);
        };
    });
    if (automatic) {
        const VkBuffer readback = t.readback[in.frameIndex].buffer;
        g.addPass("Exposure Readback", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.read(exposureBuf, RGUsage::TransferSrc);
            b.sideEffects();
            return [exposureBuf, readback](RGContext& c) {
                VkBufferCopy region{c.bufferOffset(exposureBuf), 0, 16};
                vkCmdCopyBuffer(c.cmd, c.buffer(exposureBuf), readback, 1, &region);
                VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
                mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
                mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
                VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dep.memoryBarrierCount = 1;
                dep.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(c.cmd, &dep);
            };
        });
        t.readbackWritten[in.frameIndex] = true;
    }

    // ---- bloom: down the chain from half (or quarter) resolution, then back up
    RGTexture bloomResult;
    if (bloom) {
        const uint32_t divisor = quality.highQualityBloom ? 2u : 4u;
        std::vector<RGTexture> down, up;
        uint32_t w = std::max(width / divisor, 1u), h = std::max(height / divisor, 1u);
        const uint32_t maxLevels = quality.highQualityBloom ? 8u : 6u;
        for (uint32_t level = 0; level < maxLevels; ++level) {
            down.push_back(g.createTexture("Bloom Down " + std::to_string(level), {w, h, kHdrFormat}));
            if (std::min(w, h) <= 8) break;
            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
        }
        const bool hq = quality.highQualityBloom;
        for (size_t i = 0; i < down.size(); ++i) {
            const RGTexture src = i == 0 ? hdr : down[i - 1];
            const RGTexture dst = down[i];
            const RGTextureDesc sd = g.desc(src), dd = g.desc(dst);
            PostPush push{};
            set4(push.a, 1.0f / static_cast<float>(sd.width), 1.0f / static_cast<float>(sd.height), hq || i > 0 ? 1.0f : 0.0f, i == 0 ? 1.0f : 0.0f);
            g.addPass(i == 0 ? "Bloom Prefilter" : "Bloom Down", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(src);
                if (i == 0) b.read(exposureBuf, RGUsage::StorageRead);
                b.write(dst, RGUsage::StorageWrite);
                return [=, this](RGContext& c) {
                    SetBindings sb;
                    sb.textures[0] = c.view(src);
                    sb.storage = c.view(dst);
                    sb.exposure = i == 0 ? c.buffer(exposureBuf) : VK_NULL_HANDLE;
                    if (bindCompute(c, bloomDown_, sb, push)) vkCmdDispatch(c.cmd, (dd.width + 7) / 8, (dd.height + 7) / 8, 1);
                };
            });
        }
        RGTexture smaller = down.back();
        for (size_t k = down.size() - 1; k-- > 0;) {
            const RGTexture high = down[k];
            const RGTextureDesc hd = g.desc(high), ld = g.desc(smaller);
            const RGTexture dst = g.createTexture("Bloom Up " + std::to_string(k), {hd.width, hd.height, kHdrFormat});
            const RGTexture low = smaller;
            PostPush push{};
            set4(push.a, 1.0f / static_cast<float>(ld.width), 1.0f / static_cast<float>(ld.height));
            g.addPass("Bloom Up", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(high);
                b.read(low);
                b.write(dst, RGUsage::StorageWrite);
                return [=, this](RGContext& c) {
                    SetBindings sb;
                    sb.textures[0] = c.view(high);
                    sb.textures[1] = c.view(low);
                    sb.storage = c.view(dst);
                    if (bindCompute(c, bloomUp_, sb, push)) vkCmdDispatch(c.cmd, (hd.width + 7) / 8, (hd.height + 7) / 8, 1);
                };
            });
            smaller = dst;
        }
        bloomResult = smaller;
    }

    // ---- the LUT
    if (bakeLut) {
        g.addPass("Color Grading LUT", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.write(lutTex, RGUsage::StorageWrite);
            return [=, this](RGContext& c) {
                SetBindings sb;
                sb.storage = c.view(lutTex);
                if (bindCompute(c, lut_, sb, PostPush{})) vkCmdDispatch(c.cmd, (lutSize * lutSize + 7) / 8, (lutSize + 7) / 8, 1);
            };
        });
        t.lutHash = lutHash;
        t.lutValid = true;
    }

    // ---- uber pass into the destination (or, with FXAA / SMAA, into an image they read)
    const VkPipeline uberPipeline = graphicsPipeline("post.psUber", outDesc.format);
    if (!uberPipeline) return false;
    const AntiAliasing postAA = in.encodeSRGB ? quality.antiAliasing : AntiAliasing::None;
    const bool aaAfter = postAA == AntiAliasing::FXAA || postAA == AntiAliasing::SMAA;
    const RGTexture destination = aaAfter ? g.createTexture("Graded", outDesc) : in.destination;
    const VkImageView dirtView = dirt ? in.dirtTexture : VK_NULL_HANDLE;
    g.addPass("Uber Post", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(hdr);
        if (bloomResult) b.read(bloomResult);
        b.read(lutTex);
        b.read(exposureBuf, RGUsage::StorageRead);
        b.setColor(0, destination, RGLoad::DontCare);
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.textures[0] = c.view(hdr);
            sb.textures[1] = bloomResult ? c.view(bloomResult) : VK_NULL_HANDLE;
            sb.textures[2] = c.view(lutTex);
            sb.textures[3] = dirtView;
            sb.exposure = c.buffer(exposureBuf);
            writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, uberPipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
    if (aaAfter) recordPostAA(g, in.frameIndex, postAA, destination, in.destination);
    return true;
}

void PostProcess::recordEncode(RenderGraph& g, uint32_t frameIndex, RGTexture source, RGTexture finalDestination, AntiAliasing aa) {
    if (!ready_ || !source || !finalDestination) return;
    beginFrame(frameIndex);
    const bool aaAfter = aa == AntiAliasing::FXAA || aa == AntiAliasing::SMAA;
    const RGTexture destination = aaAfter ? g.createTexture("Encoded", g.desc(finalDestination)) : finalDestination;
    const VkPipeline pipeline = graphicsPipeline("post.psEncode", g.desc(destination).format);
    if (!pipeline) return;
    PostParams p{};
    VkBuffer uniform = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (!uploadParams(frameIndex, &p, sizeof(p), uniform, uniformOffset)) return;
    g.addPass("Encode sRGB", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(source);
        b.setColor(0, destination, RGLoad::DontCare);
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.textures[0] = c.view(source);
            writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
    if (aaAfter) recordPostAA(g, frameIndex, aa, destination, finalDestination);
}

// ================================================================================== FXAA / SMAA

void PostProcess::recordPostAA(RenderGraph& g, uint32_t frameIndex, AntiAliasing aa, RGTexture source, RGTexture destination) {
    const RGTextureDesc d = g.desc(destination);
    PostPush push{};
    set4(push.a, 1.0f / static_cast<float>(d.width), 1.0f / static_cast<float>(d.height));
    PostParams p{};
    VkBuffer uniform = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (!uploadParams(frameIndex, &p, sizeof(p), uniform, uniformOffset)) return;
    // one full-screen draw: entry, inputs (tex0, tex1), target, load
    auto draw = [&](const char* name, const std::string& entry, RGTexture in0, RGTexture in1, RGTexture out, RGLoad load) {
        const VkPipeline pipeline = graphicsPipeline(entry, g.desc(out).format);
        if (!pipeline) return false;
        g.addPass(name, RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.read(in0);
            if (in1) b.read(in1);
            b.setColor(0, out, load, {0, 0, 0, 0});
            return [=, this](RGContext& c) {
                VkDescriptorSet set = allocateSet(frameIndex);
                if (!set) return;
                SetBindings sb;
                sb.uniform = uniform;
                sb.uniformOffset = uniformOffset;
                sb.textures[0] = c.view(in0);
                sb.textures[1] = in1 ? c.view(in1) : VK_NULL_HANDLE;
                writeSet(set, sb);
                vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
                vkCmdPushConstants(c.cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT, 0,
                                   sizeof(push), &push);
                vkCmdDraw(c.cmd, 3, 1, 0, 0);
            };
        });
        return true;
    };
    if (aa == AntiAliasing::FXAA) {
        draw("FXAA", "post.psFxaa", source, {}, destination, RGLoad::DontCare);
        return;
    }
    const RGTexture edges = g.createTexture("SMAA Edges", {d.width, d.height, VK_FORMAT_R8G8_UNORM});
    const RGTexture weights = g.createTexture("SMAA Weights", {d.width, d.height, VK_FORMAT_R8G8B8A8_UNORM});
    if (!draw("SMAA Edges", "post.psSmaaEdges", source, {}, edges, RGLoad::Clear)) return;
    draw("SMAA Weights", "post.psSmaaWeights", edges, edges, weights, RGLoad::Clear);  // tex1 = edges
    draw("SMAA Blend", "post.psSmaaBlend", source, weights, destination, RGLoad::DontCare);
}

// ================================================================================== temporal AA

namespace {
// Must match TaaParams in shaders/taa.slang.
struct TaaParams {
    float invViewProj[16], viewProj[16], prevViewProj[16];
    float input[4], output[4];
    float jitter[4];
    float settings[4];
};
static_assert(sizeof(TaaParams) == 16 * 16);
void copyMatrix(const Mat4& m, float out[16]) { std::memcpy(out, &m.m[0][0], sizeof(float) * 16); }
}  // namespace

RGTexture PostProcess::recordCameraMotion(const TemporalInputs& in) {
    if (!ready_ || !in.graph || !in.depth) return {};
    RenderGraph& g = *in.graph;
    beginFrame(in.frameIndex);
    const VkPipeline pipeline = computePipeline("taa.csCameraMotion");
    if (!pipeline) return {};
    const RGTextureDesc dd = g.desc(in.depth);
    TaaParams p{};
    copyMatrix(in.invViewProj, p.invViewProj);
    copyMatrix(in.viewProj, p.viewProj);
    copyMatrix(in.prevViewProj, p.prevViewProj);
    set4(p.input, static_cast<float>(dd.width), static_cast<float>(dd.height), 1.0f / static_cast<float>(dd.width), 1.0f / static_cast<float>(dd.height));
    VkBuffer uniform = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return {};
    const RGTexture motion = g.createTexture("Motion Vectors", {dd.width, dd.height, VK_FORMAT_R16G16B16A16_SFLOAT});
    const RGTexture depth = in.depth;
    const uint32_t frameIndex = in.frameIndex;
    g.addPass("Camera Motion", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.write(motion, RGUsage::StorageWrite);
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.uniformSize = sizeof(TaaParams);
            sb.textures[3] = c.view(depth);
            sb.storage = c.view(motion);
            writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(c.cmd, (dd.width + 7) / 8, (dd.height + 7) / 8, 1);
        };
    });
    return motion;
}

RGTexture PostProcess::recordTemporal(const TemporalInputs& in) {
    if (!ready_ || !in.graph || !in.color || !in.depth || !in.motion || !in.outputWidth || !in.outputHeight) return {};
    RenderGraph& g = *in.graph;
    beginFrame(in.frameIndex);
    const VkPipeline pipeline = computePipeline("taa.csTaa");
    if (!pipeline) return {};
    TargetState& t = targets_[in.target];
    if (t.historyWidth != in.outputWidth || t.historyHeight != in.outputHeight || !t.history[0].image) {
        for (Image& h : t.history) destroyImage(h);
        for (Image& h : t.history)
            if (!createImage(h, kHdrFormat,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             in.outputWidth,
                             in.outputHeight))
                return {};
        t.historyWidth = in.outputWidth;
        t.historyHeight = in.outputHeight;
        t.historyValid = false;
    }
    const bool valid = t.historyValid && !in.reset;
    const uint32_t readIndex = t.historyIndex, writeIndex = 1 - t.historyIndex;
    const RGTextureDesc cd = g.desc(in.color);
    TaaParams p{};
    set4(p.input, static_cast<float>(cd.width), static_cast<float>(cd.height), 1.0f / static_cast<float>(cd.width), 1.0f / static_cast<float>(cd.height));
    set4(p.output, static_cast<float>(in.outputWidth), static_cast<float>(in.outputHeight), 1.0f / static_cast<float>(in.outputWidth),
         1.0f / static_cast<float>(in.outputHeight));
    const float historyScale = valid && t.historyExposure > 0.0f ? in.preExposure / t.historyExposure : 1.0f;
    set4(p.jitter, in.jitterX, in.jitterY, valid ? 1.0f : 0.0f, historyScale);
    // feedback: lower = smoother (more history); upscaling needs a bit more of the new frame
    const float upscale = static_cast<float>(in.outputWidth) / static_cast<float>(std::max(cd.width, 1u));
    set4(p.settings, upscale > 1.01f ? 0.12f : 0.08f, in.sharpness, 1.0f);
    VkBuffer uniform = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return {};

    // the two history images, imported in their states
    RGImportedTexture state;
    state.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    state.finalStages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    state.finalAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    state.image = t.history[readIndex].image;
    state.view = t.history[readIndex].view;
    state.layout = valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    state.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const RGTexture history = g.importTexture("TAA History", {in.outputWidth, in.outputHeight, kHdrFormat}, state);
    state.image = t.history[writeIndex].image;
    state.view = t.history[writeIndex].view;
    state.layout = VK_IMAGE_LAYOUT_UNDEFINED;  // fully rewritten
    const RGTexture resolved = g.importTexture("TAA Output", {in.outputWidth, in.outputHeight, kHdrFormat}, state);
    if (!valid) {
        // the history image must hold something readable: clear it (it is ignored this frame)
        g.addPass("TAA History Clear", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.write(history, RGUsage::TransferDst);
            return [history](RGContext& c) {
                VkClearColorValue black{};
                VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdClearColorImage(c.cmd, c.image(history), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &r);
            };
        });
    }
    const RGTexture color = in.color, depth = in.depth, motion = in.motion;
    const uint32_t frameIndex = in.frameIndex, w = in.outputWidth, h = in.outputHeight;
    g.addPass("TAA Resolve", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(history);
        b.read(motion);
        b.read(depth);
        b.write(resolved, RGUsage::StorageWrite);
        b.sideEffects();  // next frame reads it even when nothing else does
        return [=, this](RGContext& c) {
            VkDescriptorSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.uniformSize = sizeof(TaaParams);
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(history);
            sb.textures[2] = c.view(motion);
            sb.textures[3] = c.view(depth);
            sb.storage = c.view(resolved);
            writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(c.cmd, (w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    t.historyIndex = writeIndex;
    t.historyValid = true;
    t.historyExposure = in.preExposure;
    return resolved;
}


}  // namespace me::render
