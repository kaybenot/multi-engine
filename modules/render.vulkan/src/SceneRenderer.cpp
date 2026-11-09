#include "me/render/SceneRenderer.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

struct PushData {
    float c0[4], c1[4], c2[4], c3[4];  // view-projection matrix, column by column
    float cameraPos[4];                // xyz = camera position, w = grid extent
};
static_assert(sizeof(PushData) == 80);

VkShaderModule loadShader(VkDevice device, const std::string& path, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        if (error) *error = "shader not found: " + path;
        return VK_NULL_HANDLE;
    }
    std::vector<char> bytes(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (bytes.size() % 4 != 0 || bytes.empty()) {
        if (error) *error = "invalid SPIR-V: " + path;
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes.size();
    ci.pCode = reinterpret_cast<const uint32_t*>(bytes.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &ci, nullptr, &module) != VK_SUCCESS && error) *error = "vkCreateShaderModule: " + path;
    return module;
}

}  // namespace

bool SceneRenderer::init(VulkanContext& context, const std::string& shaderDirectory, std::string* error) {
    ctx_ = &context;
    VkDevice device = ctx_->device();

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushData)};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device, &lci, nullptr, &layout_) != VK_SUCCESS) {
        if (error) *error = "vkCreatePipelineLayout";
        return false;
    }

    const std::string dir = shaderDirectory + "/";
    VkShaderModule meshVS = loadShader(device, dir + "scene.meshVS.spv", error);
    VkShaderModule meshPS = loadShader(device, dir + "scene.meshPS.spv", error);
    VkShaderModule gridVS = loadShader(device, dir + "scene.gridVS.spv", error);
    VkShaderModule gridPS = loadShader(device, dir + "scene.gridPS.spv", error);
    bool ok = meshVS && meshPS && gridVS && gridPS;
    if (ok) {
        meshPipeline_ = createPipeline(meshVS, meshPS, /*meshes*/ true, /*blend*/ false, /*depthWrite*/ true);
        gridPipeline_ = createPipeline(gridVS, gridPS, /*meshes*/ false, /*blend*/ true, /*depthWrite*/ false);
        ok = meshPipeline_ && gridPipeline_;
        if (!ok && error) *error = "pipeline creation failed";
    }
    for (VkShaderModule m : {meshVS, meshPS, gridVS, gridPS})
        if (m) vkDestroyShaderModule(device, m, nullptr);
    if (ok) upload(makeCubeMesh());  // handle 0

    // GPU timing of the scene pass (optional: some devices have no timestamps on this queue).
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(ctx_->physicalDevice(), &props);
    if (props.limits.timestampComputeAndGraphics && props.limits.timestampPeriod > 0.0f) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2 * VulkanContext::kFramesInFlight;
        if (vkCreateQueryPool(device, &qi, nullptr, &timestamps_) == VK_SUCCESS) timestampPeriodNs_ = props.limits.timestampPeriod;
    }
    return ok;
}

VkPipeline SceneRenderer::createPipeline(VkShaderModule vs, VkShaderModule ps, bool meshes, bool blend, bool depthWrite) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = meshes ? "meshVS" : "gridVS";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps;
    stages[1].pName = meshes ? "meshPS" : "gridPS";

    VkVertexInputBindingDescription bindings[2] = {
        {0, sizeof(MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, sizeof(SceneInstance), VK_VERTEX_INPUT_RATE_INSTANCE},
    };
    VkVertexInputAttributeDescription attributes[8] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, normal)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(MeshVertex, color)},
        {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(MeshVertex, uv)},
        {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SceneInstance, position)},
        {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SceneInstance, scale)},
        {6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SceneInstance, color)},
        {7, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SceneInstance, roll)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (meshes) {
        vertexInput.vertexBindingDescriptionCount = 2;
        vertexInput.pVertexBindingDescriptions = bindings;
        vertexInput.vertexAttributeDescriptionCount = 8;
        vertexInput.pVertexAttributeDescriptions = attributes;
    }

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;  // imported models are not guaranteed to be closed / consistently wound
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState blendState{};
    blendState.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (blend) {
        blendState.blendEnable = VK_TRUE;
        blendState.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendState.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendState.colorBlendOp = VK_BLEND_OP_ADD;
        blendState.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendState.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendState.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendState;
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    VkFormat colorFormat = kColorFormat;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &colorFormat;
    rendering.depthAttachmentFormat = kDepthFormat;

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
    if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline) != VK_SUCCESS)
        logError("vkCreateGraphicsPipelines failed");
    return pipeline;
}

// ---------------------------------------------------------------- buffers & meshes

bool SceneRenderer::createBuffer(Buffer& out, size_t bytes, VkBufferUsageFlags usage, bool hostVisible) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = hostVisible ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (hostVisible) aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    out = Buffer{};
    if (vmaCreateBuffer(ctx_->allocator(), &bci, &aci, &out.buffer, &out.allocation, &info) != VK_SUCCESS) {
        out = Buffer{};
        return false;
    }
    out.mapped = info.pMappedData;
    out.capacity = bytes;
    return true;
}

void SceneRenderer::destroyBufferLater(Buffer& buffer) {
    if (!buffer.buffer) return;
    Buffer old = buffer;
    buffer = Buffer{};
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([allocator, old] { vmaDestroyBuffer(allocator, old.buffer, old.allocation); });
}

MeshHandle SceneRenderer::upload(const MeshData& mesh) {
    GpuMesh gpu;
    const size_t vbytes = mesh.vertices.size() * sizeof(MeshVertex);
    const size_t ibytes = mesh.indices.size() * sizeof(uint32_t);
    Buffer staging;
    if (vbytes == 0 || ibytes == 0 ||
        !createBuffer(gpu.vertices, vbytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false) ||
        !createBuffer(gpu.indices, ibytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false) ||
        !createBuffer(staging, vbytes + ibytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) {
        logError("mesh upload failed ({} vertices)", mesh.vertices.size());
        destroyBufferLater(gpu.vertices);
        destroyBufferLater(gpu.indices);
        destroyBufferLater(staging);
        return 0;
    }
    std::memcpy(staging.mapped, mesh.vertices.data(), vbytes);
    std::memcpy(static_cast<uint8_t*>(staging.mapped) + vbytes, mesh.indices.data(), ibytes);
    vmaFlushAllocation(ctx_->allocator(), staging.allocation, 0, vbytes + ibytes);
    VkBuffer src = staging.buffer, vb = gpu.vertices.buffer, ib = gpu.indices.buffer;
    ctx_->immediate([&](VkCommandBuffer cmd) {
        VkBufferCopy v{0, 0, vbytes};
        VkBufferCopy i{vbytes, 0, ibytes};
        vkCmdCopyBuffer(cmd, src, vb, 1, &v);
        vkCmdCopyBuffer(cmd, src, ib, 1, &i);
    });
    vmaDestroyBuffer(ctx_->allocator(), staging.buffer, staging.allocation);  // immediate() waited
    gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());
    gpu.boundsMin = mesh.boundsMin;
    gpu.boundsMax = mesh.boundsMax;
    meshes_.push_back(gpu);
    return static_cast<MeshHandle>(meshes_.size() - 1);
}

MeshHandle SceneRenderer::meshFor(uint64_t assetId) {
    if (assetId == 0) return 0;
    auto it = byAsset_.find(assetId);
    if (it != byAsset_.end()) return it->second;
    MeshHandle handle = 0;
    MeshData data;
    if (loader_ && loader_(assetId, data) && !data.indices.empty()) handle = upload(data);
    if (handle) meshes_[handle].asset = assetId;
    byAsset_[assetId] = handle;  // 0 is cached too: no retry every frame until invalidated
    return handle;
}

void SceneRenderer::invalidateMesh(uint64_t assetId) {
    auto it = byAsset_.find(assetId);
    if (it == byAsset_.end()) return;
    if (it->second != 0) {
        GpuMesh& m = meshes_[it->second];
        destroyBufferLater(m.vertices);
        destroyBufferLater(m.indices);
        m.indexCount = 0;
    }
    byAsset_.erase(it);
}

void SceneRenderer::invalidateAllMeshes() {
    std::vector<uint64_t> ids;
    for (auto& [id, h] : byAsset_) ids.push_back(id);
    for (uint64_t id : ids) invalidateMesh(id);
}

void SceneRenderer::meshBounds(MeshHandle mesh, Vec3& mn, Vec3& mx) const {
    if (mesh >= meshes_.size()) mesh = 0;
    mn = meshes_.empty() ? Vec3{-0.5f, 0, -0.5f} : meshes_[mesh].boundsMin;
    mx = meshes_.empty() ? Vec3{0.5f, 1, 0.5f} : meshes_[mesh].boundsMax;
}

// ---------------------------------------------------------------- target

bool SceneRenderer::createImage(Image& out, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width_, height_, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &out.image, &out.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    return vkCreateImageView(ctx_->device(), &vci, nullptr, &out.view) == VK_SUCCESS;
}

void SceneRenderer::destroyImageLater(Image& image) {
    if (!image.image) return;
    Image old = image;
    image = Image{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

bool SceneRenderer::ensureTarget(uint32_t width, uint32_t height) {
    width = width ? width : 1;
    height = height ? height : 1;
    if (width == width_ && height == height_ && color_.image) return false;
    destroyImageLater(color_);
    destroyImageLater(depth_);
    width_ = width;
    height_ = height;
    if (!createImage(color_, kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT) ||
        !createImage(depth_, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT)) {
        logError("failed to create a {}x{} scene target", width, height);
        return true;
    }
    // Start in the layout the UI samples from, so it is valid even before the first render.
    VkImage image = color_.image;
    ctx_->immediate([image](VkCommandBuffer cmd) {
        VulkanContext::imageBarrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    return true;
}

void SceneRenderer::ensureInstanceCapacity(uint32_t frameIndex, size_t count) {
    Buffer& buf = instances_[frameIndex];
    if (buf.capacity >= count * sizeof(SceneInstance) && buf.buffer) return;
    destroyBufferLater(buf);
    size_t capacity = 1024;
    while (capacity < count) capacity *= 2;
    if (!createBuffer(buf, capacity * sizeof(SceneInstance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true))
        logError("instance buffer allocation failed");
}

// ---------------------------------------------------------------- render

void SceneRenderer::render(VkCommandBuffer cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items) {
    ME_PROFILE_SCOPE("Render: scene");
    if (!color_.image) return;

    // GPU time of this frame slot's previous use (its fence was waited before recording began).
    const uint32_t q = frameIndex * 2;
    if (timestamps_ && timestampsWritten_[frameIndex]) {
        uint64_t t[2] = {};
        if (vkGetQueryPoolResults(ctx_->device(), timestamps_, q, 2, sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] >= t[0])
            stats_.gpuMs = static_cast<float>(static_cast<double>(t[1] - t[0]) * timestampPeriodNs_ / 1e6);
    }
    stats_.drawCalls = 0;
    stats_.instances = 0;
    stats_.triangles = 0;
    stats_.calls.clear();
    if (timestamps_) {
        vkCmdResetQueryPool(cmd, timestamps_, q, 2);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps_, q);
    }

    VulkanContext::imageBarrier(cmd, color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VulkanContext::imageBarrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
                                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);

    VkRenderingAttachmentInfo colorAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    colorAttachment.imageView = color_.view;
    colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    std::memcpy(colorAttachment.clearValue.color.float32, view.clearColor, sizeof(view.clearColor));
    VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depthAttachment.imageView = depth_.view;
    depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.clearValue.depthStencil = {1.0f, 0};

    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {width_, height_}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &colorAttachment;
    ri.pDepthAttachment = &depthAttachment;
    vkCmdBeginRendering(cmd, &ri);

    VkViewport vp{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {width_, height_}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    PushData push{};
    for (int c = 0; c < 4; ++c) {
        float* dst = c == 0 ? push.c0 : c == 1 ? push.c1 : c == 2 ? push.c2 : push.c3;
        for (int r = 0; r < 4; ++r) dst[r] = view.viewProj.m[c][r];
    }
    push.cameraPos[0] = view.cameraPosition.x;
    push.cameraPos[1] = view.cameraPosition.y;
    push.cameraPos[2] = view.cameraPosition.z;
    push.cameraPos[3] = view.gridExtent;
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);

    if (!items.empty()) {
        // Sort by mesh so each mesh is one instanced draw call.
        sorted_.assign(items.begin(), items.end());
        std::stable_sort(sorted_.begin(), sorted_.end(), [](const DrawItem& a, const DrawItem& b) { return a.mesh < b.mesh; });
        packed_.resize(sorted_.size());
        for (size_t i = 0; i < sorted_.size(); ++i) packed_[i] = sorted_[i].instance;

        ensureInstanceCapacity(frameIndex, packed_.size());
        Buffer& buf = instances_[frameIndex];
        if (buf.buffer) {
            const size_t bytes = packed_.size() * sizeof(SceneInstance);
            std::memcpy(buf.mapped, packed_.data(), bytes);
            vmaFlushAllocation(ctx_->allocator(), buf.allocation, 0, bytes);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, meshPipeline_);
            VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 1, 1, &buf.buffer, &zero);
            size_t first = 0;
            while (first < sorted_.size()) {
                size_t last = first;
                while (last < sorted_.size() && sorted_[last].mesh == sorted_[first].mesh) ++last;
                MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
                const GpuMesh& m = meshes_[h];
                const uint32_t count = static_cast<uint32_t>(last - first);
                stats_.calls.push_back({h, m.asset, count, m.indexCount, static_cast<uint32_t>(first), false});
                if (drawLimit_ < 0 || static_cast<int>(stats_.drawCalls) < drawLimit_) {
                    vkCmdBindVertexBuffers(cmd, 0, 1, &m.vertices.buffer, &zero);
                    vkCmdBindIndexBuffer(cmd, m.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdDrawIndexed(cmd, m.indexCount, count, 0, 0, static_cast<uint32_t>(first));
                    stats_.instances += count;
                    stats_.triangles += uint64_t{m.indexCount / 3} * count;
                }
                ++stats_.drawCalls;
                first = last;
            }
        }
    }

    if (view.drawGrid) {
        stats_.calls.push_back({0, 0, 1, 6, 0, true});
        if (drawLimit_ < 0 || static_cast<int>(stats_.drawCalls) < drawLimit_) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gridPipeline_);
            vkCmdDraw(cmd, 6, 1, 0, 0);
        }
        ++stats_.drawCalls;
    }

    vkCmdEndRendering(cmd);
    if (timestamps_) {
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps_, q + 1);
        timestampsWritten_[frameIndex] = true;
    }
    VulkanContext::imageBarrier(cmd, color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void SceneRenderer::shutdown() {
    if (!ctx_) return;
    VkDevice device = ctx_->device();
    ctx_->waitIdle();
    destroyImageLater(color_);
    destroyImageLater(depth_);
    for (Buffer& b : instances_) destroyBufferLater(b);
    for (GpuMesh& m : meshes_) {
        destroyBufferLater(m.vertices);
        destroyBufferLater(m.indices);
    }
    meshes_.clear();
    byAsset_.clear();
    if (meshPipeline_) vkDestroyPipeline(device, meshPipeline_, nullptr);
    if (gridPipeline_) vkDestroyPipeline(device, gridPipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    if (timestamps_) vkDestroyQueryPool(device, timestamps_, nullptr);
    timestamps_ = VK_NULL_HANDLE;
    meshPipeline_ = gridPipeline_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    ctx_ = nullptr;
}

}  // namespace me::render
