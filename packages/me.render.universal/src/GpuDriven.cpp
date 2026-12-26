// GPU-driven parts of the frame (docs/design/gpu-driven.md):
//   - lights -> clusters in a compute pass (shaders/lightclusters.slang) when a view has very many lights;
//   - culling of the camera, the shadow cascades and the local lights' atlas tiles in compute passes (shaders/culling.slang):
//     every opaque item is tested against every view, the visible ones are counted into their batch's indirect draw and
//     copied into its part of the view's instance buffer, in the order of the items (shaders/cullemit.slang); the passes then draw the batches that share their
//     bindings (a bucket) with one indirect call, which skips the empty ones (shaders/cullcompact.slang);
//   - occlusion culling of the camera in two steps: first what last frame's depth pyramid does not hide, then, against the
//     pyramid of that, what was put aside (recordLateCulling); the same for the casters of the cascades and of the tiles,
//     seen from the light (recordLateShadowCulling, recordTileCulling), and for parts of renderer extensions, terrain
//     patches (ExtensionCulling).
// Everything here works per render(): its inputs go into the frame ring, its outputs into a device-local buffer per
// frame in flight (FrameRing::driven) that later render() calls of the same frame append to.
#include "SceneRendererInternal.h"

namespace me::render {

namespace {

// CullItem / CullView of shaders/culling.slang
struct CullItemGpu {
    float sphere[4];
    float extent[4];
    uint32_t batch = 0, first = 0, flags = 0, pad = 0;
};
static_assert(sizeof(CullItemGpu) == 48);
struct CullViewGpu {
    float planes[6][4];
    uint32_t params[4];   // ignore the near plane, casters only, test against a pyramid (kCameraPyramid ...), a late view
    float reach[4];       // a local light's sphere
    float occluder[16];   // the matrix of the pyramid's depth
    float screen[4];      // its size in pixels, its mips
    float place[4];       // where the view's part of it starts; how much nearer an item must be than what hides it; by how much its box is grown
    uint32_t links[4];    // which part of the items put aside is the view's; of a late view: the view that gets its items too; its
                          // count of hidden items; of a late view: the view whose outputs it writes
};
static_assert(sizeof(CullViewGpu) == 240);
constexpr uint32_t kCameraPyramid = 1, kShadowPyramid = 2;
constexpr uint32_t kNoView = UINT32_MAX;
constexpr uint32_t kAsideCounts = 8;  // ME_ASIDE_COUNTS: the camera's, the cascades', the tiles'
constexpr uint32_t kTileCount = 1 + ShadowPlanner::kMaxCascades;
static_assert(kTileCount < kAsideCounts);
constexpr uint32_t kCullCaster = 1, kCullNever = 2;
constexpr uint32_t kArgsStride = 20;  // drawIndexedIndirect: indexCount, instanceCount, firstIndex, vertexOffset, firstInstance
constexpr uint32_t kNoBucket = UINT32_MAX;
constexpr uint32_t kBucketWords = 5;  // CompactBatch of shaders/cullcompact.slang
// The device memory the culling of atlas tiles uses at once: more tiles than fit are culled and drawn in turns.
constexpr size_t kTileChunkBytes = 16u << 20;

// The bytes of a bit field (meBitFieldSize in shaders/lib/me_cullbits.slang).
constexpr size_t bitFieldBytes(size_t n) { return ((n + 31) / 32 + (n + 1023) / 1024) * 4; }
// The bytes of what `views` views put aside of n items (cullAside): the counts, then a bit per item.
constexpr size_t asideBytes(size_t views, size_t n) { return (kAsideCounts + views * ((n + 31) / 32)) * 4; }

// A light's matrix with its depth the other way round, as the pyramids of shadow maps have it: 1 at the light.
Mat4 reversedDepth(const Mat4& m) {
    Mat4 r = m;
    for (int k = 0; k < 4; ++k) r.m[k][2] = m.m[k][3] - m.m[k][2];
    return r;
}

void grow(Vec3& boundsMin, Vec3& boundsMax, const Vec3& lo, const Vec3& hi) {
    boundsMin = {std::min(boundsMin.x, lo.x), std::min(boundsMin.y, lo.y), std::min(boundsMin.z, lo.z)};
    boundsMax = {std::max(boundsMax.x, hi.x), std::max(boundsMax.y, hi.y), std::max(boundsMax.z, hi.z)};
}

uint32_t groups64(size_t n) { return static_cast<uint32_t>((n + 63) / 64); }

// Waits of the culling passes: the draws of earlier culling have read their arguments and instances before they are
// written again; what a pass wrote is there for the next one; the results are there for the draws.
void waitForDraws(rhi::CommandList& cmd) {
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::DrawIndirect | rhi::stage::VertexAttributeInput | rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite,
                                   rhi::stage::AllTransfer | rhi::stage::ComputeShader,
                                   rhi::access::TransferWrite | rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite});
}
void waitForInputs(rhi::CommandList& cmd) {
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllTransfer | rhi::stage::ComputeShader, rhi::access::TransferWrite | rhi::access::ShaderStorageWrite,
                                   rhi::stage::ComputeShader, rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite});
}
void readyForDraws(rhi::CommandList& cmd) {
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::DrawIndirect | rhi::stage::VertexAttributeInput,
                                   rhi::access::IndirectCommandRead | rhi::access::VertexAttributeRead});
}

}  // namespace

bool SceneRenderer::createGpuDriven(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    rhi::ResourceBinding b[9]{};
    for (uint32_t i = 0; i < 6; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}};
    b[6] = {6, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}};  // the occlusion pyramid
    b[7] = {7, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}};
    b[8] = {8, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}};  // the cascades'
    lightClusterLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 3));
    cullLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 9));
    compactLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 5));
    if (!lightClusterLayout_ || !cullLayout_ || !compactLayout_) return false;
    const rhi::PushConstantRange lightRange{rhi::shader_stage::Compute, 0, sizeof(lightPush_)};
    const rhi::PushConstantRange cullRange{rhi::shader_stage::Compute, 0, 16};
    lightClusterPipelineLayout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&lightClusterLayout_, 1),
                                                               std::span<const rhi::PushConstantRange>(&lightRange, 1), "light clusters"});
    cullPipelineLayout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&cullLayout_, 1),
                                                       std::span<const rhi::PushConstantRange>(&cullRange, 1), "culling"});
    compactPipelineLayout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&compactLayout_, 1),
                                                          std::span<const rhi::PushConstantRange>(&cullRange, 1), "culling (compaction)"});
    if (!lightClusterPipelineLayout_ || !cullPipelineLayout_ || !compactPipelineLayout_) return false;
    auto pipeline = [&](const char* file, const char* entry, rhi::PipelineLayout layout, const char* name) {
        const std::string module = std::string(file) + "." + entry;
        std::string error;
        const std::vector<uint32_t> code = readSpirv(shaderDirectory + "/" + module + rhi::shaderFileSuffix(device.caps()), &error);
        rhi::ShaderModule shader = createModule(device, code, module);
        if (!shader) return rhi::Pipeline{};
        const rhi::Pipeline p = device.createComputePipeline({shader, entry, layout, name});
        device.destroyShader(shader);
        return p;
    };
    lightClusterPipeline_ = pipeline("lightclusters", "csLightClusters", lightClusterPipelineLayout_, "light clusters");
    cullPipeline_ = pipeline("culling", "csCull", cullPipelineLayout_, "culling");
    if (!lightClusterPipeline_ || !cullPipeline_) return false;
    cullEmitPipeline_ = pipeline("cullemit", "csCullEmit", cullPipelineLayout_, "culling (instances)");
    if (!cullEmitPipeline_) return false;
    // (without these it does a little less)
    cullLatePipeline_ = pipeline("culling", "csCullLate", cullPipelineLayout_, "culling (late)");
    if (device.caps().drawIndirectCount && device.caps().indirectFirstInstance)
        compactMarkPipeline_ = pipeline("cullcompactmark", "csCompactMark", compactPipelineLayout_, "culling (compaction marks)");
    if (compactMarkPipeline_) compactPipeline_ = pipeline("cullcompact", "csCompact", compactPipelineLayout_, "culling (compaction)");
    return true;
}

void SceneRenderer::destroyGpuDriven() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (rhi::Pipeline* p : {&lightClusterPipeline_, &cullPipeline_, &cullLatePipeline_, &compactPipeline_, &cullEmitPipeline_, &compactMarkPipeline_}) {
        if (*p) device.destroyPipeline(*p);
        *p = {};
    }
    for (rhi::PipelineLayout* l : {&lightClusterPipelineLayout_, &cullPipelineLayout_, &compactPipelineLayout_}) {
        if (*l) device.destroyPipelineLayout(*l);
        *l = {};
    }
    for (rhi::ResourceSetLayout* l : {&lightClusterLayout_, &cullLayout_, &compactLayout_}) {
        if (*l) device.destroySetLayout(*l);
        *l = {};
    }
    for (FrameRing& r : rings_) {
        destroyBufferLater(r.driven);
        for (rhi::ResourceSetPool pool : r.drivenPools) device.destroySetPool(pool);
        r.drivenPools.clear();
        r.drivenUsed = 0;
        r.drivenPool = 0;
    }
}

void SceneRenderer::destroyHiddenCounts(Target& target) {
    for (Target::HiddenCount& h : target.hidden) {
        if (h.buffer) ctx_->destroyBuffer(h.buffer);  // (once the GPU is done with it)
        h = {};
    }
}

// (alpha-clipped surfaces hide nothing while they are drawn: leaves lie over leaves, and every layer would be lit)
bool SceneRenderer::depthPrepassWanted(const SceneView& view) const {
    if (depthPrepass_ != GpuWork::Auto) return depthPrepass_ == GpuWork::On;
    uint32_t lamps = 0;
    for (const SceneLight& l : view.lighting.lights)
        if (l.type != LightType::Directional && l.range > 0.0f && l.intensity > 0.0f && ++lamps >= kDepthPrepassFromLights) return true;
    return std::ranges::any_of(build_.used, [this](MaterialHandle m) {
        const ShaderRenderState& state = shaders_[materials_[m].shader].meta->state;
        return state.alphaClip && !state.transparent;
    });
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
    if (gpuCulling_ == GpuWork::Off || !cullPipeline_ || opaqueCount == 0) return false;
    if (gpuCulling_ == GpuWork::On || opaqueCount >= kGpuCullingFrom) return true;
    // (posed objects are a draw each on the CPU path, in every pass and shadow map)
    size_t posed = 0;
    for (size_t i = 0; i < opaqueCount; ++i) posed += skinnedItem(i);
    return posed >= kGpuCullingFromSkinned;
}

bool SceneRenderer::occlusionWanted(size_t opaqueCount) const {
    if (occlusionCulling_ == GpuWork::Off || !cullLatePipeline_ || !effects_ || capture_.active) return false;
    if (occlusionCulling_ == GpuWork::On || opaqueCount >= kOcclusionFrom) return true;
    // few but detailed objects (a scanned building in some hundred pieces): the test costs the same, hidden triangles do not
    uint64_t triangles = 0;
    for (size_t i = 0; i < std::min(opaqueCount, sorted_.size()); ++i)
        if ((triangles += itemIndices(sorted_[i]).count / 3) >= kOcclusionFromTriangles) return true;
    return false;
}

// Parts of extensions alone (a terrain with few objects on it): the scene's items may stay on the CPU then.
bool SceneRenderer::partsOcclusionWanted(uint32_t parts) const {
    if (occlusionCulling_ == GpuWork::Off || gpuCulling_ == GpuWork::Off || !cullPipeline_ || !cullLatePipeline_ || !effects_ || parts == 0 || capture_.active) return false;
    return occlusionCulling_ == GpuWork::On || parts >= kOcclusionFromParts;
}

bool SceneRenderer::casterOcclusionWanted(size_t opaqueCount, bool on) const {
    if (!on || !occlusionWanted(opaqueCount) || !shadowsConfigured_ || !shadowSettings_.enabled) return false;
    return occlusionCulling_ == GpuWork::On || ctx_->caps().multiDrawIndirect;
}

void SceneRenderer::planBatches(size_t opaqueCount) {
    ME_PROFILE_SCOPE("Render: draw batches");
    cullBatches_.clear();
    size_t first = 0;
    while (first < opaqueCount) {
        size_t last = first + 1;
        if (!skinnedItem(first))
            while (last < opaqueCount && (drawn_[last].flags & DrawnItem::LikePrevious) && !skinnedItem(last)) ++last;  // (sameDraw())
        const DrawItem& head = sorted_[first];
        const MeshHandle h = head.mesh < meshes_.size() && meshes_[head.mesh].indexCount ? head.mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const IndexRange indices = itemIndices(head);
        CullBatch b;
        b.first = static_cast<uint32_t>(first);
        b.count = static_cast<uint32_t>(last - first);
        b.indexCount = indices.count;
        b.firstIndex = mesh.firstIndex + indices.first;
        // (as bindMesh() binds them)
        b.firstVertex = !skinnedItem(first) ? mesh.firstVertex : readsBindPose(head.material) ? 0u : skinnedOffset_[first] / static_cast<uint32_t>(sizeof(MeshVertex));
        b.mesh = h;
        b.material = head.material;
        b.buffers = buffersOf(first, h, head.material);
        for (size_t i = first; i < last && !b.casters; ++i) b.casters = (drawn_[i].flags & DrawnItem::Caster) != 0;
        cullBatches_.push_back(b);
        first = last;
    }
}

// Which batches one indirect call covers. The camera's are runs of batches: materials that share draws, buffers in common (parts of
// one mesh, different meshes in one page of the mesh arena, or posed ones, whose vertices are all in one buffer). So are the shadows' without compaction; with it their draws
// can be put together in any order, and as a shadow map only holds depth, every material whose vertices stay where the mesh
// has them and that clips nothing is drawn with the same pipeline: one call per arena page covers them all.
void SceneRenderer::planBuckets() {
    cameraBuckets_.clear();
    shadowBuckets_.clear();
    batchBuckets_.assign(cullBatches_.size() * kBucketWords, kNoBucket);
    const uint32_t most = build_.compactDraws ? std::max(ctx_->caps().maxIndirectDraws, 1u) : UINT32_MAX;
    auto add = [&](CullBucket& bucket, const CullBatch& b) {
        bucket.instances += b.count;
        bucket.triangles += uint64_t{b.indexCount / 3} * b.count;
        bucket.unbounded |= b.unbounded;
        grow(bucket.boundsMin, bucket.boundsMax, b.boundsMin, b.boundsMax);
    };
    auto runs = [&](std::vector<CullBucket>& buckets, bool shadow) {
        const uint32_t count = static_cast<uint32_t>(cullBatches_.size());
        for (uint32_t b = 0; b < count;) {
            const CullBatch& batch = cullBatches_[b];
            if (shadow && !batch.casters) {
                ++b;
                continue;
            }
            CullBucket bucket;
            bucket.batch = bucket.first = b;
            add(bucket, batch);
            uint32_t e = b + 1;
            MeshHandle lastMesh = batch.mesh;
            for (uint32_t k = b + 1; k < count && k - b < most; ++k) {
                const CullBatch& next = cullBatches_[k];
                if (next.buffers != batch.buffers || batchMaterial_[next.material] != batchMaterial_[batch.material]) break;
                if (shadow && !next.casters) continue;  // goes along: the GPU counts no instances into it
                if (next.mesh != lastMesh) ++bucket.meshes;
                lastMesh = next.mesh;
                add(bucket, next);
                e = k + 1;
            }
            bucket.records = e - b;
            const size_t at = shadow ? 2 : 0;
            for (uint32_t k = b; k < e; ++k) {
                batchBuckets_[k * kBucketWords + at] = static_cast<uint32_t>(buckets.size());
                batchBuckets_[k * kBucketWords + at + 1] = b;
            }
            buckets.push_back(bucket);
            b = e;
        }
    };
    runs(cameraBuckets_, false);
    if (shadowDraws_.empty()) return;
    if (!build_.compactDraws) {
        runs(shadowBuckets_, true);
        return;
    }
    // what a batch is drawn with in a shadow map: the material (or its cull mode when nothing else of it matters), the buffers
    constexpr uint64_t kPlain = uint64_t{1} << 32;
    std::unordered_map<MaterialHandle, uint64_t> looks;
    auto lookOf = [&](MaterialHandle mat) {
        auto [it, fresh] = looks.try_emplace(mat, uint64_t{batchMaterial_[mat]});
        if (fresh) {
            const GpuMaterial& material = materials_[mat];
            const ShaderRenderState& state = shaders_[material.shader].meta->state;
            if (material.textures && !state.vertexOffset && !state.alphaClip && !skipsMissing(mat) && shadowPipelineFor(material.shader, backgroundFor(mat)))
                it->second = kPlain | static_cast<uint64_t>(state.cull);
        }
        return it->second;
    };
    struct Key {
        uint64_t look, buffers;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& k) const { return static_cast<size_t>((k.look * 0x9E3779B97F4A7C15ull) ^ (k.buffers * 0xBF58476D1CE4E5B9ull)); }
    };
    std::unordered_map<Key, uint32_t, KeyHash> open;
    for (uint32_t b = 0; b < cullBatches_.size(); ++b) {
        const CullBatch& batch = cullBatches_[b];
        if (!batch.casters) continue;
        auto [it, fresh] = open.try_emplace(Key{lookOf(batch.material), batch.buffers}, 0u);
        if (fresh || shadowBuckets_[it->second].records >= most) {
            it->second = static_cast<uint32_t>(shadowBuckets_.size());
            CullBucket bucket;
            bucket.batch = b;
            shadowBuckets_.push_back(bucket);
        }
        CullBucket& bucket = shadowBuckets_[it->second];
        // (sorted by material, then mesh: a mesh used by several materials counts once per material)
        if (bucket.records > 0 && batch.mesh != cullBatches_[bucket.first].mesh) ++bucket.meshes;
        bucket.first = b;  // (the last batch, until the places are given out below)
        ++bucket.records;
        add(bucket, batch);
        batchBuckets_[b * kBucketWords + 2] = it->second;
    }
    uint32_t place = 0;
    for (CullBucket& bucket : shadowBuckets_) {
        bucket.first = place;
        place += bucket.records;
    }
    std::vector<uint32_t> placed(shadowBuckets_.size(), 0);  // (in the batches' order)
    for (uint32_t b = 0; b < cullBatches_.size(); ++b) {
        uint32_t* info = &batchBuckets_[b * kBucketWords];
        if (info[2] == kNoBucket) continue;
        info[3] = shadowBuckets_[info[2]].first;
        info[4] = info[3] + placed[info[2]]++;
    }
}

bool SceneRenderer::reserveDriven(uint32_t frameIndex, size_t bytes, rhi::Buffer& buffer, size_t& start) {
    // a per-frame-slot buffer that render() calls append to; one that grows is replaced (earlier users keep the old one alive)
    const size_t align = std::max<size_t>(alignment_, 16);
    FrameRing& ring = rings_[frameIndex];
    start = alignUp(ring.drivenUsed, align);
    if (!ring.driven.buffer || start + bytes > ring.driven.capacity) {
        size_t capacity = std::max<size_t>(ring.driven.capacity * 2, 8u << 20);
        while (capacity < bytes) capacity *= 2;
        destroyBufferLater(ring.driven);
        if (!createBuffer(ring.driven, "GPU-driven (light clusters, culling)", capacity,
                          rhi::buffer_usage::Storage | rhi::buffer_usage::Indirect | rhi::buffer_usage::Vertex | rhi::buffer_usage::TransferDst |
                              rhi::buffer_usage::TransferSrc,
                          false)) {
            logError("GPU-driven buffer allocation failed ({} bytes): the CPU does this frame's work", capacity);
            ring.driven = Buffer{};
            return false;
        }
        start = 0;
    }
    ring.drivenUsed = start + bytes;
    buffer = ring.driven.buffer;
    return true;
}

bool SceneRenderer::reserveGpuDriven(uint32_t frameIndex, size_t opaqueCount) {
    const size_t align = std::max<size_t>(alignment_, 16);
    size_t bytes = 0;
    auto region = [&](uint64_t& offset, size_t size) {
        offset = bytes;
        bytes = alignUp(bytes + size, align);
    };
    auto mostCullViews = [&] { return size_t{build_.cameraViews} + ShadowPlanner::kMaxCascades * (build_.casterOcclusion ? 2 : 1); };
    // (the instances of all views are the largest part, and one binding of the culling passes)
    auto fits = [&] { return !build_.gpuCulling || mostCullViews() * opaqueCount * sizeof(SceneInstance) <= ctx_->caps().maxStorageBufferRange; };
    if (!fits()) build_.casterOcclusion = false;
    if (!fits()) return false;
    build_.asideParts = build_.casterOcclusion ? 1 + ShadowPlanner::kMaxCascades : 1;
    if (build_.gpuLights) {
        region(build_.clusterOffset, size_t{ClusteredLights::kClusters} * 8);
        region(build_.indexOffset, size_t{ClusteredLights::kClusters} * build_.lightsPerCluster * 4);
    }
    if (build_.gpuCulling) {
        const size_t views = mostCullViews(), batches = cullBatches_.size();
        region(build_.argsOffset, views * batches * kArgsStride);
        region(build_.culledOffset, views * opaqueCount * sizeof(SceneInstance));
        region(build_.visibleOffset, views * bitFieldBytes(opaqueCount));
        region(build_.asideOffset, asideBytes(build_.asideParts, opaqueCount));
        if (build_.compactDraws) {
            region(build_.compactOffset, views * batches * kArgsStride);
            region(build_.countsOffset, views * batches * 4);
            region(build_.placesOffset, views * bitFieldBytes(batches));
        }
    }
    if (bytes == 0) return true;
    size_t start = 0;
    if (!reserveDriven(frameIndex, bytes, build_.drivenBuffer, start)) return false;
    for (uint64_t* offset : {&build_.clusterOffset, &build_.indexOffset, &build_.argsOffset, &build_.culledOffset, &build_.asideOffset,
                             &build_.compactOffset, &build_.countsOffset, &build_.visibleOffset, &build_.placesOffset})
        *offset += start;
    return true;
}

bool SceneRenderer::reserveTileCulling(uint32_t frameIndex, size_t opaqueCount, uint32_t tiles) {
    const size_t align = std::max<size_t>(alignment_, 16);
    const size_t batches = cullBatches_.size();
    const size_t perTile = batches * (2 * kArgsStride + 4) + opaqueCount * sizeof(SceneInstance) + bitFieldBytes(opaqueCount) + bitFieldBytes(batches);
    const uint32_t chunk = static_cast<uint32_t>(std::clamp<size_t>(kTileChunkBytes / std::max<size_t>(perTile, 1), 1, tiles));
    size_t bytes = 0;
    auto region = [&](uint64_t& offset, size_t size) {
        offset = bytes;
        bytes = alignUp(bytes + size, align);
    };
    region(build_.tileArgsOffset, chunk * batches * kArgsStride);
    region(build_.tileInstancesOffset, chunk * opaqueCount * sizeof(SceneInstance));
    region(build_.tileCompactOffset, build_.compactDraws ? chunk * batches * kArgsStride : 16);
    region(build_.tileCountsOffset, build_.compactDraws ? chunk * batches * 4 : 16);
    region(build_.tileVisibleOffset, chunk * bitFieldBytes(opaqueCount));
    region(build_.tilePlacesOffset, build_.compactDraws ? chunk * bitFieldBytes(batches) : 16);
    // what the occlusion test puts aside: of the tiles the pyramid knows from before (the others are drawn whole and fill it)
    uint32_t tested = 0;
    bool lost = false;
    build_.tileOcclusion = casterOcclusionWanted(opaqueCount, tileOcclusion_) && effects_->prepareAtlasPyramid(shadowMaps_.atlasSize, build_.view->renderOrigin, lost);
    if (lost) shadowPlanner_->forgetPyramids();
    if (build_.tileOcclusion)
        for (const ShadowView& v : shadowPlanner_->views()) tested += v.render && v.hasPyramid;
    region(build_.tileAsideOffset, tested > 0 ? asideBytes(tested, opaqueCount) : 16);
    size_t start = 0;
    if (!reserveDriven(frameIndex, bytes, build_.tileBuffer, start)) {
        build_.tileOcclusion = false;
        return false;
    }
    for (uint64_t* offset : {&build_.tileArgsOffset, &build_.tileInstancesOffset, &build_.tileCompactOffset, &build_.tileCountsOffset, &build_.tileVisibleOffset,
                             &build_.tilePlacesOffset, &build_.tileAsideOffset})
        *offset += start;
    build_.tiles = tiles;
    build_.lateTiles = tested;
    build_.tilesPerChunk = chunk;
    return true;
}

void SceneRenderer::planCulling(const SceneView& view, const Mat4& viewProj, size_t opaqueCount) {
    ME_PROFILE_SCOPE("Render: culling plan");
    // bounds of every opaque item (the same mesh fallback as drawing; a skinned item's follow its pose)
    if (!build_.gpuCulling) {  // (only the views, for the parts of extensions)
        opaqueCount = 0;
        cullBatches_.clear();
    }
    cullItems_.resize(opaqueCount * sizeof(CullItemGpu));
    auto* items = reinterpret_cast<CullItemGpu*>(cullItems_.data());
    // (whole batches per job: about kLightGrain items, a batch may have more)
    const size_t batchGrain = std::max<size_t>(1, cullBatches_.size() * kLightGrain / std::max<size_t>(opaqueCount, 1));
    JobSystem::instance().parallelFor(cullBatches_.size(), batchGrain, [&](size_t begin, size_t end, unsigned) {
        for (size_t b = begin; b < end; ++b) {
            CullBatch& batch = cullBatches_[b];
            batch.unbounded = false;
            batch.boundsMin = {1e30f, 1e30f, 1e30f};
            batch.boundsMax = {-1e30f, -1e30f, -1e30f};
            for (uint32_t i = batch.first; i < batch.first + batch.count; ++i) {
                const DrawnItem& d = drawn_[i];
                CullItemGpu c;
                c.sphere[0] = d.center.x;
                c.sphere[1] = d.center.y;
                c.sphere[2] = d.center.z;
                c.sphere[3] = d.radius;
                c.extent[0] = d.half.x;
                c.extent[1] = d.half.y;
                c.extent[2] = d.half.z;
                c.extent[3] = 0.0f;
                c.batch = static_cast<uint32_t>(b);
                c.first = batch.first;
                if (d.flags & DrawnItem::Caster) c.flags |= kCullCaster;
                if (d.flags & DrawnItem::Unbounded) {  // (wind, waves move vertices outside the mesh's bounds: never culled)
                    c.flags |= kCullNever;
                    batch.unbounded = true;
                }
                grow(batch.boundsMin, batch.boundsMax, d.center - d.half, d.center + d.half);
                items[i] = c;
            }
        }
    });
    if (build_.gpuCulling) planBuckets();

    // the views: the camera, its late view, then the cascades drawn this frame, their late views, and the atlas tiles
    // (casters only, the near plane ignored: depth clamp)
    cullViews_.clear();
    cullViewBounds_.clear();
    auto addView = [&](const Frustum& f, const ShadowView* tile, bool shadow) -> CullViewGpu& {
        CullViewGpu v{};
        CullViewBounds bounds;
        std::memcpy(v.planes, f.planes, sizeof(v.planes));
        std::memcpy(bounds.planes, f.planes, sizeof(bounds.planes));
        bounds.shadow = shadow;
        v.params[0] = v.params[1] = shadow ? 1u : 0u;
        v.links[1] = kNoView;
        if (tile) {
            const Vec3 c = tile->reach.center;
            v.reach[0] = c.x;
            v.reach[1] = c.y;
            v.reach[2] = c.z;
            v.reach[3] = tile->reach.radius;
            bounds.reachCenter = c;
            bounds.reachRadius = tile->reach.radius;
        }
        const size_t at = cullViews_.size();
        cullViews_.resize(at + sizeof(v));
        std::memcpy(cullViews_.data() + at, &v, sizeof(v));
        cullViewBounds_.push_back(bounds);
        return *reinterpret_cast<CullViewGpu*>(cullViews_.data() + at);
    };
    const Frustum camera = Frustum::fromViewProj(viewProj, true);
    addView(camera, nullptr, false);
    if (build_.occlusion) {
        const ScreenEffects::OcclusionPyramid pyramid = effects_->occlusionPyramid(current_);
        auto occluder = [&](CullViewGpu& v, const Mat4& m) {
            v.params[2] = kCameraPyramid;
            copyMatrix(m, v.occluder);
            v.screen[0] = static_cast<float>(pyramid.width);
            v.screen[1] = static_cast<float>(pyramid.height);
            v.screen[2] = static_cast<float>(pyramid.mips);
        };
        if (build_.lastPyramid) occluder(*reinterpret_cast<CullViewGpu*>(cullViews_.data()), pyramid.viewProj);  // (else everything in the frustum is drawn first)
        CullViewGpu& late = addView(camera, nullptr, false);
        occluder(late, build_.occluderViewProj);
        late.params[3] = 1;
        late.links[1] = 0;
        late.links[3] = 1;
    }
    for (int& v : cascadeCullView_) v = -1;
    uint32_t viewCount = build_.cameraViews;
    const std::vector<ShadowCascade>& cascades = shadowPlanner_->cascades();
    for (ShadowDraw& d : shadowDraws_) {
        if (d.layer < 0 || d.cullView < 0) continue;
        const size_t c = static_cast<size_t>(d.layer);
        if (c >= cascades.size() || viewCount >= build_.cameraViews + ShadowPlanner::kMaxCascades) {  // (never: the planner has at most kMaxCascades)
            d.cullView = -1;
            continue;
        }
        cascadeCullView_[c] = static_cast<int>(viewCount);
        d.cullView = static_cast<int>(viewCount++);
        addView(cascades[c].frustum, nullptr, true);
    }
    build_.cascadeViews = viewCount - build_.cameraViews;
    if (build_.casterOcclusion) {
        // A caster behind others changes nothing in the shadow map. The test is the camera's, with the light's depth reversed;
        // the pyramid may be of any earlier frame (or another camera's): it only decides what is drawn first.
        const ScreenEffects::ShadowPyramid& pyramid = effects_->shadowPyramid();
        auto occluder = [&](size_t view, uint32_t c, const Mat4& m) {
            CullViewGpu& v = reinterpret_cast<CullViewGpu*>(cullViews_.data())[view];
            copyMatrix(reversedDepth(m), v.occluder);
            v.params[2] = kShadowPyramid;
            v.screen[0] = v.screen[1] = pyramid.size;
            v.screen[2] = static_cast<float>(pyramid.mips);
            v.place[0] = static_cast<float>(pyramid.place[c][0]);
            v.place[1] = static_cast<float>(pyramid.place[c][1]);
            v.place[2] = 1e-5f;  // (the depth is linear: millimeters, for the rounding of the vertex shader's own transform)
            v.links[0] = v.links[2] = 1 + c;
            v.links[3] = static_cast<uint32_t>(view);
        };
        for (ShadowDraw& d : shadowDraws_) {
            if (d.layer < 0 || d.cullView < 0) continue;
            const uint32_t c = static_cast<uint32_t>(d.layer);
            if (pyramid.valid[c]) occluder(static_cast<size_t>(d.cullView), c, pyramid.viewProj[c]);
            d.lateView = static_cast<int>(viewCount++);
            addView(cascades[c].frustum, nullptr, true).params[3] = 1;
            occluder(static_cast<size_t>(d.lateView), c, cascades[c].viewProj);
        }
    }
    cullViewCount_ = viewCount;
    for (ShadowDraw& d : shadowDraws_) {
        if (d.layer >= 0 || d.cullView < 0) continue;
        d.cullView = static_cast<int>(viewCount++);
        const ShadowView& tile = shadowPlanner_->views()[d.view];
        addView(tile.frustum, &tile, true);
    }
    // The tiles the pyramid of the atlas knows from before: the same test and the same two steps as the cascades'. Their late
    // views follow the tiles' and write into the same places of a chunk, once the first draws are done with them.
    uint32_t late = 0;
    for (ShadowDraw& d : shadowDraws_) {
        if (build_.lateTiles == 0) break;
        if (d.layer >= 0 || d.cullView < 0) continue;
        const ShadowView& tile = shadowPlanner_->views()[d.view];
        if (!tile.hasPyramid || late >= build_.lateTiles) continue;
        auto occluder = [&](CullViewGpu& v, const Mat4& m) {
            copyMatrix(reversedDepth(m), v.occluder);
            v.params[2] = kShadowPyramid;
            v.screen[0] = v.screen[1] = static_cast<float>(tile.size) * 0.5f;
            v.screen[2] = static_cast<float>(ScreenEffects::atlasTileMips(tile.size));
            v.place[0] = static_cast<float>(tile.x) * 0.5f;
            v.place[1] = static_cast<float>(tile.y) * 0.5f;
            // Against the rounding of the vertex shader's own transform. Near the light a hair of distance is a lot of depth, so it
            // is a distance: a few units in the last place of the coordinates. The rest is for the depth itself.
            const Vec3 p = tile.position;
            v.place[2] = 1e-5f;
            v.place[3] = 1e-5f + 2e-6f * (std::max({std::fabs(p.x), std::fabs(p.y), std::fabs(p.z)}) + tile.reach.radius);
            v.links[0] = late;
            v.links[2] = kTileCount;
            v.links[3] = late % build_.tilesPerChunk;
        };
        occluder(reinterpret_cast<CullViewGpu*>(cullViews_.data())[d.cullView], tile.pyramidViewProj);
        d.lateView = static_cast<int>(viewCount++);
        CullViewGpu& v = addView(tile.frustum, &tile, true);
        v.params[3] = 1;
        occluder(v, tile.viewProj);
        ++late;
    }
    build_.lateTiles = late;
    (void)view;
}

void SceneRenderer::dropOcclusionTest(size_t begin, size_t end) {
    auto* views = reinterpret_cast<CullViewGpu*>(cullViews_.data());
    for (size_t v = begin; v < end && v < cullViewBounds_.size(); ++v) views[v].params[2] = 0;
}

size_t SceneRenderer::gpuDrivenUploadBytes() const {
    const ClusteredLights& cl = *clusters_;
    size_t bytes = 0;
    if (build_.gpuLights) bytes += alignUp(std::max<size_t>(cl.gpuBounds().size(), 1) * sizeof(GpuLightBounds), alignment_);
    if (build_.gpuCulling)
        bytes += alignUp(cullItems_.size(), alignment_) + alignUp(cullBatches_.size() * kArgsStride, alignment_) + alignUp(batchBuckets_.size() * 4, alignment_);
    if (build_.gpuCulling || !extensionCulls_.empty()) bytes += alignUp(cullViews_.size(), alignment_);
    for (const ExtensionCull& e : extensionCulls_)
        bytes += alignUp(e.items.size(), alignment_) + alignUp(e.instances.size(), alignment_) + alignUp(e.args.size() * 4, alignment_);
    return bytes;
}

rhi::ResourceSet SceneRenderer::allocateDrivenSet(uint32_t frameIndex, rhi::ResourceSetLayout layout, uint32_t storageBuffers) {
    FrameRing& ring = rings_[frameIndex];
    (void)storageBuffers;
    for (;;) {
        bool fresh = false;
        if (ring.drivenPool == ring.drivenPools.size()) {
            const rhi::PoolSize sizes[2] = {{rhi::ResourceType::StorageBuffer, kSetsPerPool * 7}, {rhi::ResourceType::SampledTexture, kSetsPerPool * 2}};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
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
                             size_t{ClusteredLights::kClusters} * build_.lightsPerCluster * 4),
        };
        ctx_->updateSet(build_.lightSet, writes);
        at += alignUp(bytes, alignment_);
    }
    if (!build_.gpuCulling && extensionCulls_.empty()) return true;
    const size_t viewBytes = cullViews_.size(), oViews = at;
    std::memcpy(data + oViews, cullViews_.data(), viewBytes);
    at += alignUp(viewBytes, alignment_);
    // (without first instances in indirect draws they start at instance 0 of what the draws bind)
    const bool firstInstances = ctx_->caps().indirectFirstInstance;
    struct Inputs {
        uint64_t items, itemBytes, instances, instanceBytes;
        size_t count, stride, batches;
    };
    struct Outputs {
        rhi::Buffer buffer;
        uint64_t args, instances, aside, asideBytes, compact, counts, visible, places;
        size_t views;
    };
    auto cullSet = [&](const Inputs& in, const Outputs& o, rhi::TextureView pyramid, rhi::TextureView shadowPyramid) {
        const rhi::ResourceSet set = allocateDrivenSet(frameIndex, cullLayout_, 7);
        if (!set) return set;
        const rhi::ResourceWrite writes[9] = {
            rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, ringBuffer, in.items, in.itemBytes),
            rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, ringBuffer, base + oViews, viewBytes),
            rhi::bufferWrite(2, rhi::ResourceType::StorageBuffer, ringBuffer, in.instances, in.instanceBytes),
            rhi::bufferWrite(3, rhi::ResourceType::StorageBuffer, o.buffer, o.args, o.views * in.batches * kArgsStride),
            rhi::bufferWrite(4, rhi::ResourceType::StorageBuffer, o.buffer, o.instances, o.views * in.count * in.stride),
            rhi::bufferWrite(5, rhi::ResourceType::StorageBuffer, o.buffer, o.aside, o.asideBytes),
            rhi::textureWrite(6, rhi::ResourceType::SampledTexture, pyramid),
            rhi::bufferWrite(7, rhi::ResourceType::StorageBuffer, o.buffer, o.visible, o.views * bitFieldBytes(in.count)),
            rhi::textureWrite(8, rhi::ResourceType::SampledTexture, shadowPyramid),
        };
        ctx_->updateSet(set, writes);
        return set;
    };
    // (the first test only looks at a pyramid an earlier frame filled; anything stands in for one otherwise)
    const rhi::TextureView none = shadowMaps_.dummy.view;
    const rhi::TextureView pyramid = build_.occlusion ? effects_->occlusionPyramid(current_).view : none;
    if (build_.gpuCulling) {
        const size_t itemBytes = cullItems_.size(), batches = cullBatches_.size();
        const size_t argBytes = batches * kArgsStride, bucketBytes = batchBuckets_.size() * 4;
        const size_t oItems = at, oArgs = oItems + alignUp(itemBytes, alignment_), oBuckets = oArgs + alignUp(argBytes, alignment_);
        std::memcpy(data + oItems, cullItems_.data(), itemBytes);
        std::memcpy(data + oBuckets, batchBuckets_.data(), bucketBytes);
        // every view's draws start as these, with no instances: csCull counts them
        auto* args = reinterpret_cast<uint32_t*>(data + oArgs);
        for (const CullBatch& b : cullBatches_) {
            args[0] = b.indexCount;
            args[1] = 0;
            args[2] = b.firstIndex;
            args[3] = b.firstVertex;
            args[4] = firstInstances ? b.first : 0;
            args += 5;
        }
        build_.cullInputOffset = base + oArgs;
        const size_t opaque = build_.opaqueCount;
        const Inputs in{base + oItems, itemBytes, build_.instanceOffset, opaque * sizeof(SceneInstance), opaque, sizeof(SceneInstance), batches};
        auto compactSet = [&](const Outputs& o) {
            const rhi::ResourceSet set = allocateDrivenSet(frameIndex, compactLayout_, 5);
            if (!set) return set;
            const rhi::ResourceWrite writes[5] = {
                rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, ringBuffer, base + oBuckets, bucketBytes),
                rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, o.buffer, o.args, o.views * argBytes),
                rhi::bufferWrite(2, rhi::ResourceType::StorageBuffer, o.buffer, o.compact, o.views * argBytes),
                rhi::bufferWrite(3, rhi::ResourceType::StorageBuffer, o.buffer, o.counts, o.views * batches * 4),
                rhi::bufferWrite(4, rhi::ResourceType::StorageBuffer, o.buffer, o.places, o.views * bitFieldBytes(batches)),
            };
            ctx_->updateSet(set, writes);
            return set;
        };
        const Outputs views{build_.drivenBuffer, build_.argsOffset,    build_.culledOffset, build_.asideOffset, asideBytes(build_.asideParts, opaque),
                            build_.compactOffset, build_.countsOffset, build_.visibleOffset, build_.placesOffset, cullViewCount_};
        const rhi::TextureView shadowPyramid = build_.casterOcclusion ? effects_->shadowPyramid().view : none;
        if (!(build_.cullSet = cullSet(in, views, build_.lastPyramid ? pyramid : none, build_.lastShadowPyramid ? shadowPyramid : none))) return false;
        if (build_.occlusion && !(build_.cullLateSet = cullSet(in, views, pyramid, none))) return false;
        if (build_.casterOcclusion && !(build_.cullLateShadowSet = cullSet(in, views, none, shadowPyramid))) return false;
        if (build_.compactDraws && !(build_.compactSet = compactSet(views))) return false;
        if (build_.tiles > 0) {
            const Outputs tiles{build_.tileBuffer, build_.tileArgsOffset,    build_.tileInstancesOffset, build_.tileAsideOffset, build_.lateTiles > 0 ? asideBytes(build_.lateTiles, opaque) : 16,
                                build_.tileCompactOffset, build_.tileCountsOffset, build_.tileVisibleOffset, build_.tilePlacesOffset, build_.tilesPerChunk};
            const rhi::TextureView atlasPyramid = build_.lateTiles > 0 ? effects_->atlasPyramid().view : none;
            if (!(build_.tileCullSet = cullSet(in, tiles, none, atlasPyramid))) return false;
            if (build_.compactDraws && !(build_.tileCompactSet = compactSet(tiles))) return false;
        }
        at = oBuckets + alignUp(bucketBytes, alignment_);
    }
    for (ExtensionCull& e : extensionCulls_) {
        const size_t argBytes = e.args.size() * 4;
        const size_t oItems = at, oInstances = oItems + alignUp(e.items.size(), alignment_), oArgs = oInstances + alignUp(e.instances.size(), alignment_);
        std::memcpy(data + oItems, e.items.data(), e.items.size());
        std::memcpy(data + oInstances, e.instances.data(), e.instances.size());
        if (!firstInstances)
            for (size_t b = 0; b < e.batches; ++b) e.args[b * 5 + 4] = 0;
        std::memcpy(data + oArgs, e.args.data(), argBytes);
        e.inputArgs = base + oArgs;
        const Inputs in{base + oItems, e.items.size(), base + oInstances, e.instances.size(), e.parts, e.stride, e.batches};
        const Outputs out{e.buffer, e.argsOffset, e.instancesOffset, e.asideOffset, asideBytes(1, e.parts), 0, 0, e.visibleOffset, 0, 2};
        if (!(e.set = cullSet(in, out, build_.lastPyramid ? pyramid : none, none)) || !(e.lateSet = cullSet(in, out, pyramid, none))) return false;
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

// The marked instances of the views [firstView, firstView + views) of the set, after csCull or csCullLate.
void SceneRenderer::emitInstances(rhi::CommandList& cmd, rhi::ResourceSet set, uint32_t firstView, uint32_t views, size_t items, uint32_t stride) {
    waitForInputs(cmd);
    cmd.bindPipeline(rhi::BindPoint::Compute, cullEmitPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(items), views, stride / 16, firstView};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(items), views, 1);
}

// (after emitInstances(): the draws' instance counts are there, and nothing here depends on the instances)
void SceneRenderer::compactDraws(rhi::CommandList& cmd, rhi::ResourceSet set, uint32_t firstView, uint32_t views, uint32_t cameraViews) {
    cmd.bindPipeline(rhi::BindPoint::Compute, compactMarkPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, compactPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(cullBatches_.size()), views, cameraViews, firstView};
    cmd.pushConstants(compactPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(cullBatches_.size()), views, 1);
    waitForInputs(cmd);
    cmd.bindPipeline(rhi::BindPoint::Compute, compactPipeline_);
    cmd.dispatch(groups64(cullBatches_.size()), views, 1);
}

void SceneRenderer::recordCulling(rhi::CommandList& cmd) {
    if (!build_.gpuCulling || !build_.cullSet || cullBatches_.empty()) return;
    const uint64_t batches = cullBatches_.size(), argBytes = batches * kArgsStride;
    std::vector<rhi::BufferCopy> copies(cullViewCount_);
    for (uint32_t v = 0; v < cullViewCount_; ++v) copies[v] = {build_.cullInputOffset, build_.argsOffset + v * argBytes, argBytes};
    cmd.copyBuffer(build_.ringBuffer, build_.drivenBuffer, copies);
    if (build_.occlusion || build_.casterOcclusion) cmd.fillBuffer(build_.drivenBuffer, build_.asideOffset, asideBytes(build_.asideParts, build_.opaqueCount), 0);
    cmd.fillBuffer(build_.drivenBuffer, build_.visibleOffset, cullViewCount_ * bitFieldBytes(build_.opaqueCount), 0);
    if (build_.compactDraws) {
        cmd.fillBuffer(build_.drivenBuffer, build_.countsOffset, cullViewCount_ * batches * 4, 0);
        cmd.fillBuffer(build_.drivenBuffer, build_.placesOffset, cullViewCount_ * bitFieldBytes(batches), 0);
    }
    waitForInputs(cmd);
    const uint32_t views = build_.lateCascades();  // (the cascades' late views get theirs later)
    cmd.bindPipeline(rhi::BindPoint::Compute, cullPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.cullSet, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(build_.opaqueCount), views, static_cast<uint32_t>(batches), 0};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(build_.opaqueCount), views, 1);
    emitInstances(cmd, build_.cullSet, 0, views, build_.opaqueCount, sizeof(SceneInstance));
    if (build_.compactDraws) compactDraws(cmd, build_.compactSet, 0, views, build_.cameraViews);
    readyForDraws(cmd);
}

void SceneRenderer::recordLateCulling(rhi::CommandList& cmd) {
    if (!build_.gpuCulling || !build_.cullLateSet || cullBatches_.empty()) return;
    waitForDraws(cmd);
    if (build_.compactDraws) {
        cmd.fillBuffer(build_.drivenBuffer, build_.countsOffset, uint64_t{build_.cameraViews} * cullBatches_.size() * 4, 0);
        cmd.fillBuffer(build_.drivenBuffer, build_.placesOffset, build_.cameraViews * bitFieldBytes(cullBatches_.size()), 0);
        waitForInputs(cmd);
    }
    cmd.bindPipeline(rhi::BindPoint::Compute, cullLatePipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.cullLateSet, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(build_.opaqueCount), 1, static_cast<uint32_t>(cullBatches_.size()), 1};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(build_.opaqueCount), 1, 1);
    // (the camera's view again as a whole: in order)
    emitInstances(cmd, build_.cullLateSet, 0, build_.cameraViews, build_.opaqueCount, sizeof(SceneInstance));
    if (build_.compactDraws) compactDraws(cmd, build_.compactSet, 0, build_.cameraViews, build_.cameraViews);
    readyForDraws(cmd);
    readBackHidden(cmd, build_.drivenBuffer, std::span<const uint64_t>(&build_.asideOffset, 1), 0);
}

void SceneRenderer::recordLateShadowCulling(rhi::CommandList& cmd) {
    if (!build_.gpuCulling || !build_.cullLateShadowSet || cullBatches_.empty() || build_.cascadeViews == 0) return;
    waitForDraws(cmd);
    const uint32_t first = build_.lateCascades(), views = build_.cascadeViews;
    cmd.bindPipeline(rhi::BindPoint::Compute, cullLatePipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.cullLateShadowSet, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(build_.opaqueCount), views, static_cast<uint32_t>(cullBatches_.size()), first};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(build_.opaqueCount), views, 1);
    emitInstances(cmd, build_.cullLateShadowSet, first, views, build_.opaqueCount, sizeof(SceneInstance));
    if (build_.compactDraws) compactDraws(cmd, build_.compactSet, first, views, build_.cameraViews);
    readyForDraws(cmd);
    uint64_t counts[ShadowPlanner::kMaxCascades];
    for (uint32_t c = 0; c < ShadowPlanner::kMaxCascades; ++c) counts[c] = build_.asideOffset + (uint64_t{c} + 1) * 4;
    readBackHidden(cmd, build_.drivenBuffer, counts, Target::HiddenCount::kCascades);
}

void SceneRenderer::readBackHidden(rhi::CommandList& cmd, rhi::Buffer from, std::span<const uint64_t> offsets, uint32_t slot) {
    using HiddenCount = Target::HiddenCount;
    HiddenCount& hidden = targets_[current_].hidden[build_.frameIndex];
    if (slot + offsets.size() > HiddenCount::kSlots) return;
    if (!hidden.buffer) {
        hidden.buffer = ctx_->createBuffer({HiddenCount::kSlots * 4, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Occluded Items Readback"});
        if (!hidden.buffer) return;
        hidden.mapped = ctx_->mapped(hidden.buffer);
    }
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::AllTransfer, rhi::access::TransferRead});
    std::vector<rhi::BufferCopy> copies;
    for (size_t i = 0; i < offsets.size(); ++i) copies.push_back({offsets[i], (slot + i) * 4, 4});
    cmd.copyBuffer(from, hidden.buffer, copies);
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllTransfer, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
    if (hidden.frame != ctx_->frameNumber()) hidden.written = 0;
    hidden.frame = ctx_->frameNumber();
    hidden.written |= ((1u << offsets.size()) - 1) << slot;
}

// ---- parts of renderer extensions (RendererExtension.h)

uint32_t SceneRenderer::ExtensionCuller::add(std::span<const Batch> batches, std::span<const Part> parts, const void* instances, uint32_t stride) {
    SceneRenderer& r = renderer;
    r.targets_[r.current_].extensionParts += static_cast<uint32_t>(parts.size());  // (whether the next frame culls them)
    if (!r.build_.occlusion || parts.empty() || batches.empty() || stride == 0 || stride % 16 != 0) return kNone;
    const size_t align = std::max<size_t>(r.alignment_, 16);
    ExtensionCull e;
    e.parts = static_cast<uint32_t>(parts.size());
    e.batches = static_cast<uint32_t>(batches.size());
    e.stride = stride;
    size_t bytes = 0;
    auto region = [&](uint64_t& offset, size_t size) {
        offset = bytes;
        bytes = alignUp(bytes + size, align);
    };
    region(e.argsOffset, size_t{2} * e.batches * kArgsStride);
    region(e.instancesOffset, size_t{2} * e.parts * stride);
    region(e.visibleOffset, 2 * bitFieldBytes(e.parts));
    region(e.asideOffset, asideBytes(1, e.parts));
    size_t start = 0;
    if (size_t{2} * e.parts * stride > r.ctx_->caps().maxStorageBufferRange || !r.reserveDriven(r.build_.frameIndex, bytes, e.buffer, start)) return kNone;
    for (uint64_t* offset : {&e.argsOffset, &e.instancesOffset, &e.visibleOffset, &e.asideOffset}) *offset += start;
    e.items.resize(parts.size() * sizeof(CullItemGpu));
    auto* items = reinterpret_cast<CullItemGpu*>(e.items.data());
    for (size_t i = 0; i < parts.size(); ++i) {
        const Vec3 center = (parts[i].boundsMin + parts[i].boundsMax) * 0.5f, half = (parts[i].boundsMax - parts[i].boundsMin) * 0.5f;
        CullItemGpu& c = items[i];
        c = CullItemGpu{};
        c.sphere[0] = center.x;
        c.sphere[1] = center.y;
        c.sphere[2] = center.z;
        c.sphere[3] = std::sqrt(lengthSq(half));
        c.extent[0] = half.x;
        c.extent[1] = half.y;
        c.extent[2] = half.z;
        c.batch = parts[i].batch;
        c.first = batches[parts[i].batch].first;
    }
    const auto* bytesOf = static_cast<const uint8_t*>(instances);
    e.instances.assign(bytesOf, bytesOf + parts.size() * stride);
    for (const Batch& b : batches) {
        e.firsts.push_back(b.first);
        e.args.insert(e.args.end(), {b.indexCount, 0u, b.firstIndex, static_cast<uint32_t>(b.vertexOffset), b.first});
    }
    r.extensionCulls_.push_back(std::move(e));
    return static_cast<uint32_t>(r.extensionCulls_.size() - 1);
}

void SceneRenderer::ExtensionCuller::draw(rhi::CommandList& cmd, uint32_t added, uint32_t batch, bool disoccluded) const {
    if (added >= renderer.extensionCulls_.size()) return;
    const ExtensionCull& e = renderer.extensionCulls_[added];
    if (!e.lateSet || batch >= e.batches) return;
    const uint64_t view = disoccluded ? 1 : 0;
    uint64_t instances = e.instancesOffset + view * e.parts * e.stride;
    if (!renderer.ctx_->caps().indirectFirstInstance) instances += uint64_t{e.firsts[batch]} * e.stride;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&e.buffer, 1), std::span<const uint64_t>(&instances, 1));
    const uint64_t args = e.argsOffset + (view * e.batches + batch) * kArgsStride;
    // A batch without instances is no draw: its instance count is the count of draws, at most one. (Also around a bug of
    // Mesa's lavapipe up to 25.2 at least: a draw without a count takes that of the last draw that had one.)
    if (renderer.ctx_->caps().drawIndirectCount) cmd.drawIndexedIndirectCount(e.buffer, args, e.buffer, args + 4, 1, kArgsStride);
    else cmd.drawIndexedIndirect(e.buffer, args, 1, kArgsStride);
}

void SceneRenderer::recordExtensionCulling(rhi::CommandList& cmd, bool late) {
    for (size_t i = 0; i < extensionCulls_.size(); ++i) {
        const ExtensionCull& e = extensionCulls_[i];
        if (!e.lateSet) continue;
        if (late) {
            waitForDraws(cmd);
        } else {
            const uint64_t argBytes = uint64_t{e.batches} * kArgsStride;
            const rhi::BufferCopy copies[2] = {{e.inputArgs, e.argsOffset, argBytes}, {e.inputArgs, e.argsOffset + argBytes, argBytes}};
            cmd.copyBuffer(build_.ringBuffer, e.buffer, copies);
            cmd.fillBuffer(e.buffer, e.asideOffset, asideBytes(1, e.parts), 0);
            cmd.fillBuffer(e.buffer, e.visibleOffset, 2 * bitFieldBytes(e.parts), 0);
            waitForInputs(cmd);
        }
        const rhi::ResourceSet set = late ? e.lateSet : e.set;
        cmd.bindPipeline(rhi::BindPoint::Compute, late ? cullLatePipeline_ : cullPipeline_);
        cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
        const uint32_t push[4] = {e.parts, 1, e.batches, late ? 1u : 0u};
        cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
        cmd.dispatch(groups64(e.parts), 1, 1);
        emitInstances(cmd, set, 0, late ? 2 : 1, e.parts, e.stride);
        readyForDraws(cmd);
        if (late) readBackHidden(cmd, e.buffer, std::span<const uint64_t>(&e.asideOffset, 1), Target::HiddenCount::kParts + static_cast<uint32_t>(i));
    }
}

void SceneRenderer::recordTileCulling(rhi::CommandList& cmd, uint32_t first, uint32_t count, bool late) {
    if (!build_.tileCullSet || cullBatches_.empty() || count == 0) return;
    const uint64_t batches = cullBatches_.size(), argBytes = batches * kArgsStride;
    if (first > 0 || late) waitForDraws(cmd);  // the tiles before used the same memory
    std::vector<rhi::BufferCopy> copies(count);
    for (uint32_t t = 0; t < count; ++t) copies[t] = {build_.cullInputOffset, build_.tileArgsOffset + t * argBytes, argBytes};
    cmd.copyBuffer(build_.ringBuffer, build_.tileBuffer, copies);
    if (first == 0 && !late && build_.lateTiles > 0) cmd.fillBuffer(build_.tileBuffer, build_.tileAsideOffset, asideBytes(build_.lateTiles, build_.opaqueCount), 0);
    cmd.fillBuffer(build_.tileBuffer, build_.tileVisibleOffset, count * bitFieldBytes(build_.opaqueCount), 0);
    if (build_.compactDraws) {
        cmd.fillBuffer(build_.tileBuffer, build_.tileCountsOffset, count * batches * 4, 0);
        cmd.fillBuffer(build_.tileBuffer, build_.tilePlacesOffset, count * bitFieldBytes(batches), 0);
    }
    waitForInputs(cmd);
    cmd.bindPipeline(rhi::BindPoint::Compute, late ? cullLatePipeline_ : cullPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, cullPipelineLayout_, 0, std::span<const rhi::ResourceSet>(&build_.tileCullSet, 1));
    const uint32_t push[4] = {static_cast<uint32_t>(build_.opaqueCount), count, static_cast<uint32_t>(batches), cullViewCount_ + (late ? build_.tiles : 0) + first};
    cmd.pushConstants(cullPipelineLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
    cmd.dispatch(groups64(build_.opaqueCount), count, 1);
    emitInstances(cmd, build_.tileCullSet, 0, count, build_.opaqueCount, sizeof(SceneInstance));
    if (build_.compactDraws) compactDraws(cmd, build_.tileCompactSet, 0, count, 0);
    readyForDraws(cmd);
}

void SceneRenderer::drawCulled(rhi::CommandList& cmd, uint32_t view, CulledPass pass, size_t begin, size_t end, std::span<const rhi::Format> colorFormats,
                               rhi::Format depthFormat, uint32_t samples, rhi::ResourceSet set0, size_t frameOffset) {
    if (view >= cullViewBounds_.size() || cullBatches_.empty()) return;
    // where the view's results are: in the frame's region, or an atlas tile's in the chunk being drawn
    const bool tile = view >= cullViewCount_;
    const uint64_t slot = tile ? (view - cullViewCount_) % build_.tiles % build_.tilesPerChunk : view;
    const rhi::Buffer buffer = tile ? build_.tileBuffer : build_.drivenBuffer;
    const uint64_t batches = cullBatches_.size();
    const uint64_t instances = (tile ? build_.tileInstancesOffset : build_.culledOffset) + slot * build_.opaqueCount * sizeof(SceneInstance);
    const uint64_t draws = (build_.compactDraws ? (tile ? build_.tileCompactOffset : build_.compactOffset) : (tile ? build_.tileArgsOffset : build_.argsOffset)) +
                           slot * batches * kArgsStride;
    const bool firstInstances = ctx_->caps().indirectFirstInstance;
    const uint64_t counts = (tile ? build_.tileCountsOffset : build_.countsOffset) + slot * batches * 4;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&buffer, 1), std::span<const uint64_t>(&instances, 1));
    const bool shadow = pass == CulledPass::Shadow;
    const CullViewBounds& bounds = cullViewBounds_[view];
    Frustum frustum;
    std::memcpy(frustum.planes, bounds.planes, sizeof(frustum.planes));
    auto sees = [&](const CullBucket& b) {  // (a call that would draw nothing is not worth recording)
        if (b.unbounded) return true;
        if (!frustum.intersectsBox(b.boundsMin, b.boundsMax, bounds.shadow)) return false;
        if (bounds.reachRadius < 0.0f) return true;
        const Vec3 c = bounds.reachCenter;
        const Vec3 d{c.x - std::clamp(c.x, b.boundsMin.x, b.boundsMax.x), c.y - std::clamp(c.y, b.boundsMin.y, b.boundsMax.y),
                     c.z - std::clamp(c.z, b.boundsMin.z, b.boundsMax.z)};
        return dot(d, d) <= bounds.reachRadius * bounds.reachRadius;
    };
    BoundMaterial bound;
    BoundMesh boundMesh;
    const rhi::Format colorFormat = colorFormats.empty() ? rhi::Format::Undefined : colorFormats[0];
    const std::vector<CullBucket>& buckets = shadow ? shadowBuckets_ : cameraBuckets_;
    for (size_t k = 0; k < buckets.size(); ++k) {
        const CullBucket& bucket = buckets[k];
        const CullBatch& batch = cullBatches_[bucket.batch];
        if (!shadow && (batch.first < begin || batch.first >= end)) continue;
        if (!sees(bucket)) continue;
        const MaterialHandle mat = batch.material;
        const GpuMaterial& material = materials_[mat];
        rhi::Pipeline pipeline = {};
        if (material.textures) {
            switch (pass) {
                case CulledPass::Camera: pipeline = pipelineFor(mat, colorFormat, depthFormat, -1, -1, -1, samples); break;
                case CulledPass::GBuffer:
                    pipeline = leanGBufferFor(material.shader, gbufferPipelineFor(material.shader, colorFormats, samples, backgroundFor(mat)), colorFormats, samples);
                    break;
                case CulledPass::Prepass: pipeline = prepassPipelineFor(material.shader, samples, backgroundFor(mat)); break;
                case CulledPass::Depth: pipeline = depthPipelineFor(material.shader, samples, backgroundFor(mat)); break;
                case CulledPass::SurfaceLights: pipeline = surfaceLightPipelineFor(material.shader, samples, backgroundFor(mat)); break;
                case CulledPass::Shadow: pipeline = shadowPipelineFor(material.shader, backgroundFor(mat)); break;
            }
        }
        if (!pipeline || (skipsMissing(mat) && !rhi::pipelineReady(pipeline))) continue;
        bindMaterial(cmd, pipeline, mat, set0, frameOffset, bound);
        bindMesh(cmd, batch.first, meshes_[batch.mesh], mat, boundMesh);
        if (cmd.capturing()) {
            std::vector<uint32_t> items;
            for (size_t b = 0; b < cullBatches_.size(); ++b)
                if (batchBuckets_[b * kBucketWords + (shadow ? 2 : 0)] == k)
                    for (uint32_t i = 0; i < cullBatches_[b].count; ++i) items.push_back(cullBatches_[b].first + i);
            tagDraw(cmd, batch.mesh, mat, 0, items.size(), items.data(), bucket.meshes);
        }
        uint32_t calls = ctx_->caps().multiDrawIndirect ? 1 : bucket.records;
        if (build_.compactDraws)
            cmd.drawIndexedIndirectCount(buffer, draws + uint64_t{bucket.first} * kArgsStride, buffer, counts + k * 4, bucket.records, kArgsStride);
        else if (!firstInstances) {
            // a call per batch, with its instances bound where they start (WebGPU, which has no multi-draw either)
            calls = 0;
            for (uint32_t b = bucket.first; b < bucket.first + bucket.records; ++b) {
                if (shadow && !cullBatches_[b].casters) continue;
                ++calls;
                const uint64_t own = instances + uint64_t{cullBatches_[b].first} * sizeof(SceneInstance);
                cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&buffer, 1), std::span<const uint64_t>(&own, 1));
                cmd.drawIndexedIndirect(buffer, draws + uint64_t{b} * kArgsStride, 1, kArgsStride);
            }
        } else cmd.drawIndexedIndirect(buffer, draws + uint64_t{bucket.first} * kArgsStride, bucket.records, kArgsStride);
        // (what was submitted: how many instances the GPU kept is known only on the GPU)
        if (shadow) {
            stats_.shadowDrawCalls += calls;
            if (tile || view < build_.lateCascades()) stats_.shadowTriangles += bucket.triangles;
        } else if (pass == CulledPass::Camera || pass == CulledPass::GBuffer) {
            stats_.drawCalls += calls;
            if (view == 0) {  // (the late view's are among them)
                stats_.instances += bucket.instances;
                stats_.triangles += bucket.triangles;
            }
        }
    }
}

}  // namespace me::render
