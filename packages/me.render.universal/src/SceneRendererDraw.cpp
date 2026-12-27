#include <numeric>

#include "SceneRendererInternal.h"

namespace me::render {

// ================================================================================== visual effects

// The extension that plays SceneLighting::effects answers (package me.vfx: its particles are simulated and drawn
// by its renderer extension).

EffectPlayer* SceneRenderer::effectPlayer() {
    if (!ctx_) return nullptr;
    syncExtensions();
    for (ExtensionSlot& s : extensions_)
        if (EffectPlayer* player = s.extension->effects()) return player;
    return nullptr;
}

SceneRenderer::EffectStats SceneRenderer::effectStats() const {
    EffectStats stats;
    for (const ExtensionSlot& s : extensions_)
        if (const EffectPlayer* player = s.extension->effects()) {
            player->stats(stats);
            break;
        }
    return stats;
}

std::string SceneRenderer::effectError(uint64_t assetId) const {
    for (const ExtensionSlot& s : extensions_)
        if (const EffectPlayer* player = s.extension->effects()) return player->error(assetId);
    if (extensionsVersion_ == 0) return {};  // nothing was drawn yet: the extensions are made by the first render()
    return "visual effects are unavailable (package me.vfx is not loaded, or this device cannot run them)";
}

// ================================================================================== motion vectors

bool SceneRenderer::createMotionPipeline(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    std::string error;
    const std::vector<uint32_t> vsCode = readSpirv(shaderDirectory + "/motion.vsMotion" + rhi::shaderFileSuffix(device.caps()), &error);
    const std::vector<uint32_t> psCode = readSpirv(shaderDirectory + "/motion.psMotion" + rhi::shaderFileSuffix(device.caps()), &error);
    rhi::ShaderModule vs = createModule(device, vsCode, "motion.vsObjectMotion"), ps = createModule(device, psCode, "motion.psObjectMotion");
    if (!vs || !ps) {
        if (vs) device.destroyShader(vs);
        if (ps) device.destroyShader(ps);
        return false;
    }
    static const rhi::VertexBufferLayout bindings[4] = {
        {0, sizeof(MeshVertex), rhi::VertexRate::Vertex},
        {1, sizeof(SceneInstance), rhi::VertexRate::Instance},
        {3, sizeof(SceneInstance), rhi::VertexRate::Instance},  // last frame's transform
        {4, sizeof(MeshVertex), rhi::VertexRate::Vertex},       // last frame's vertices (vsShapeMotion)
    };
    static const rhi::VertexAttribute attributes[8] = {
        {0, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {4, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {5, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {7, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
        {10, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {11, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {13, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
        {14, 4, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
    };
    rhi::GraphicsPipelineDesc p;
    p.vertex = vs;
    p.vertexEntry = "vsMotion";
    p.fragment = ps;
    p.fragmentEntry = "psMotion";
    p.layout = layout_;
    p.vertexBuffers = std::span<const rhi::VertexBufferLayout>(bindings, 3);
    p.vertexAttributes = std::span<const rhi::VertexAttribute>(attributes, 7);
    p.cull = rhi::CullMode::None;
    p.depthTest = true;
    p.depthWrite = false;
    p.depthCompare = compareOp(DepthTest::LessEqual);
    const rhi::Format colorFormat = kHdrFormat;  // the motion vector texture (RGBA16F, xy used)
    rhi::BlendState blend;
    blend.writeMask = 0x3;  // r, g
    p.colorFormats = std::span<const rhi::Format>(&colorFormat, 1);
    p.blend = std::span<const rhi::BlendState>(&blend, 1);
    p.depthFormat = kDepthFormat;
    p.name = "object motion";
    // The depth of a pixel with several samples is that of the nearest one (or of one of them): the surface at the middle of the
    // pixel may lie behind it, by as much as its depth changes within a pixel.
    const auto create = [&](rhi::Pipeline (&pipelines)[2]) {
        for (int resolved = 0; resolved < 2; ++resolved) {
            p.depthBias = resolved == 1;
            p.depthBiasConstant = resolved ? 4.0f : 0.0f;  // (towards the camera: the depth is reversed)
            p.depthBiasSlope = resolved ? 1.0f : 0.0f;
            pipelines[resolved] = device.createGraphicsPipeline(p);
        }
        return pipelines[0] && pipelines[1];
    };
    const bool ok = create(motionPipeline_);
    const std::vector<uint32_t> shapeCode = readSpirv(shaderDirectory + "/motion.vsShapeMotion" + rhi::shaderFileSuffix(device.caps()), &error);
    if (const rhi::ShaderModule shapes = ok && !shapeCode.empty() ? createModule(device, shapeCode, "motion.vsShapeMotion") : rhi::ShaderModule{}) {
        p.vertex = shapes;
        p.vertexEntry = "vsShapeMotion";
        p.vertexBuffers = bindings;
        p.vertexAttributes = attributes;
        p.name = "object motion (blend shapes)";
        create(shapeMotionPipeline_);
        device.destroyShader(shapes);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    return ok;
}

void SceneRenderer::drawObjectMotion(RGContext& c) {
    const size_t resolved = me::msaaSamples(quality_.antiAliasing) > 1 ? 1 : 0;
    const rhi::Pipeline plain = motionPipeline_[resolved], shaped = shapeMotionPipeline_[resolved];
    if (!plain || movingItems_.empty()) return;
    rhi::CommandList& cmd = c.cmd;
    cmd.bindPipeline(rhi::BindPoint::Graphics, plain);
    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), 0};
    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&build_.frameSet, 1), std::span<const uint32_t>(dynamicOffsets, 2));
    BoundMesh boundMesh;
    const rhi::Caps& caps = ctx_->caps();
    uint64_t boundCurrent = UINT64_MAX;
    cmd.bindVertexBuffers(3, std::span<const rhi::Buffer>(&build_.ringBuffer, 1), std::span<const uint64_t>(&prevInstanceOffset_, 1));
    for (size_t r = 0; r < motionDraws_.size();) {
        const MotionDraw& draw = motionDraws_[r];
        // the k-th moving item is instance k of both streams: the current one starts where that lands on its own instance
        const uint64_t current = build_.instanceOffset + uint64_t{movingItems_[draw.first] - draw.first} * sizeof(SceneInstance);
        if (current != boundCurrent) cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&build_.ringBuffer, 1), std::span<const uint64_t>(&current, 1));
        boundCurrent = current;
        if (draw.shape >= 0) {  // two streams of vertices, each bound where it starts
            const MovingShape& shape = movingShapes_[static_cast<size_t>(draw.shape)];
            cmd.bindPipeline(rhi::BindPoint::Graphics, shaped);
            cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&shape.current, 1), std::span<const uint64_t>(&shape.currentOffset, 1));
            cmd.bindVertexBuffers(4, std::span<const rhi::Buffer>(&shape.previous, 1), std::span<const uint64_t>(&shape.previousOffset, 1));
            cmd.bindIndexBuffer(meshIndices(meshes_[draw.mesh]), 0, rhi::IndexType::Uint32);
            cmd.drawIndexed(draw.args[0], draw.args[1], draw.args[2], 0, draw.args[4]);
            cmd.bindPipeline(rhi::BindPoint::Graphics, plain);
            boundMesh = {};
            ++r;
            continue;
        }
        bindMesh(cmd, movingItems_[draw.first], meshes_[draw.mesh], kNoMaterial, boundMesh);
        const uint64_t args = motionArgsOffset_ + r * sizeof(draw.args);
        // (with a count where there is one, like the culled draws before it: lavapipe keeps their count for a call without)
        if (caps.drawIndirectCount) {
            const uint64_t count = motionArgsOffset_ + motionDraws_.size() * sizeof(draw.args) + r * sizeof(uint32_t);
            cmd.drawIndexedIndirectCount(build_.ringBuffer, args, build_.ringBuffer, count, draw.run, sizeof(draw.args));
        } else if (draw.run > 1) {
            cmd.drawIndexedIndirect(build_.ringBuffer, args, draw.run, sizeof(draw.args));
        } else {
            cmd.drawIndexed(draw.args[0], draw.args[1], draw.args[2], static_cast<int32_t>(draw.args[3]), draw.args[4]);
        }
        r += draw.run;
    }
}

void SceneRenderer::planMotionDraws() {
    motionDraws_.clear();
    size_t shape = 0;  // the next of movingShapes_
    for (uint32_t k = 0; k < movingItems_.size();) {
        const uint32_t i = movingItems_[k];
        uint32_t last = k + 1;
        while (shape < movingShapes_.size() && movingShapes_[shape].moving < k) ++shape;
        const bool shaped = shapeMotionPipeline_[0] && shapeMotionPipeline_[1] && shape < movingShapes_.size() && movingShapes_[shape].moving == k;
        const uint32_t nextShaped = shaped ? k : shape < movingShapes_.size() ? movingShapes_[shape].moving : UINT32_MAX;
        while (!skinnedItem(i) && last < nextShaped && last < movingItems_.size() && movingItems_[last] == i + (last - k) && sameDraw(i, movingItems_[last])) ++last;
        const DrawItem& item = sorted_[i];
        MotionDraw draw;
        draw.first = k;
        draw.mesh = item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0;
        const GpuMesh& mesh = meshes_[draw.mesh];
        const IndexRange indices = itemIndices(item);
        draw.buffers = buffersOf(i, draw.mesh, kNoMaterial);
        draw.args[0] = indices.count;
        draw.args[1] = last - k;
        draw.args[2] = mesh.firstIndex + indices.first;
        draw.args[3] = skinnedItem(i) ? skinnedOffset_[i] / static_cast<uint32_t>(sizeof(MeshVertex)) : mesh.firstVertex;
        draw.args[4] = k;
        if (shaped) {
            draw.shape = static_cast<int32_t>(shape);
            draw.buffers = uint64_t{5} << 32 | k;  // (never part of a multi-draw)
        }
        motionDraws_.push_back(draw);
        k = last;
    }
    // draws one after another with the same buffers: one multi-draw
    const rhi::Caps& caps = ctx_->caps();
    if (!caps.multiDrawIndirect || !caps.indirectFirstInstance) return;
    const uint32_t most = caps.drawIndirectCount ? std::max(caps.maxIndirectDraws, 1u) : UINT32_MAX;
    auto distance = [&](const MotionDraw& d) { return movingItems_[d.first] - d.first; };  // between its instances in the two streams
    for (size_t r = 0; r < motionDraws_.size(); r += motionDraws_[r].run) {
        MotionDraw& head = motionDraws_[r];
        while (r + head.run < motionDraws_.size() && head.run < most && motionDraws_[r + head.run].buffers == head.buffers &&
               distance(motionDraws_[r + head.run]) == distance(head))
            ++head.run;
    }
}

uint64_t SceneRenderer::buffersOf(size_t item, MeshHandle drawn, MaterialHandle material) const {
    const GpuMesh& mesh = meshes_[drawn];
    const bool paged = mesh.arenaPage != kNoArenaPage;
    const uint64_t indices = paged ? mesh.arenaPage : drawn;
    if (!skinnedItem(item)) return paged && !mesh.vertices.buffer ? uint64_t{1} << 32 | indices : uint64_t{drawn};
    if (readsBindPose(material)) return uint64_t{4} << 32 | item;  // (its bind pose is bound for it alone)
    return uint64_t{paged ? 2u : 3u} << 32 | indices;              // posed vertices are all in one buffer
}

// ================================================================================== GPU skinning

bool SceneRenderer::createSkinning(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    std::string error;
    const std::vector<uint32_t> code = readSpirv(shaderDirectory + "/skinning.csSkin" + rhi::shaderFileSuffix(device.caps()), &error);
    if (code.empty()) return false;
    rhi::ResourceBinding b[2]{};
    for (uint32_t i = 0; i < 2; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}};
    skinFrameLayout_ = device.createSetLayout(b);
    skinMeshLayout_ = device.createSetLayout(b);
    if (!skinFrameLayout_ || !skinMeshLayout_) return false;
    const rhi::PushConstantRange range{rhi::shader_stage::Compute, 0, 48};
    const rhi::ResourceSetLayout sets[2] = {skinFrameLayout_, skinMeshLayout_};
    skinLayout_ = device.createPipelineLayout({sets, std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!skinLayout_) return false;
    skinMeshPools_ = std::make_shared<std::vector<rhi::ResourceSetPool>>();
    rhi::ShaderModule module = createModule(device, code, "skin.csSkin");
    if (!module) return false;
    skinPipeline_ = device.createComputePipeline({module, "csSkin", skinLayout_, "skinning"});
    device.destroyShader(module);
    const std::vector<uint32_t> shapes = readSpirv(shaderDirectory + "/skinning.csSkinShapes" + rhi::shaderFileSuffix(device.caps()), &error);
    if (const rhi::ShaderModule m = skinPipeline_ && !shapes.empty() ? createModule(device, shapes, "skin.csSkinShapes") : rhi::ShaderModule{}) {
        skinShapesPipeline_ = device.createComputePipeline({m, "csSkinShapes", skinLayout_, "skinning (blend shapes)"});
        device.destroyShader(m);
    }
    if (!skinShapesPipeline_) logWarn("blend shapes are unavailable: models are drawn without them");
    return static_cast<bool>(skinPipeline_);
}

void SceneRenderer::planPosed(uint32_t frameIndex) {
    skinnedOffset_.clear();
    if (!cache_->posed) {
        skinJobs_.clear();
        deformJobs_.clear();
        skinPaletteBytes_ = deformBytes_ = 0;
        return;
    }
    skinnedOffset_.assign(sorted_.size(), kNotSkinned);
    std::vector<std::pair<uint32_t, uint32_t>> deformed, skinned;  // item, its job (the parts of one mesh with several materials share it)
    planDeformed(deformed);
    const size_t skinnedBytes = planSkinning(frameIndex, skinned);
    if (skinJobs_.empty() && deformJobs_.empty()) return;
    // The output lives in a per-frame-slot buffer (render() may run several times per frame: each call appends; a buffer
    // that grows is replaced, earlier calls keep the old one alive).
    FrameRing& ring = rings_[frameIndex];
    const size_t bytes = skinnedBytes + deformBytes_;
    if (!ring.skinned.buffer || ring.skinnedUsed + bytes > ring.skinned.capacity) {
        size_t capacity = std::max<size_t>(ring.skinned.capacity * 2, 4u << 20);
        while (capacity < bytes) capacity *= 2;
        destroyBufferLater(ring.skinned);
        if (!createBuffer(ring.skinned, "Skinned vertices", capacity,
                          rhi::buffer_usage::Vertex | rhi::buffer_usage::Storage | rhi::buffer_usage::DeviceAddress | rhi::buffer_usage::TransferDst |
                              (ctx_->caps().rayQuery ? rhi::buffer_usage::AccelerationStructureInput : 0u), false)) {
            logError("skinning buffer allocation failed ({} bytes)", capacity);
            ring.skinned = Buffer{};
            skinJobs_.clear();
            deformJobs_.clear();
            skinPaletteBytes_ = deformBytes_ = 0;
            return;
        }
        ring.skinnedUsed = 0;
    }
    const size_t start = ring.skinnedUsed;
    ring.skinnedUsed += bytes;
    // the pass sees its part of the buffer: a device can have a limit on what a shader binds (128 MB)
    skinOutOffset_ = start / alignment_ * alignment_;
    skinOutBytes_ = start + skinnedBytes - skinOutOffset_;
    for (SkinJob& job : skinJobs_) {
        job.outByte += static_cast<uint32_t>(start);
        ++stats_.skinnedMeshes;
        stats_.skinnedVertices += meshes_[job.mesh].vertexCount;
        stats_.shapedMeshes += job.shapeRows > 0;
        stats_.activeShapes += job.shapeRows > 0 ? sorted_[job.item].shapeCount : 0;
    }
    for (const auto& [item, job] : skinned) skinnedOffset_[item] = skinJobs_[job].outByte;
    for (DeformJob& job : deformJobs_) job.outByte = static_cast<uint32_t>(start + skinnedBytes) + job.uploadByte;
    for (const auto& [item, job] : deformed) skinnedOffset_[item] = deformJobs_[job].outByte;
}

// Meshes that come with their vertices (DrawItem::vertices).
void SceneRenderer::planDeformed(std::vector<std::pair<uint32_t, uint32_t>>& items) {
    deformJobs_.clear();
    deformBytes_ = 0;
    std::unordered_map<const MeshVertex*, uint32_t> jobOf;
    for (size_t i = 0; i < sorted_.size(); ++i) {
        const DrawItem& item = sorted_[i];
        if (!item.vertices || item.mesh >= meshes_.size() || !meshes_[item.mesh].indexCount || meshes_[item.mesh].vertexCount != item.vertexCount) continue;
        const auto [it, added] = jobOf.emplace(item.vertices, static_cast<uint32_t>(deformJobs_.size()));
        if (added) {
            const uint32_t bytes = item.vertexCount * static_cast<uint32_t>(sizeof(MeshVertex));
            deformJobs_.push_back({static_cast<uint32_t>(i), bytes, static_cast<uint32_t>(deformBytes_), 0});
            deformBytes_ += bytes;
        }
        items.push_back({static_cast<uint32_t>(i), it->second});
    }
}

// Items with a palette or blend shapes: the jobs of the compute pass and the bytes it writes.
size_t SceneRenderer::planSkinning(uint32_t frameIndex, std::vector<std::pair<uint32_t, uint32_t>>& items) {
    skinJobs_.clear();
    skinPaletteBytes_ = 0;
    if (!skinPipeline_) return 0;
    // the parts of one posed mesh (several materials) share its palette: skinned once
    std::unordered_map<const void*, size_t> jobOfPalette;
    for (size_t i = 0; i < sorted_.size(); ++i) {
        const DrawItem& item = sorted_[i];
        if ((!item.bones && !item.shapes) || item.vertices || item.mesh >= meshes_.size()) continue;
        const GpuMesh& mesh = meshes_[item.mesh];
        const bool bones = item.bones && item.boneCount && item.boneCount == mesh.boneCount, shapes = item.shapes && item.shapeCount && mesh.shapes;
        if (!mesh.skinSet || !mesh.indexCount || (!bones && !shapes)) continue;
        const void* key = shapes ? static_cast<const void*>(item.shapes) : item.bones;  // (crowds may share palettes, each with its own face)
        auto shared = jobOfPalette.find(key);
        const auto fits = [&](const SkinJob& job) { return job.mesh == item.mesh && sorted_[job.item].bones == item.bones && sorted_[job.item].shapes == item.shapes; };
        if (shared == jobOfPalette.end() || !fits(skinJobs_[shared->second])) {
            shared = jobOfPalette.insert_or_assign(key, skinJobs_.size()).first;
            skinJobs_.push_back({static_cast<uint32_t>(i), item.mesh, 0, 0, bones, 0, shapes ? item.shapeCount : 0});
        }
        items.push_back({static_cast<uint32_t>(i), static_cast<uint32_t>(shared->second)});
    }
    if (skinJobs_.empty()) return 0;
    skinSet_ = allocateSkinFrameSet(frameIndex);
    if (!skinSet_) {  // nothing gets deformed: the bind poses are drawn
        skinJobs_.clear();
        items.clear();
        return 0;
    }
    // the instances of a mesh one after another, palettes and output vertices alike: one dispatch poses them all (those with
    // blend shapes one of their own)
    const auto groupOf = [](const SkinJob& job) { return uint64_t{job.mesh} << 2 | uint64_t{job.shapeRows > 0} << 1 | uint64_t{job.bones}; };
    std::vector<uint32_t> order(skinJobs_.size()), placeOf(skinJobs_.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return groupOf(skinJobs_[a]) < groupOf(skinJobs_[b]); });
    std::vector<SkinJob> jobs;
    jobs.reserve(skinJobs_.size());
    uint32_t rows = 0;
    size_t outBytes = 0;
    size_t group = 0;  // where the last group starts in `jobs`
    const auto endGroup = [&] {  // its shapes follow its palettes, as many rows for each
        uint32_t most = 0;
        for (size_t k = group; k < jobs.size(); ++k) most = std::max(most, jobs[k].shapeRows);
        for (size_t k = group; k < jobs.size() && most; ++k) {
            jobs[k].shapeRow = rows;
            jobs[k].shapeRows = most;
            rows += most;
        }
        group = jobs.size();
    };
    for (const uint32_t j : order) {
        if (group < jobs.size() && groupOf(jobs[group]) != groupOf(skinJobs_[j])) endGroup();
        placeOf[j] = static_cast<uint32_t>(jobs.size());
        SkinJob& job = jobs.emplace_back(skinJobs_[j]);
        job.paletteRow = rows;
        job.outByte = static_cast<uint32_t>(outBytes);
        rows += job.bones ? meshes_[job.mesh].boneCount * 3 : 0;
        outBytes += size_t{meshes_[job.mesh].vertexCount} * sizeof(MeshVertex);
    }
    endGroup();
    skinJobs_ = std::move(jobs);
    for (auto& [item, job] : items) job = placeOf[job];
    skinPaletteBytes_ = size_t{rows} * 16;
    return outBytes;
}

void SceneRenderer::recordDeformed(rhi::CommandList& cmd) {
    if (deformJobs_.empty() || !build_.skinnedBuffer) return;
    // earlier draws of this frame may still read the buffer (another render() call): wait for them
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::VertexAttributeInput, 0, rhi::stage::Copy, rhi::access::TransferWrite});
    for (const DeformJob& job : deformJobs_) {
        const DrawItem& item = sorted_[job.item];
        if (cmd.capturing()) cmd.objectTag(meshes_[item.mesh].asset, 0, std::span<const uint32_t>(&item.entity, 1), "deformed mesh");
        cmd.copyBuffer(build_.ringBuffer, build_.skinnedBuffer, rhi::BufferCopy{build_.deformOffset + job.uploadByte, job.outByte, job.bytes});
    }
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::VertexAttributeInput, rhi::access::VertexAttributeRead});
}

void SceneRenderer::tagDraw(rhi::CommandList& cmd, MeshHandle mesh, MaterialHandle material, size_t first, size_t last, const uint32_t* items,
                            uint32_t meshCount) {
    if (!cmd.capturing()) return;
    tagEntities_.clear();
    for (size_t i = first; i < last; ++i) {
        const DrawItem& d = sorted_[items ? items[i] : i];
        if (d.entity) tagEntities_.push_back(d.entity);
    }
    const uint64_t meshAsset = meshCount == 1 && mesh < meshes_.size() ? meshes_[mesh].asset : 0;
    const uint64_t materialAsset = material < materials_.size() ? materials_[material].asset : 0;
    // (a multi-draw of several meshes names none of them)
    cmd.objectTag(meshAsset, materialAsset, tagEntities_, meshCount > 1 ? std::to_string(meshCount) + " meshes" : std::string());
}

rhi::ResourceSet SceneRenderer::allocateSkinFrameSet(uint32_t frameIndex) {
    FrameRing& ring = rings_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (ring.skinPool == ring.skinPools.size()) {
            const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kSetsPerPool * 2};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
            if (!pool) return {};
            ring.skinPools.push_back(pool);
            fresh = true;
        }
        const rhi::ResourceSet set = ctx_->allocateSet(ring.skinPools[ring.skinPool], skinFrameLayout_);
        if (set || fresh) return set;
        ++ring.skinPool;  // full: the next one
    }
}

void SceneRenderer::recordSkinning(rhi::CommandList& cmd) {
    if (skinJobs_.empty() || !build_.skinFrameSet) return;
    // earlier draws of this frame may still read the buffer (another render() call): wait for them
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::VertexAttributeInput, 0, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite});

    rhi::Pipeline bound = {};
    cmd.bindSets(rhi::BindPoint::Compute, skinLayout_, 0, std::span<const rhi::ResourceSet>(&build_.skinFrameSet, 1));
    constexpr uint32_t kMostGroups = 65535, kGroup = 64;  // (what every device can dispatch at once)
    for (size_t first = 0, last = 0; first < skinJobs_.size(); first = last) {
        const SkinJob& job = skinJobs_[first];
        while (last < skinJobs_.size() && skinJobs_[last].mesh == job.mesh && skinJobs_[last].bones == job.bones && (skinJobs_[last].shapeRows > 0) == (job.shapeRows > 0)) ++last;
        const GpuMesh& mesh = meshes_[job.mesh];
        const rhi::Pipeline pipeline = job.shapeRows ? skinShapesPipeline_ : skinPipeline_;
        if (pipeline != bound) cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
        bound = pipeline;
        cmd.bindSets(rhi::BindPoint::Compute, skinLayout_, 1, std::span<const rhi::ResourceSet>(&mesh.skinSet, 1));
        if (cmd.capturing()) cmd.objectTag(mesh.asset, 0, {}, "skinned mesh");
        const uint32_t total = mesh.vertexCount * static_cast<uint32_t>(last - first);
        for (uint32_t done = 0; done < total;) {
            const uint32_t groups = std::min((total - done + kGroup - 1) / kGroup, kMostGroups);
            const uint32_t push[12] = {mesh.vertexCount, job.paletteRow, static_cast<uint32_t>(job.outByte - skinOutOffset_), job.bones ? mesh.boneCount * 3 : 0, total, done,
                                       job.shapeRow, job.shapeRows, mesh.shapeTable, 0, 0, 0};
            cmd.pushConstants(skinLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
            cmd.dispatch(groups, 1, 1);
            done += std::min(groups * kGroup, total - done);
        }
    }

    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::VertexAttributeInput,
                                   rhi::access::VertexAttributeRead});
}

bool SceneRenderer::sameDraw(size_t a, size_t b) const {
    const DrawItem& x = sorted_[a];
    const DrawItem& y = sorted_[b];
    return !skinnedItem(a) && !skinnedItem(b) && x.mesh == y.mesh && batchMaterial_[x.material] == batchMaterial_[y.material] && x.firstIndex == y.firstIndex &&
           x.indexCount == y.indexCount && x.lod == y.lod;
}

bool SceneRenderer::readsBindPose(MaterialHandle material) const {
    return material < materials_.size() && shaders_[materials_[material].shader].meta->state.bindPose;
}

int32_t SceneRenderer::bindMesh(rhi::CommandList& cmd, size_t item, const GpuMesh& mesh, MaterialHandle material, BoundMesh& bound) const {
    const rhi::Buffer vertices = meshVertices(mesh), indices = meshIndices(mesh);
    // A posed item's vertices are in the skinning pass's buffer, which all of them share: its draws start at the item's
    // first vertex there. The bind pose (binding 2) has to be read from the same vertex numbers, so for shaders that need
    // it the posed copy is bound where it starts; others get the posed one there, which they do not read.
    const bool posed = skinnedItem(item) && build_.skinnedBuffer, both = posed && readsBindPose(material);
    const rhi::Buffer drawn = posed ? build_.skinnedBuffer : vertices, stored = posed && !both ? drawn : vertices;
    const uint64_t offset = both ? skinnedOffset_[item] : 0;
    const uint64_t storedOffset = both ? uint64_t{mesh.firstVertex} * sizeof(MeshVertex) : 0;  // (deformed meshes may be in the arena)
    if (drawn != bound.drawn || offset != bound.offset)
        cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&drawn, 1), std::span<const uint64_t>(&offset, 1));
    if (stored != bound.vertices || storedOffset != bound.storedOffset)
        cmd.bindVertexBuffers(2, std::span<const rhi::Buffer>(&stored, 1), std::span<const uint64_t>(&storedOffset, 1));  // the bind pose
    if (indices != bound.indices) cmd.bindIndexBuffer(indices, 0, rhi::IndexType::Uint32);
    bound = {drawn, offset, stored, indices, storedOffset};
    return static_cast<int32_t>(both ? 0u : posed ? skinnedOffset_[item] / sizeof(MeshVertex) : mesh.firstVertex);
}

void SceneRenderer::drawRange(RGContext& c, size_t begin, size_t end, bool transparentPass, uint32_t cullView) {
    if (begin >= end || (cullView > 0 && !build_.gpuCulling)) return;
    rhi::CommandList& cmd = c.cmd;
    const rhi::Format colorFormat = c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined;
    // culled on the GPU: indirect draws (all opaque items, or those a lighting path left to the forward pass)
    if (build_.gpuCulling && !transparentPass && (begin == 0 || begin == build_.gbufferCount) && end == build_.opaqueCount) {
        drawCulled(cmd, cullView, CulledPass::Camera, begin, end, std::span<const rhi::Format>(&colorFormat, 1), c.depthFormat, c.samples, build_.frameSet, build_.frameOffset);
        return;
    }
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    BoundMaterial bound;
    BoundMesh boundMesh;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    size_t first = begin;
    while (first < end) {
        size_t last = first;
        // skinned items have vertices of their own: never instanced together
        if (skinnedItem(first)) ++last;
        else
            while (last < end && sameDraw(first, last)) ++last;
        const MaterialHandle mat = sorted_[first].material;
        MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const uint32_t count = static_cast<uint32_t>(last - first);
        const DrawItem& head = sorted_[first];
        const auto [firstIndex, indexCount] = itemIndices(head);
        (void)transparentPass;
        if (materials_[mat].textures) {
            const rhi::Pipeline pipeline = pipelineFor(mat, colorFormat, c.depthFormat, -1, -1, -1, c.samples);
            // SkipUntilReady: not drawn while its pipeline compiles (one atomic load, only for such materials)
            if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
                bindMaterial(cmd, pipeline, mat, build_.frameSet, build_.frameOffset, bound);
                const int32_t firstVertex = bindMesh(cmd, first, mesh, mat, boundMesh);
                if (cmd.capturing()) tagDraw(cmd, h, mat, first, last);
                cmd.drawIndexed(indexCount, count, mesh.firstIndex + firstIndex, firstVertex, static_cast<uint32_t>(first));
                stats_.instances += count;
                stats_.triangles += uint64_t{indexCount / 3} * count;
            }
        }
        ++stats_.drawCalls;
        first = last;
    }
}

// ================================================================================== lighting paths

void SceneRenderer::syncLightingPath() {
    const LightingPathRegistry& registry = LightingPathRegistry::instance();
    if (lightingPathVersion_ == registry.version() && lightingPathFor_ == renderPath_) return;
    if (lightingPathVersion_ == registry.version() && (lightingPathFor_ == RenderPath::ClusteredForward || renderPath_ == RenderPath::ClusteredForward)) {
        // To forward or back: the path is kept, for a player who compares them and an editor whose views use different ones.
        lightingPathFor_ = renderPath_;
        if (renderPath_ == RenderPath::ClusteredForward) {
            restingPath_ = std::move(lightingPath_);
            return;
        }
        if (restingPath_ && restingPathFor_ == renderPath_) {
            lightingPath_ = std::move(restingPath_);
            return;
        }
    }
    lightingPathVersion_ = registry.version();
    lightingPathFor_ = renderPath_;
    shutdownLightingPath();  // the path or a package changed: made again
    if (!ctx_ || renderPath_ == RenderPath::ClusteredForward) return;
    const LightingPathType* type = registry.forPath(renderPath_, ctx_->caps().tier);
    if (!type) {
        logWarn("render path '{}' is unavailable (its package is not loaded, or this device's tier is too low): lit with clustered forward",
                renderPathName(renderPath_));
        return;
    }
    std::unique_ptr<LightingPath> path = type->create();
    LightingPathInit init;
    init.device = ctx_;
    init.frameSetLayout = frameSetLayout_;
    init.shaderDirectory = shaderDirectory_;
    init.lean = &lean_;
    std::string error;
    if (!path || !path->init(*this, init, &error)) {
        if (path) path->shutdown();
        logWarn("{} cannot light this view ({}): lit with clustered forward", type->id, error);
        return;
    }
    lightingPath_ = std::move(path);
    restingPathFor_ = renderPath_;
}

void SceneRenderer::shutdownLightingPath() {
    if (!lightingPath_ && !restingPath_) return;
    if (ctx_) ctx_->waitIdle();
    for (std::unique_ptr<LightingPath>* path : {&lightingPath_, &restingPath_}) {
        if (!*path) continue;
        (*path)->shutdown();
        path->reset();
    }
}

void SceneRenderer::drawGBuffer(RGContext& c, uint32_t cullView) {
    const size_t end = std::min(build_.gbufferCount, build_.opaqueCount);
    if (end == 0 || !lightingPath_ || (cullView > 0 && !build_.gpuCulling)) return;
    rhi::CommandList& cmd = c.cmd;
    const std::span<const rhi::Format> formats(c.colorFormats, c.colorCount);
    if (build_.gpuCulling) {  // the camera's culled draws, like the forward pass and the prepass
        drawCulled(cmd, cullView, CulledPass::GBuffer, 0, end, formats, c.depthFormat, c.samples, build_.frameSet, build_.frameOffset);
        return;
    }
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    BoundMaterial bound;
    BoundMesh boundMesh;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    size_t first = 0;
    while (first < end) {
        size_t last = first;
        if (skinnedItem(first)) ++last;
        else
            while (last < end && sameDraw(first, last)) ++last;
        const MaterialHandle mat = sorted_[first].material;
        const MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const uint32_t count = static_cast<uint32_t>(last - first);
        const DrawItem& head = sorted_[first];
        const auto [firstIndex, indexCount] = itemIndices(head);
        const ShaderHandle shader = materials_[mat].shader;
        const rhi::Pipeline full = materials_[mat].textures ? gbufferPipelineFor(shader, formats, c.samples, backgroundFor(mat)) : rhi::Pipeline{};
        const rhi::Pipeline pipeline = leanGBufferFor(shader, full, formats, c.samples);
        // SkipUntilReady: not drawn while its pipeline compiles, like the forward pass
        if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
            bindMaterial(cmd, pipeline, mat, build_.frameSet, build_.frameOffset, bound);
            const int32_t firstVertex = bindMesh(cmd, first, mesh, mat, boundMesh);
            if (cmd.capturing()) tagDraw(cmd, h, mat, first, last);
            cmd.drawIndexed(indexCount, count, mesh.firstIndex + firstIndex, firstVertex, static_cast<uint32_t>(first));
            stats_.instances += count;
            stats_.triangles += uint64_t{indexCount / 3} * count;
        }
        ++stats_.drawCalls;
        first = last;
    }
}

// ================================================================================== pictures of surfaces

rhi::ResourceSet SceneRenderer::behindSet(uint32_t frameIndex, rhi::TextureView view) {
    const rhi::ResourceSet set = allocateInputSet(frameIndex);
    if (!set) return {};
    const rhi::ResourceWrite writes[2] = {
        rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, view ? view : textures_[1].image.view, rhi::Layout::ShaderReadOnly, samplers_[2][1]),
        rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, shadowMaps_.dummy.view, rhi::Layout::ShaderReadOnly, samplers_[0][1]),
    };
    ctx_->updateSet(set, writes);
    return set;
}

void SceneRenderer::orderTransparent() {
    transparentOrder_.clear();
    // meshes and effects together, back to front (queue first)
    const Vec3 eye = build_.view->cameraPosition;
    auto meshFirst = [&](size_t item, const ExtensionTransparentDraw& fx) {
        const DrawItem& d = sorted_[item];
        const int queue = shaders_[materials_[d.material].shader].meta->state.queue;
        if (queue != fx.queue) return queue < fx.queue;
        const float dx = d.instance.position[0] - eye.x, dy = d.instance.position[1] - eye.y, dz = d.instance.position[2] - eye.z;
        return dx * dx + dy * dy + dz * dz >= fx.distance2;
    };
    size_t item = build_.opaqueCount;
    for (size_t i = 0; i < extensionTransparent_.size(); ++i) {
        for (; item < sorted_.size() && meshFirst(item, extensionTransparent_[i].draw); ++item) transparentOrder_.push_back({static_cast<uint32_t>(item), false});
        transparentOrder_.push_back({static_cast<uint32_t>(i), true});
    }
    for (; item < sorted_.size(); ++item) transparentOrder_.push_back({static_cast<uint32_t>(item), false});
}

std::vector<size_t> SceneRenderer::glassCopies(uint32_t layers, const Frustum& frustum) const {
    // the first draw of every glass object: its parts next to each other in the order share a copy
    std::vector<size_t> objects;
    uint32_t last = 0;
    bool wasGlass = false;
    for (size_t i = 0; i < transparentOrder_.size(); ++i) {
        const TransparentDraw& d = transparentOrder_[i];
        const bool glass = !d.effect && shaders_[materials_[sorted_[d.index].material].shader].meta->state.surface == SurfaceType::Glass &&
                           frustum.intersects(Sphere{drawn_[d.index].center, drawn_[d.index].radius}, false);
        const uint32_t entity = glass ? sorted_[d.index].entity : 0;
        if (glass && !(wasGlass && entity != 0 && entity == last)) objects.push_back(i);
        wasGlass = glass;
        last = entity;
    }
    // the farthest one sees the opaque scene; the nearest ones, which cover the most of the picture, what is before them too
    if (layers < objects.size() && !objects.empty()) {
        if (layers == 0) return {};
        objects.erase(objects.begin() + 1, objects.end() - (layers - 1));
    }
    return objects;
}

void SceneRenderer::drawTransparent(RGContext& c, size_t begin, size_t end) {
    const ExtensionDraw draw = extensionDraw();
    while (begin < end) {
        const TransparentDraw& first = transparentOrder_[begin];
        size_t last = begin + 1;
        if (first.effect) {
            const ExtensionTransparent& fx = extensionTransparent_[first.index];
            extensions_[fx.slot].extension->drawTransparent(c, draw, fx.index);
        } else {
            while (last < end && !transparentOrder_[last].effect) ++last;  // (the items' places follow each other)
            drawRange(c, first.index, first.index + (last - begin), true);
        }
        begin = last;
    }
}

bool SceneRenderer::recordSurfaces(SurfacePicture& picture) {
    if (picture.items.empty() || picture.views.empty() || picture.width == 0 || picture.height == 0) return false;
    for (const DrawItem& item : picture.items) {
        if (item.mesh >= meshes_.size() || !meshes_[item.mesh].indexCount || item.material >= materials_.size() || !materials_[item.material].alive) return false;
        const ShaderHandle shader = materials_[item.material].shader;
        if (!shaders_[shader].alive || !surfacePictureEligible(*shaders_[shader].meta)) return false;
        if (!gbufferPipelineFor(shader, kSurfaceFormats, false)) return false;
    }
    static const char* const kNames[3] = {"Surface Color", "Surface Normal", "Surface Emission"};
    for (uint32_t i = 0; i < 3; ++i) picture.targets[i] = graph_.createTexture(kNames[i], {picture.width, picture.height, kSurfaceFormats[i]});
    picture.depth = graph_.createTexture("Surface Depth", {picture.width, picture.height, kDepthFormat});
    for (DrawItem& item : picture.items) {
        markMaterialUsed(item.material);
        item.instance.wind = 0.0f;
        item.bones = nullptr;
        item.shapes = nullptr;
        item.values = nullptr;
    }
    const size_t index = surfaceJobs_.size();
    surfaceJobs_.push_back({picture.items, picture.views, 0, {}});
    graph_.addPass("Surfaces", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        for (uint32_t i = 0; i < 3; ++i) b.setColor(i, picture.targets[i], RGLoad::Clear, {0, 0, 0, 0});
        b.setDepth(picture.depth, RGLoad::Clear, kFarDepth, true);
        return [this, index](RGContext& c) { drawSurfaces(c, surfaceJobs_[index]); };
    });
    return true;
}

void SceneRenderer::drawSurfaces(RGContext& c, const SurfaceJob& job) {
    rhi::CommandList& cmd = c.cmd;
    const rhi::Buffer instances = build_.ringBuffer;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instances, 1), std::span<const uint64_t>(&job.instanceOffset, 1));
    const std::span<const rhi::Format> formats(c.colorFormats, c.colorCount);
    for (size_t v = 0; v < job.frameOffsets.size(); ++v) {
        const SurfacePicture::View& view = job.views[v];
        cmd.setViewport({static_cast<float>(view.x), static_cast<float>(view.y), static_cast<float>(view.width), static_cast<float>(view.height), 0.0f, 1.0f});
        cmd.setScissor({static_cast<int32_t>(view.x), static_cast<int32_t>(view.y), view.width, view.height});
        BoundMaterial bound;
        for (size_t i = 0; i < job.items.size(); ++i) {
            const DrawItem& item = job.items[i];
            const rhi::Pipeline pipeline = materials_[item.material].textures ? gbufferPipelineFor(materials_[item.material].shader, formats, false) : rhi::Pipeline{};
            if (!pipeline) continue;
            bindMaterial(cmd, pipeline, item.material, build_.casterSet, job.frameOffsets[v], bound);
            const GpuMesh& mesh = meshes_[item.mesh];
            const rhi::Buffer vertices = meshVertices(mesh);
            cmd.bindVertexBuffer(0, vertices);
            cmd.bindVertexBuffer(2, vertices);  // (the bind pose)
            cmd.bindIndexBuffer(meshIndices(mesh), 0, rhi::IndexType::Uint32);
            const auto [firstIndex, indexCount] = itemIndices(item);
            cmd.drawIndexed(indexCount, 1, mesh.firstIndex + firstIndex, static_cast<int32_t>(mesh.firstVertex), static_cast<uint32_t>(i));
            ++stats_.drawCalls;
        }
    }
}

// ================================================================================== renderer extensions

void SceneRenderer::syncExtensions() {
    const RendererExtensionRegistry& registry = RendererExtensionRegistry::instance();
    if (extensionsVersion_ == registry.version()) return;
    extensionsVersion_ = registry.version();
    shutdownExtensions();  // a package came or went: build the list again
    ExtensionInit init;
    init.device = ctx_;
    init.post = post_.get();
    init.frameSetLayout = frameSetLayout_;
    init.textureSetLayout = textureSetLayout_;
    init.inputSetLayout = inputSetLayout_;
    init.textureTableLayout = textureTableLayout_;
    init.shaderDirectory = shaderDirectory_;
    init.bufferAlignment = alignment_;
    init.lightClusters = ClusteredLights::kClusters;
    for (const ExtensionType& type : registry.types()) {
        if (!type.create) continue;
        if (type.tier == rhi::Tier::Full && ctx_->caps().tier == rhi::Tier::Compat) {
            logInfo("{} is not drawn: it needs the Full renderer tier, this device runs the Compat tier", type.id);
            continue;
        }
        std::unique_ptr<RendererExtension> extension = type.create();
        std::string error;
        if (!extension || !extension->init(*this, init, &error)) {
            if (extension) extension->shutdown();
            if (post_) logWarn("{} cannot draw ({})", type.id, error);
            continue;
        }
        extensions_.push_back({type.id, std::move(extension), false});
    }
}

void SceneRenderer::shutdownExtensions() {
    if (extensions_.empty()) return;
    if (ctx_) ctx_->waitIdle();
    for (auto it = extensions_.rbegin(); it != extensions_.rend(); ++it) it->extension->shutdown();
    extensions_.clear();
}

ExtensionDraw SceneRenderer::extensionDraw() {
    const size_t material = materialOffsets_.empty() || materialOffsets_[0] == SIZE_MAX ? 0 : materialOffsets_[0];
    return {build_.frameSet, static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(material), &stats_};
}

void SceneRenderer::drawExtensionEffects(RGContext& c) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_) s.extension->drawOpaqueEffects(c, d);
}

void SceneRenderer::collectExtensionTransparent() {
    extensionTransparent_.clear();
    std::vector<ExtensionTransparentDraw> draws;
    for (size_t slot = 0; slot < extensions_.size(); ++slot) {
        draws.clear();
        extensions_[slot].extension->transparentDraws(draws);
        for (size_t i = 0; i < draws.size(); ++i)
            extensionTransparent_.push_back({draws[i], static_cast<uint32_t>(slot), static_cast<uint32_t>(i)});
    }
    // far to near within a queue, like the scene's transparent items (an extension's own order is kept among equals)
    std::stable_sort(extensionTransparent_.begin(), extensionTransparent_.end(), [](const ExtensionTransparent& a, const ExtensionTransparent& b) {
        if (a.draw.queue != b.draw.queue) return a.draw.queue < b.draw.queue;
        return a.draw.distance2 > b.draw.distance2;
    });
}

bool SceneRenderer::skinnedVertices(size_t item, uint32_t frameIndex, rhi::Buffer& buffer, uint64_t& offset) const {
    if (!skinnedItem(item) || frameIndex >= rhi::Device::kFramesInFlight || !rings_[frameIndex].skinned.buffer) return false;
    buffer = rings_[frameIndex].skinned.buffer;
    offset = skinnedOffset_[item];
    return true;
}

void SceneRenderer::drawExtensionsOpaque(RGContext& c) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_)
        if (s.active) {
            rhi::ScopedLabel label(c.cmd, s.id);
            s.extension->drawOpaque(c, d);
        }
}

void SceneRenderer::drawExtensionsPrepass(RGContext& c) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_)
        if (s.active) {
            rhi::ScopedLabel label(c.cmd, s.id);
            s.extension->drawPrepass(c, d);
        }
}

void SceneRenderer::drawExtensionsDisoccluded(RGContext& c, bool prepass) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_)
        if (s.active) {
            rhi::ScopedLabel label(c.cmd, s.id);
            s.extension->drawDisoccluded(c, d, prepass);
        }
}

void SceneRenderer::drawGrid(RGContext& c) {
    const SceneView& view = *build_.view;
    {
        PushData push{};
        // the frame's (jittered) view-projection: the grid's plane gets the same depth as a mesh lying in it
        const Mat4& viewProj = frameViewProj_;
        for (int col = 0; col < 4; ++col) {
            float* dst = col == 0 ? push.c0 : col == 1 ? push.c1 : col == 2 ? push.c2 : push.c3;
            for (int r = 0; r < 4; ++r) dst[r] = viewProj.m[col][r];
        }
        push.cameraPos[0] = view.cameraPosition.x;
        push.cameraPos[1] = view.cameraPosition.y;
        push.cameraPos[2] = view.cameraPosition.z;
        push.cameraPos[3] = view.gridExtent;
        c.cmd.bindPipeline( rhi::BindPoint::Graphics, gridPipeline_);
        c.cmd.pushConstants(layout_, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(push), &push);
        c.cmd.draw(6, 1, 0, 0);
    }
    ++stats_.drawCalls;
}

void SceneRenderer::recordDrawRenderers(RGContext& c, const DrawRenderersSettings& settings) {
    rhi::CommandList& cmd = c.cmd;
    const rhi::Format colorFormat = c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined;
    const bool overridden = settings.overrideMaterial != kNoMaterial && settings.overrideMaterial < materials_.size() &&
                            materials_[settings.overrideMaterial].alive;
    size_t begin = 0, end = sorted_.size();
    if (settings.queue == RenderQueue::Opaque) end = build_.opaqueCount;
    else if (settings.queue == RenderQueue::Transparent) begin = build_.opaqueCount;
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    BoundMaterial bound;
    BoundMesh boundMesh;
    auto passes = [&](const DrawItem& d) { return (d.layers & settings.layerMask) != 0; };
    size_t first = begin;
    while (first < end) {
        if (!passes(sorted_[first])) {
            ++first;
            continue;
        }
        const MaterialHandle mat = overridden ? settings.overrideMaterial : sorted_[first].material;
        size_t last = first + 1;
        while (!skinnedItem(first) && last < end && !skinnedItem(last) && passes(sorted_[last]) && sorted_[last].mesh == sorted_[first].mesh &&
               sorted_[last].firstIndex == sorted_[first].firstIndex && sorted_[last].indexCount == sorted_[first].indexCount && sorted_[last].lod == sorted_[first].lod &&
               (overridden || batchMaterial_[sorted_[last].material] == batchMaterial_[sorted_[first].material]))
            ++last;
        const MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const rhi::Pipeline pipeline = materials_[mat].textures && materialOffsets_[mat] != SIZE_MAX
                                        ? pipelineFor(mat, colorFormat, c.depthFormat, settings.depthTest, settings.depthWrite, settings.cull, c.samples)
                                        : rhi::Pipeline{};
        if (pipeline) {
            bindMaterial(cmd, pipeline, mat, build_.frameSet, build_.frameOffset, bound, overridden);
            const DrawItem& head = sorted_[first];
            const auto [firstIndex, indexCount] = itemIndices(head);
            const int32_t firstVertex = bindMesh(cmd, first, mesh, mat, boundMesh);
            cmd.drawIndexed(indexCount, static_cast<uint32_t>(last - first), mesh.firstIndex + firstIndex, firstVertex, static_cast<uint32_t>(first));
            ++stats_.drawCalls;
            stats_.instances += static_cast<uint32_t>(last - first);
            stats_.triangles += uint64_t{indexCount / 3} * (last - first);
        }
        first = last;
    }
}

bool MaterialSystem::isFullScreen(MaterialHandle m) const {
    if (m >= materials_.size() || !materials_[m].alive) return false;
    const ShaderHandle s = materials_[m].shader;
    return s < shaders_.size() && shaders_[s].alive && shaders_[s].meta && shaders_[s].meta->state.fullScreen;
}

bool MaterialSystem::isTransparent(MaterialHandle m) const {
    if (m >= materials_.size() || !materials_[m].alive) return false;
    const ShaderHandle s = materials_[m].shader;
    return s < shaders_.size() && shaders_[s].alive && shaders_[s].meta && shaders_[s].meta->state.transparent;
}

void SceneRenderer::recordFullScreen(RGContext& c, MaterialHandle material, RGTexture source, RGTexture depth) {
    if (!isFullScreen(material) || !materials_[material].textures || materialOffsets_[material] == SIZE_MAX) return;
    const rhi::Pipeline pipeline = pipelineFor(material, c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined, rhi::Format::Undefined, -1, -1, -1, c.samples);
    rhi::ResourceSet inputs = allocateInputSet(c.frameIndex);
    if (!pipeline || !inputs) return;
    const rhi::ResourceWrite writes[2] = {
        rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, source ? c.view(source) : textures_[0].image.view, rhi::Layout::ShaderReadOnly,
                          samplers_[1][1]),
        rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, depth ? c.view(depth) : shadowMaps_.dummy.view, rhi::Layout::ShaderReadOnly,
                          samplers_[0][1]),
    };
    ctx_->updateSet(inputs, writes);
    c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(materialOffsets_[material])};
    rhi::ResourceSet sets[3] = {build_.frameSet, materials_[material].textures, inputs};
    c.cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 3), std::span<const uint32_t>(dynamicOffsets, 2));
    c.cmd.draw(3, 1, 0, 0);
    ++stats_.drawCalls;
}

}  // namespace me::render
