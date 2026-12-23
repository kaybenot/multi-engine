// GPU-driven parts of the frame (docs/design/gpu-culling.md):
//   - lights -> clusters in a compute pass (shaders/lightclusters.slang) when a view has very many lights;
//   - culling of the camera and of the shadow cascades in a compute pass (csCull): every opaque item is tested against
//     every view, the visible ones are copied into their batch's part of the view's instance buffer and counted into
//     the batch's indirect draw; the passes then draw each batch with drawIndexedIndirect, several batches with the
//     same bindings in one call (multi-draw indirect).
// Everything here works per render(): its inputs go into the frame ring, its outputs into a device-local buffer per
// frame in flight (FrameRing::driven) that later render() calls of the same frame append to.
#include "SceneRendererInternal.h"

namespace me::render {

namespace {

// CullItem / CullView of shaders/culling.slang
struct CullItemGpu {
    float sphere[4];
    uint32_t batch = 0, first = 0, flags = 0, pad = 0;
};
static_assert(sizeof(CullItemGpu) == 32);
struct CullViewGpu {
    float planes[6][4];
    uint32_t params[4];
    float pad[4];
};
static_assert(sizeof(CullViewGpu) == 128);
constexpr uint32_t kCullCaster = 1, kCullNever = 2;
constexpr uint32_t kArgsStride = 20;  // drawIndexedIndirect: indexCount, instanceCount, firstIndex, vertexOffset, firstInstance
constexpr uint32_t kMaxCullViews = 1 + ShadowPlanner::kMaxCascades;

}  // namespace

bool SceneRenderer::createGpuDriven(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    std::string error;
    const std::vector<uint32_t> lightCode = readSpirv(shaderDirectory + "/lightclusters.csLightClusters" + rhi::shaderFileSuffix(device.caps()), &error);
    const std::vector<uint32_t> cullCode = readSpirv(shaderDirectory + "/culling.csCull" + rhi::shaderFileSuffix(device.caps()), &error);
    if (lightCode.empty() || cullCode.empty()) return false;
    rhi::ResourceBinding b[5]{};
    for (uint32_t i = 0; i < 5; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}};
    lightClusterLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 3));
    cullLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 5));
    if (!lightClusterLayout_ || !cullLayout_) return false;
    const rhi::PushConstantRange lightRange{rhi::shader_stage::Compute, 0, sizeof(lightPush_)};
    const rhi::PushConstantRange cullRange{rhi::shader_stage::Compute, 0, 16};
    lightClusterPipelineLayout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&lightClusterLayout_, 1),
                                                               std::span<const rhi::PushConstantRange>(&lightRange, 1), "light clusters"});
    cullPipelineLayout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&cullLayout_, 1),
                                                       std::span<const rhi::PushConstantRange>(&cullRange, 1), "culling"});
    if (!lightClusterPipelineLayout_ || !cullPipelineLayout_) return false;
    rhi::ShaderModule lights = createModule(device, lightCode, "lightclusters.csLightClusters");
    rhi::ShaderModule cull = createModule(device, cullCode, "culling.csCull");
    if (lights) lightClusterPipeline_ = device.createComputePipeline({lights, "csLightClusters", lightClusterPipelineLayout_, "light clusters"});
    if (cull) cullPipeline_ = device.createComputePipeline({cull, "csCull", cullPipelineLayout_, "culling"});
    if (lights) device.destroyShader(lights);
    if (cull) device.destroyShader(cull);
    return lightClusterPipeline_ && cullPipeline_;
}

void SceneRenderer::destroyGpuDriven() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    if (lightClusterPipeline_) device.destroyPipeline(lightClusterPipeline_);
    if (cullPipeline_) device.destroyPipeline(cullPipeline_);
    if (lightClusterPipelineLayout_) device.destroyPipelineLayout(lightClusterPipelineLayout_);
    if (cullPipelineLayout_) device.destroyPipelineLayout(cullPipelineLayout_);
    if (lightClusterLayout_) device.destroySetLayout(lightClusterLayout_);
    if (cullLayout_) device.destroySetLayout(cullLayout_);
    lightClusterPipeline_ = cullPipeline_ = {};
    lightClusterPipelineLayout_ = cullPipelineLayout_ = {};
    lightClusterLayout_ = cullLayout_ = {};
    for (FrameRing& r : rings_) {
        destroyBufferLater(r.driven);
        for (rhi::ResourceSetPool pool : r.drivenPools) device.destroySetPool(pool);
        r.drivenPools.clear();
        r.drivenUsed = 0;
        r.drivenPool = 0;
    }
}

bool SceneRenderer::gpuLightsWanted(const SceneView& view) const {
    if (lightAssignment_ == GpuWork::Off || !lightClusterPipeline_) return false;
    if (lightAssignment_ == GpuWork::On) return true;
    uint32_t positional = 0;
    for (const SceneLight& l : view.lighting.lights)
        if (l.type != LightType::Directional && l.range > 0.0f && l.intensity > 0.0f) ++positional;
    return std::min(positional, maxLights_) >= kGpuLightsFrom;
}

bool SceneRenderer::gpuCullingWanted(size_t opaqueCount) const {
    if (gpuCulling_ == GpuWork::Off || !cullPipeline_ || !ctx_->caps().indirectFirstInstance || opaqueCount == 0) return false;
    return gpuCulling_ == GpuWork::On || opaqueCount >= kGpuCullingFrom;
}

void SceneRenderer::planBatches(size_t opaqueCount) {
    cullBatches_.clear();
    size_t first = 0;
    while (first < opaqueCount) {
        size_t last = first + 1;
        if (!skinnedItem(first))
            while (last < opaqueCount && sameDraw(first, last)) ++last;
        const DrawItem& head = sorted_[first];
        const MeshHandle h = head.mesh < meshes_.size() && meshes_[head.mesh].indexCount ? head.mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const bool part = h == head.mesh && head.indexCount > 0 && uint64_t{head.firstIndex} + head.indexCount <= mesh.indexCount;
        CullBatch b;
        b.first = static_cast<uint32_t>(first);
        b.count = static_cast<uint32_t>(last - first);
        b.indexCount = part ? head.indexCount : mesh.indexCount;
        b.firstIndex = mesh.firstIndex + (part ? head.firstIndex : 0);
        b.firstVertex = mesh.firstVertex;
        b.arenaPage = mesh.arenaPage;
        b.mesh = h;
        b.material = head.material;
        b.skinned = skinnedItem(first);
        for (size_t i = first; i < last && !b.casters; ++i) b.casters = sorted_[i].castShadows && mesh.indexCount;
        cullBatches_.push_back(b);
        first = last;
    }
}

bool SceneRenderer::reserveGpuDriven(uint32_t frameIndex, size_t opaqueCount) {
    const size_t align = std::max<size_t>(alignment_, 16);
    size_t bytes = 0;
    if (build_.gpuLights) {
        build_.clusterOffset = 0;
        build_.indexOffset = alignUp(size_t{ClusteredLights::kClusters} * 8, align);
        bytes = alignUp(build_.indexOffset + size_t{ClusteredLights::kClusters} * ClusteredLights::kGpuMaxPerCluster * 4, align);
    }
    if (build_.gpuCulling) {
        build_.argsOffset = bytes;
        build_.culledOffset = alignUp(bytes + size_t{kMaxCullViews} * cullBatches_.size() * kArgsStride, align);
        bytes = alignUp(build_.culledOffset + size_t{kMaxCullViews} * opaqueCount * sizeof(SceneInstance), align);
    }
    if (bytes == 0) return true;
    // a per-frame-slot buffer that render() calls append to; one that grows is replaced (earlier calls keep the old one alive)
    FrameRing& ring = rings_[frameIndex];
    size_t start = alignUp(ring.drivenUsed, align);
    if (!ring.driven.buffer || start + bytes > ring.driven.capacity) {
        size_t capacity = std::max<size_t>(ring.driven.capacity * 2, 8u << 20);
        while (capacity < bytes) capacity *= 2;
        destroyBufferLater(ring.driven);
        if (!createBuffer(ring.driven, "GPU-driven (light clusters, culling)", capacity,
                          rhi::buffer_usage::Storage | rhi::buffer_usage::Indirect | rhi::buffer_usage::Vertex | rhi::buffer_usage::TransferDst, false)) {
            logError("GPU-driven buffer allocation failed ({} bytes): lights and culling on the CPU", capacity);
            ring.driven = Buffer{};
            return false;
        }
        start = 0;
    }
    ring.drivenUsed = start + bytes;
    build_.drivenBuffer = ring.driven.buffer;
    build_.clusterOffset += start;
    build_.indexOffset += start;
    build_.argsOffset += start;
    build_.culledOffset += start;
    return true;
}

void SceneRenderer::planCulling(const SceneView& view, const Mat4& viewProj, size_t opaqueCount) {
    ME_PROFILE_SCOPE("Render: culling plan");
    // bounds of every opaque item (the same mesh fallback as drawing; a skinned item's follow its pose)
    std::vector<uint32_t> batchOf(opaqueCount, 0);
    for (uint32_t b = 0; b < cullBatches_.size(); ++b)
        for (uint32_t i = 0; i < cullBatches_[b].count; ++i) batchOf[cullBatches_[b].first + i] = b;
    cullItems_.resize(opaqueCount * sizeof(CullItemGpu));
    auto* items = reinterpret_cast<CullItemGpu*>(cullItems_.data());
    JobSystem::instance().parallelFor(opaqueCount, 2048, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            const DrawItem& item = sorted_[i];
            const MeshHandle h = item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0;
            const GpuMesh& mesh = meshes_[h];
            const bool posed = skinnedItem(i);
            const Sphere s = instanceBounds(item.instance, posed ? item.boundsMin : mesh.boundsMin, posed ? item.boundsMax : mesh.boundsMax);
            CullItemGpu& c = items[i];
            c = CullItemGpu{};
            c.sphere[0] = s.center.x;
            c.sphere[1] = s.center.y;
            c.sphere[2] = s.center.z;
            c.sphere[3] = s.radius;
            c.batch = batchOf[i];
            c.first = cullBatches_[c.batch].first;
            if (item.castShadows && mesh.indexCount) c.flags |= kCullCaster;
            // vertex animation (wind, waves) moves vertices outside the mesh's bounds: never culled
            const ShaderHandle shader = materials_[item.material].shader;
            if (shaders_[shader].meta && shaders_[shader].meta->state.vertexOffset) c.flags |= kCullNever;
        }
    });

    // the views: the camera, then the cascades drawn this frame (casters only, the near plane ignored: depth clamp)
    cullViews_.clear();
    auto addView = [&](const Frustum& f, bool shadow) {
        CullViewGpu v{};
        std::memcpy(v.planes, f.planes, sizeof(v.planes));
        v.params[0] = shadow ? 1u : 0u;
        v.params[1] = shadow ? 1u : 0u;
        const size_t at = cullViews_.size();
        cullViews_.resize(at + sizeof(v));
        std::memcpy(cullViews_.data() + at, &v, sizeof(v));
    };
    addView(Frustum::fromViewProj(viewProj), false);
    for (int& v : cascadeCullView_) v = -1;
    uint32_t viewCount = 1;
    const std::vector<ShadowCascade>& cascades = shadowPlanner_->cascades();
    for (ShadowDraw& d : shadowDraws_) {
        if (d.layer < 0 || d.cullView < 0) continue;
        const size_t c = static_cast<size_t>(d.layer);
        if (c >= cascades.size() || viewCount >= kMaxCullViews) {  // (never: the planner has at most kMaxCascades)
            d.cullView = -1;
            continue;
        }
        cascadeCullView_[c] = static_cast<int>(viewCount);
        d.cullView = static_cast<int>(viewCount++);
        addView(cascades[c].frustum, true);
    }
    cullViewCount_ = viewCount;
    (void)view;
}

size_t SceneRenderer::gpuDrivenUploadBytes() const {
    const ClusteredLights& cl = *clusters_;
    size_t bytes = 0;
    if (build_.gpuLights) bytes += alignUp(std::max<size_t>(cl.gpuBounds().size(), 1) * sizeof(GpuLightBounds), alignment_);
    if (build_.gpuCulling)
        bytes += alignUp(cullItems_.size(), alignment_) + alignUp(cullViews_.size(), alignment_) +
                 alignUp(size_t{cullViewCount_} * cullBatches_.size() * kArgsStride, alignment_);
    return bytes;
}

rhi::ResourceSet SceneRenderer::allocateDrivenSet(uint32_t frameIndex, rhi::ResourceSetLayout layout, uint32_t storageBuffers) {
    FrameRing& ring = rings_[frameIndex];
    (void)storageBuffers;
    for (;;) {
        bool fresh = false;
        if (ring.drivenPool == ring.drivenPools.size()) {
            const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kSetsPerPool * 5};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
            if (!pool) return {};
            ring.drivenPools.push_back(pool);
            fresh = true;
        }
        const rhi::ResourceSet set = ctx_->allocateSet(ring.drivenPools[ring.drivenPool], layout);
        if (set || fresh) return set;
        ++ring.drivenPool;  // full: the next one
    }
}

bool SceneRenderer::writeGpuDriven(uint32_t frameIndex, uint8_t* data, size_t base) {
    const ClusteredLights& cl = *clusters_;
    const rhi::Buffer ringBuffer = rings_[frameIndex].buffer.buffer;
    size_t at = 0;
    if (build_.gpuLights) {
        const size_t bytes = std::max<size_t>(cl.gpuBounds().size(), 1) * sizeof(GpuLightBounds);
        std::memset(data + at, 0, bytes);
        if (!cl.gpuBounds().empty()) std::memcpy(data + at, cl.gpuBounds().data(), cl.gpuBounds().size() * sizeof(GpuLightBounds));
        build_.lightBoundsOffset = base + at;
        build_.lightSet = allocateDrivenSet(frameIndex, lightClusterLayout_, 3);
        if (!build_.lightSet) return false;
        const rhi::ResourceWrite writes[3] = {
            rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, ringBuffer, build_.lightBoundsOffset, bytes),
            rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, build_.drivenBuffer, build_.clusterOffset, size_t{ClusteredLights::kClusters} * 8),
            rhi::bufferWrite(2, rhi::ResourceType::StorageBuffer, build_.drivenBuffer, build_.indexOffset,
                             size_t{ClusteredLights::kClusters} * ClusteredLights::kGpuMaxPerCluster * 4),
        };
        ctx_->updateSet(build_.lightSet, writes);
        at += alignUp(bytes, alignment_);
    }
    if (build_.gpuCulling) {
        const size_t itemBytes = cullItems_.size(), viewBytes = cullViews_.size();
        const size_t argBytes = size_t{cullViewCount_} * cullBatches_.size() * kArgsStride;
        const size_t oItems = at, oViews = oItems + alignUp(itemBytes, alignment_), oArgs = oViews + alignUp(viewBytes, alignment_);
        std::memcpy(data + oItems, cullItems_.data(), itemBytes);
        std::memcpy(data + oViews, cullViews_.data(), viewBytes);
        // every view's draws start with no instances: csCull counts them
        auto* args = reinterpret_cast<uint32_t*>(data + oArgs);
        for (uint32_t v = 0; v < cullViewCount_; ++v)
            for (const CullBatch& b : cullBatches_) {
                args[0] = b.indexCount;
                args[1] = 0;
                args[2] = b.firstIndex;
                args[3] = b.firstVertex;
                args[4] = b.first;
                args += 5;
            }
        build_.cullInputOffset = base + oArgs;
        build_.cullSet = allocateDrivenSet(frameIndex, cullLayout_, 5);
        if (!build_.cullSet) return false;
        const size_t opaque = build_.opaqueCount;
        const rhi::ResourceWrite writes[5] = {
            rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, ringBuffer, base + oItems, itemBytes),
            rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, ringBuffer, base + oViews, viewBytes),
            rhi::bufferWrite(2, rhi::ResourceType::StorageBuffer, ringBuffer, build_.instanceOffset, opaque * sizeof(SceneInstance)),
            rhi::bufferWrite(3, rhi::ResourceType::StorageBuffer, build_.drivenBuffer, build_.argsOffset, argBytes),
            rhi::bufferWrite(4, rhi::ResourceType::StorageBuffer, build_.drivenBuffer, build_.culledOffset,
                             size_t{cullViewCount_} * opaque * sizeof(SceneInstance)),
        };
        ctx_->updateSet(build_.cullSet, writes);
        at = oArgs + alignUp(argBytes, alignment_);
    }
    return true;
}

void SceneRenderer::recordLightClusters(rhi::CommandList& cmd) {
    if (!build_.lightSet) return;
    cmd.bindPipeline(rhi::BindPoint::Compute, lightClusterPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, lightClusterPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.lightSet, 1));
    cmd.pushConstants(lightClusterPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(lightPush_), lightPush_);
    cmd.dispatch((ClusteredLights::kClusters + 63) / 64, 1, 1);
    // every pass after this one reads the clusters through the frame set (which the graph does not track)
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::AllCommands,
                                   rhi::access::ShaderStorageRead | rhi::access::ShaderRead});
}

void SceneRenderer::recordCulling(rhi::CommandList& cmd) {
    if (!build_.cullSet || cullBatches_.empty()) return;
    const uint64_t argBytes = uint64_t{cullViewCount_} * cullBatches_.size() * kArgsStride;
    const rhi::BufferCopy copy{build_.cullInputOffset, build_.argsOffset, argBytes};
    cmd.copyBuffer(build_.ringBuffer, build_.drivenBuffer, std::span<const rhi::BufferCopy>(&copy, 1));
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::ComputeShader,
                                   rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite});
    cmd.bindPipeline(rhi::BindPoint::Compute, cullPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.cullSet, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(build_.opaqueCount), cullViewCount_, static_cast<uint32_t>(cullBatches_.size()), 0};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch((static_cast<uint32_t>(build_.opaqueCount) + 63) / 64, cullViewCount_, 1);
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::DrawIndirect | rhi::stage::VertexAttributeInput,
                                   rhi::access::IndirectCommandRead | rhi::access::VertexAttributeRead});
}

void SceneRenderer::drawCulled(rhi::CommandList& cmd, uint32_t view, CulledPass pass, size_t begin, size_t end, std::span<const rhi::Format> colorFormats,
                               rhi::Format depthFormat, uint32_t samples, rhi::ResourceSet set0, size_t frameOffset) {
    if (view >= cullViewCount_ || cullBatches_.empty()) return;
    const uint64_t instances = build_.culledOffset + uint64_t{view} * build_.opaqueCount * sizeof(SceneInstance);
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&build_.drivenBuffer, 1), std::span<const uint64_t>(&instances, 1));
    const uint64_t args = build_.argsOffset + uint64_t{view} * cullBatches_.size() * kArgsStride;
    const bool shadow = pass == CulledPass::Shadow;
    rhi::Pipeline boundPipeline = {};
    MaterialHandle boundMaterial = UINT32_MAX;
    BoundMesh boundMesh;
    // the batches of the items [begin, end): sorted by their first item
    auto batchAt = [&](size_t item) {
        return static_cast<size_t>(std::partition_point(cullBatches_.begin(), cullBatches_.end(), [&](const CullBatch& x) { return x.first < item; }) -
                                   cullBatches_.begin());
    };
    const rhi::Format colorFormat = colorFormats.empty() ? rhi::Format::Undefined : colorFormats[0];
    const size_t count = batchAt(end);
    size_t b = batchAt(begin);
    while (b < count) {
        const CullBatch& batch = cullBatches_[b];
        if (shadow && !batch.casters) {
            ++b;
            continue;
        }
        // the batches that one call can draw: the same pipeline, material, vertex and index buffers (multi-draw indirect):
        // parts of one mesh, and different meshes in one page of the mesh arena. In a cascade, batches without casters
        // in between go along: the GPU counted no instances into them
        size_t e = b + 1;
        uint32_t meshCount = 1;
        if (!batch.skinned) {
            MeshHandle lastMesh = batch.mesh;
            for (size_t k = b + 1; k < count; ++k) {
                const CullBatch& next = cullBatches_[k];
                if (next.skinned || next.material != batch.material) break;
                if (next.mesh != batch.mesh && (batch.arenaPage == kNoArenaPage || next.arenaPage != batch.arenaPage)) break;
                if (shadow && !next.casters) continue;
                if (next.mesh != lastMesh) ++meshCount;
                lastMesh = next.mesh;
                e = k + 1;
            }
        }
        const MaterialHandle mat = batch.material;
        const GpuMaterial& material = materials_[mat];
        rhi::Pipeline pipeline = {};
        if (material.textures) {
            switch (pass) {
                case CulledPass::Camera: pipeline = pipelineFor(mat, colorFormat, depthFormat, -1, -1, -1, samples); break;
                case CulledPass::GBuffer: pipeline = gbufferPipelineFor(material.shader, colorFormats, backgroundFor(mat)); break;
                case CulledPass::Prepass: pipeline = prepassPipelineFor(material.shader, samples, backgroundFor(mat)); break;
                case CulledPass::Shadow: pipeline = shadowPipelineFor(material.shader, backgroundFor(mat)); break;
            }
        }
        if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
            if (pipeline != boundPipeline) {
                cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                boundPipeline = pipeline;
                boundMaterial = UINT32_MAX;
            }
            if (mat != boundMaterial) {
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(frameOffset), static_cast<uint32_t>(materialOffsets_[mat])};
                const rhi::ResourceSet sets[2] = {set0, material.textures};
                cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                boundMaterial = mat;
            }
            const GpuMesh& mesh = meshes_[batch.mesh];
            bindMesh(cmd, batch.first, mesh, boundMesh);
            const CullBatch& lastBatch = cullBatches_[e - 1];
            if (cmd.capturing()) tagDraw(cmd, batch.mesh, mat, batch.first, lastBatch.first + lastBatch.count, nullptr, meshCount);
            cmd.drawIndexedIndirect(build_.drivenBuffer, args + b * kArgsStride, static_cast<uint32_t>(e - b), kArgsStride);
            // (what was submitted: how many instances the GPU kept is known only on the GPU)
            uint32_t submitted = 0;
            uint64_t triangles = 0;
            for (size_t k = b; k < e; ++k) {
                if (shadow && !cullBatches_[k].casters) continue;
                submitted += cullBatches_[k].count;
                triangles += uint64_t{cullBatches_[k].indexCount / 3} * cullBatches_[k].count;
            }
            if (shadow) {
                ++stats_.shadowDrawCalls;
                stats_.shadowTriangles += triangles;
            } else if (pass == CulledPass::Camera || pass == CulledPass::GBuffer) {
                ++stats_.drawCalls;
                stats_.instances += submitted;
                stats_.triangles += triangles;
            }
        }
        b = e;
    }
}

}  // namespace me::render
