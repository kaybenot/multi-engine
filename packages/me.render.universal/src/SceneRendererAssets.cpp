#include "SceneRendererInternal.h"

#include <algorithm>
#include <atomic>

#include "me/assets/RuntimeMeshes.h"
#include "me/rendering/RenderComponents.h"

namespace me::render {

// ================================================================================== buffers & meshes

// A dropped mesh's handle waits this long before another mesh gets it: items made before the drop may still be drawn.
constexpr uint64_t kMeshHandleFrames = 3;

GpuResources::GpuResources() = default;
GpuResources::~GpuResources() = default;

bool GpuResources::createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible) {
    out = Buffer{};
    out.buffer = ctx_->createBuffer({bytes, usage, hostVisible ? rhi::Memory::Upload : rhi::Memory::GpuOnly, name});
    if (!out.buffer) return false;
    out.mapped = ctx_->mapped(out.buffer);
    out.capacity = bytes;
    return true;
}

void GpuResources::destroyBufferLater(Buffer& buffer) {
    if (!buffer.buffer) return;
    ctx_->destroyBuffer(buffer.buffer);
    buffer = Buffer{};
}

bool GpuResources::useArena() const {
    // (no gain without multi-draw: WebGPU's meshes keep their own buffers)
    return arenaMegabytes_ > 0 && ctx_ && ctx_->caps().indirectFirstInstance && ctx_->caps().multiDrawIndirect;
}

void GpuResources::setMeshArena(uint32_t megabytes) {
    if (megabytes == arenaMegabytes_) return;
    const bool toggled = (megabytes == 0) != (arenaMegabytes_ == 0);
    arenaMegabytes_ = megabytes;
    if (toggled) invalidateAllMeshes();  // (meshes made by hand stay where they are: both kinds are drawn)
}

GpuResources::MeshArenaStats GpuResources::meshArenaStats() const {
    if (!arena_) return {};
    const MeshArena::Stats s = arena_->stats();
    return {s.pages, s.usedBytes, s.bytes, s.grown};
}

rhi::Buffer GpuResources::meshVertices(const GpuMesh& mesh) const {
    return mesh.vertices.buffer ? mesh.vertices.buffer : mesh.arenaPage != kNoArenaPage ? arena_->vertices(mesh.arenaPage) : rhi::Buffer{};
}

rhi::Buffer GpuResources::meshIndices(const GpuMesh& mesh) const {
    return mesh.arenaPage != kNoArenaPage ? arena_->indices(mesh.arenaPage) : mesh.indices.buffer;
}

void GpuResources::releaseMeshBuffers(GpuMesh& mesh) {
    if (mesh.arenaPage != kNoArenaPage && arena_)
        arena_->release({mesh.arenaPage, mesh.firstVertex, mesh.vertices.buffer ? 0u : mesh.allVertices, mesh.firstIndex, mesh.allIndices});
    mesh.arenaPage = kNoArenaPage;
    mesh.firstVertex = mesh.firstIndex = 0;
    destroyBufferLater(mesh.vertices);
    destroyBufferLater(mesh.indices);
    destroyBufferLater(mesh.skin);
}

namespace {
// How much of the uvs a meter of a part's surface covers, where the texture is stretched most: a tenth of the surface has less.
float uvDensity(const MeshData& mesh, uint32_t firstIndex, uint32_t indexCount) {
    if (uint64_t{firstIndex} + indexCount > mesh.indices.size()) return 0.0f;
    constexpr uint32_t kTriangles = 4096;  // that are looked at
    const uint32_t triangles = indexCount / 3, step = std::max(triangles / kTriangles, 1u);
    std::vector<std::pair<float, float>> found;  // density, area
    found.reserve(triangles / step + 1);
    float total = 0.0f;
    for (uint32_t t = 0; t < triangles; t += step) {
        const uint32_t* i = mesh.indices.data() + firstIndex + size_t{t} * 3;
        if (i[0] >= mesh.vertices.size() || i[1] >= mesh.vertices.size() || i[2] >= mesh.vertices.size()) continue;
        const MeshVertex &a = mesh.vertices[i[0]], &b = mesh.vertices[i[1]], &c = mesh.vertices[i[2]];
        const Vec3 e1{b.position[0] - a.position[0], b.position[1] - a.position[1], b.position[2] - a.position[2]};
        const Vec3 e2{c.position[0] - a.position[0], c.position[1] - a.position[1], c.position[2] - a.position[2]};
        const Vec3 n = cross(e1, e2);
        const float area = std::sqrt(lengthSq(n));
        const float uvArea = std::abs((b.uv[0] - a.uv[0]) * (c.uv[1] - a.uv[1]) - (c.uv[0] - a.uv[0]) * (b.uv[1] - a.uv[1]));
        if (!(area > 0.0f) || !(uvArea > 0.0f)) continue;
        found.emplace_back(std::sqrt(uvArea / area), area);
        total += area;
    }
    std::sort(found.begin(), found.end());
    float below = 0.0f;
    for (const auto& [density, area] : found)
        if ((below += area) >= total * 0.1f) return density;
    return 0.0f;
}
}  // namespace

namespace {
// The shapes of a mesh as the skinning pass reads them (shaders/skinning.slang), for a buffer where they start at byte `at`.
std::vector<uint32_t> packShapes(const MeshData& mesh, uint32_t at) {
    constexpr uint32_t kBlock = 32;
    std::vector<uint32_t> out(mesh.shapes.size() * 4);
    for (size_t s = 0; s < mesh.shapes.size(); ++s) {
        const std::vector<BlendShapeDelta>& deltas = mesh.shapes[s].deltas;
        const uint32_t first = deltas.empty() ? 0u : deltas.front().vertex / kBlock, blocks = deltas.empty() ? 0u : deltas.back().vertex / kBlock - first + 1;
        const size_t blocksAt = out.size(), deltasAt = blocksAt + size_t{blocks} * 2;
        out.resize(deltasAt + deltas.size() * 3);
        out[s * 4] = first;
        out[s * 4 + 1] = blocks;
        out[s * 4 + 2] = at + static_cast<uint32_t>(blocksAt * 4);
        out[s * 4 + 3] = at + static_cast<uint32_t>(deltasAt * 4);
        for (size_t d = 0; d < deltas.size(); ++d) {
            const BlendShapeDelta& delta = deltas[d];
            uint32_t* block = &out[blocksAt + size_t{delta.vertex / kBlock - first} * 2];
            if (block[0] == 0) block[1] = static_cast<uint32_t>(d);
            block[0] |= 1u << (delta.vertex % kBlock);
            uint32_t* to = &out[deltasAt + d * 3];
            const auto half = [](float v) { return uint32_t{floatToHalf(std::clamp(v, -65504.0f, 65504.0f))}; };
            const auto bits = [](int16_t v) { return uint32_t{static_cast<uint16_t>(v)}; };
            to[0] = half(delta.position[0]) | half(delta.position[1]) << 16;
            to[1] = half(delta.position[2]) | bits(delta.normal[0]) << 16;
            to[2] = bits(delta.normal[1]) | bits(delta.normal[2]) << 16;
        }
    }
    return out;
}

std::shared_ptr<const GpuResources::MeshShapes> describeShapes(const MeshData& mesh) {
    auto shapes = std::make_shared<GpuResources::MeshShapes>();
    shapes->set = std::make_shared<BlendShapeSet>(mesh);
    for (const BlendShape& shape : mesh.shapes) {
        GpuResources::MeshShapes::Reach& reach = shapes->reach.emplace_back();
        for (const BlendShapeDelta& d : shape.deltas) {  // (from 0: most vertices stay)
            const Vec3 p{d.position[0], d.position[1], d.position[2]};
            reach.min = {std::min(reach.min.x, p.x), std::min(reach.min.y, p.y), std::min(reach.min.z, p.z)};
            reach.max = {std::max(reach.max.x, p.x), std::max(reach.max.y, p.y), std::max(reach.max.z, p.z)};
            reach.length = std::max(reach.length, std::sqrt(lengthSq(p)));
        }
    }
    return shapes;
}
}  // namespace

MeshHandle GpuResources::upload(const MeshData& mesh) {
    GpuMesh gpu;
    const bool weighted = mesh.skinned() && skinPipeline_, shaped = !mesh.shapes.empty() && skinShapesPipeline_;
    const bool skinned = weighted || shaped;  // the skinning pass reads it
    const size_t ownBytes = mesh.vertices.size() * sizeof(MeshVertex), allVertices = mesh.vertices.size() + mesh.lodVertices.size();
    const size_t vbytes = allVertices * sizeof(MeshVertex);  // the full mesh's, then those of its simplified copies
    size_t allIndices = mesh.indices.size();  // the full mesh's, then those of its simplified copies
    for (const MeshLod& lod : mesh.lods) allIndices += lod.indices.size();
    const size_t ibytes = allIndices * sizeof(uint32_t);
    const size_t weightBytes = weighted ? mesh.skin.size() * sizeof(SkinVertex) : 0;
    const std::vector<uint32_t> shapes = shaped ? packShapes(mesh, static_cast<uint32_t>(weightBytes)) : std::vector<uint32_t>{};
    const size_t sbytes = weightBytes + shapes.size() * sizeof(uint32_t);
    // skinned meshes: the compute pass reads the vertices as a storage buffer
    // device addresses: visual effects read vertices / indices directly (Position: Mesh); the Compat
    // tier has none, effects bind the buffers as storage buffers instead
    const bool compat = ctx_->caps().tier == rhi::Tier::Compat;
    const rhi::BufferUsage rays = ctx_->caps().rayQuery ? rhi::buffer_usage::AccelerationStructureInput : 0u;  // (extensions that trace: me.livelight)
    // (without ray tracing units those extensions read a mesh back and build a tree of their own)
    const rhi::BufferUsage read = compat ? 0u : rhi::buffer_usage::TransferSrc;
    const rhi::BufferUsage vertexUsage = rays | read | rhi::buffer_usage::Vertex | rhi::buffer_usage::TransferDst | rhi::buffer_usage::DeviceAddress |
                                           (skinned || compat ? rhi::buffer_usage::Storage : 0u);
    const rhi::BufferUsage indexUsage = rays | read | rhi::buffer_usage::Index | rhi::buffer_usage::TransferDst | rhi::buffer_usage::DeviceAddress |
                                          (compat ? rhi::buffer_usage::Storage : 0u);
    Buffer staging;
    // meshes share buffers (one multi-draw covers many of them); of skinned ones only the indices: they are drawn from the
    // skinning pass's output, and that pass binds their vertices as a buffer of their own
    if (vbytes && ibytes && useArena()) {
        if (!arena_) arena_ = std::make_unique<MeshArena>(*ctx_);
        uint64_t pageBytes = uint64_t{arenaMegabytes_} << 20;
        if (compat) pageBytes = std::min<uint64_t>(pageBytes, 128u << 20);  // effects bind a page as one storage buffer: every device can do 128 MB
        arena_->setPageBytes(pageBytes);
        MeshArena::Range range;
        if (arena_->allocate(skinned ? 0u : static_cast<uint32_t>(allVertices), static_cast<uint32_t>(allIndices), range)) {
            gpu.arenaPage = range.page;
            gpu.firstVertex = range.firstVertex;
            gpu.firstIndex = range.firstIndex;
        }
    }
    const bool own = gpu.arenaPage == kNoArenaPage;
    gpu.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    gpu.allVertices = static_cast<uint32_t>(allVertices);
    gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());
    gpu.allIndices = static_cast<uint32_t>(allIndices);
    if (vbytes == 0 || ibytes == 0 || ((own || skinned) && !createBuffer(gpu.vertices, "Mesh vertices", vbytes, vertexUsage, false)) ||
        (own && !createBuffer(gpu.indices, "Mesh indices", ibytes, indexUsage, false)) ||
        (skinned && !createBuffer(gpu.skin, "Mesh skin weights", sbytes, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, false)) ||
        !createBuffer(staging, "Upload staging", vbytes + ibytes + sbytes, rhi::buffer_usage::TransferSrc, true)) {
        logError("mesh upload failed ({} vertices)", mesh.vertices.size());
        if (skinned && !gpu.vertices.buffer) gpu.vertexCount = gpu.allVertices = 0;  // (the arena has none of its vertices to give back)
        releaseMeshBuffers(gpu);
        destroyBufferLater(staging);
        return 0;
    }
    std::memcpy(staging.mapped, mesh.vertices.data(), ownBytes);
    if (vbytes > ownBytes) std::memcpy(static_cast<uint8_t*>(staging.mapped) + ownBytes, mesh.lodVertices.data(), vbytes - ownBytes);
    auto* stagedIndices = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(staging.mapped) + vbytes);
    std::memcpy(stagedIndices, mesh.indices.data(), mesh.indices.size() * sizeof(uint32_t));
    uint32_t lodFirst = gpu.indexCount;
    for (const MeshLod& lod : mesh.lods) {
        std::memcpy(stagedIndices + lodFirst, lod.indices.data(), lod.indices.size() * sizeof(uint32_t));
        GpuMesh::Lod& out = gpu.lods.emplace_back();
        out.error = lod.error;
        out.ownVertices = std::ranges::any_of(lod.indices, [&](uint32_t i) { return i >= mesh.vertices.size(); });
        out.indices = {lodFirst, static_cast<uint32_t>(lod.indices.size())};
        for (const SubMesh& part : lod.parts) out.parts.push_back({lodFirst + part.firstIndex, part.indexCount});
        lodFirst += out.indices.count;
    }
    if (weightBytes) std::memcpy(static_cast<uint8_t*>(staging.mapped) + vbytes + ibytes, mesh.skin.data(), weightBytes);
    if (shaped) std::memcpy(static_cast<uint8_t*>(staging.mapped) + vbytes + ibytes + weightBytes, shapes.data(), shapes.size() * sizeof(uint32_t));
    ctx_->flush(staging.buffer, 0, vbytes + ibytes + sbytes);
    rhi::Buffer src = staging.buffer, vb = meshVertices(gpu), ib = meshIndices(gpu), sb = gpu.skin.buffer;
    // Without waiting: the frame that draws it is submitted after it. (A wait here would last until the card has finished every frame before.)
    ctx_->submitAsync([&](rhi::CommandList& cmd) {
        rhi::BufferCopy v{0, uint64_t{gpu.firstVertex} * sizeof(MeshVertex), vbytes};
        rhi::BufferCopy i{vbytes, uint64_t{gpu.firstIndex} * sizeof(uint32_t), ibytes};
        cmd.copyBuffer(src, vb, std::span<const rhi::BufferCopy>(&v, 1));
        cmd.copyBuffer(src, ib, std::span<const rhi::BufferCopy>(&i, 1));
        if (sbytes) {
            rhi::BufferCopy w{vbytes + ibytes, 0, sbytes};
            cmd.copyBuffer(src, sb, std::span<const rhi::BufferCopy>(&w, 1));
        }
        MeshArena::uploadBarrier(cmd, ctx_->caps().rayQuery);
    });
    destroyBufferLater(staging);
    gpu.submeshes = mesh.submeshes;
    if (skinned) {
        gpu.skinSet = allocateSkinSet(gpu.skinPool);
        if (gpu.skinSet) {
            rhi::ResourceWrite writes[2]{};
            for (uint32_t i = 0; i < 2; ++i) {
                writes[i].binding = i;
                writes[i].type = rhi::ResourceType::StorageBuffer;
                writes[i].buffer = i == 0 ? gpu.vertices.buffer : gpu.skin.buffer;
            }
            ctx_->updateSet(gpu.skinSet, writes);
            if (weighted) gpu.boneCount = mesh.boneCount;
            if (shaped) {
                gpu.shapes = describeShapes(mesh);
                gpu.shapeTable = static_cast<uint32_t>(weightBytes);
            }
        } else {
            gpu.skinSet = {};
            logWarn("skinned mesh: out of skinning descriptor sets, drawn as it is stored");
        }
    }
    gpu.uvDensity = uvDensity(mesh, 0, gpu.indexCount);
    for (const SubMesh& part : mesh.submeshes) gpu.partUvDensity.push_back(uvDensity(mesh, part.firstIndex, part.indexCount));
    gpu.boundsMin = mesh.boundsMin;
    gpu.boundsMax = mesh.boundsMax;
    for (const MeshVertex& v : mesh.lodVertices) {  // (leaves that grew may stick out)
        const float* p = v.position;
        gpu.boundsMin = {std::min(gpu.boundsMin.x, p[0]), std::min(gpu.boundsMin.y, p[1]), std::min(gpu.boundsMin.z, p[2])};
        gpu.boundsMax = {std::max(gpu.boundsMax.x, p[0]), std::max(gpu.boundsMax.y, p[1]), std::max(gpu.boundsMax.z, p[2])};
    }
    gpu.bytes = vbytes + ibytes + sbytes;
    gpu.serial = ++meshSerial_;
    meshBytes_ += gpu.bytes;
    ++meshCount_;
    MeshHandle handle = static_cast<MeshHandle>(meshes_.size());
    if (!freeMeshes_.empty() && freeMeshes_.front().frame + kMeshHandleFrames < ctx_->frameNumber()) {
        handle = freeMeshes_.front().mesh;
        freeMeshes_.pop_front();
        meshes_[handle] = std::move(gpu);
    } else {
        meshes_.push_back(std::move(gpu));
        meshUsed_.push_back(0);
    }
    meshUsed_[handle] = meshClock_;
    return handle;
}

void GpuResources::dropMesh(MeshHandle mesh) {
    GpuMesh& m = meshes_[mesh];
    releaseMeshBuffers(m);
    if (m.skinSet) {
        std::shared_ptr<std::vector<rhi::ResourceSetPool>> pools = skinMeshPools_;
        const rhi::ResourceSetPool pool = m.skinPool;
        rhi::Device* device = ctx_;
        rhi::ResourceSet set = m.skinSet;
        ctx_->defer([pools, pool, device, set] {
            if (pools && !pools->empty()) device->freeSet(pool, set);  // (empty: shut down, the pools are gone)
        });
    }
    meshBytes_ -= m.bytes;
    --meshCount_;
    m = GpuMesh{};  // (no indices: an item that still has the handle draws the placeholder)
    freeMeshes_.push_back({mesh, ctx_->frameNumber()});
}

void GpuResources::freeUnusedMeshes(std::span<const DrawItem> items) {
    const auto now = std::chrono::steady_clock::now();
    if (meshFrame_.time_since_epoch().count()) meshTime_ += std::min(std::chrono::duration<float>(now - meshFrame_).count(), kMeshTick);
    meshFrame_ = now;
    if (meshTime_ >= kMeshTick) {
        meshTime_ = 0.0f;
        ++meshClock_;
    }
    for (const DrawItem& item : items) useMesh(item.mesh);
    constexpr uint32_t kSweep = 5;  // (twice a second)
    if (meshMemory_ == 0 || meshBytes_ <= meshMemory_ || meshClock_ - meshesSwept_ < kSweep) return;
    ME_PROFILE_SCOPE("Assets: drop unused meshes");
    meshesSwept_ = meshClock_;
    const uint32_t keep = static_cast<uint32_t>(std::max(meshKeepSeconds_, 0.0f) / kMeshTick) + 1;  // (a tick that has just begun is no tick)
    std::vector<MeshHandle> unused;
    for (MeshHandle h = 1; h < meshes_.size(); ++h)
        if (meshClock_ - meshUsed_[h] > keep && meshes_[h].asset && h != errorMesh_) unused.push_back(h);
    std::sort(unused.begin(), unused.end(), [this](MeshHandle a, MeshHandle b) { return meshUsed_[a] < meshUsed_[b]; });
    for (const MeshHandle h : unused) {
        if (meshBytes_ <= meshMemory_) break;
        byAsset_.erase(meshes_[h].asset);
        dropMesh(h);
        ++meshesDropped_;
    }
}

rhi::ResourceSet GpuResources::allocateSkinSet(rhi::ResourceSetPool& pool) {
    if (!skinMeshPools_) return {};
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (rhi::ResourceSetPool p : *skinMeshPools_)
            if (const rhi::ResourceSet set = ctx_->allocateSet(p, skinMeshLayout_)) {
                pool = p;
                return set;
            }
        if (attempt > 0) break;
        const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kSkinSetsPerPool * 2};
        const rhi::ResourceSetPool added = ctx_->createSetPool(kSkinSetsPerPool, std::span<const rhi::PoolSize>(&size, 1), true);
        if (!added) break;
        skinMeshPools_->push_back(added);
    }
    return {};
}

MeshHandle GpuResources::addMesh(const MeshData& mesh) { return upload(mesh); }

// ================================================================================== loading in the background

void GpuResources::setAsyncLoading(bool on) {
    if (on == (async_ != nullptr)) return;
    if (on) async_ = std::make_unique<AsyncLoads>();
    else async_.reset();
}

GpuResources::ManagedLoads& GpuResources::managedLoads() {
    if (!managedLoads_) managedLoads_ = std::make_unique<ManagedLoads>();
    return *managedLoads_;
}

// The project's meshes and textures come from the AssetManager (see AssetLoader::project).
bool GpuResources::managedAssets() const { return assetLoader_.project && assetLoader_.project == activeAssets(); }

size_t GpuResources::loadingAssets() const {
    return (async_ ? async_->meshTickets.size() + async_->textureTickets.size() : 0) +
           (managedLoads_ ? managedLoads_->meshes.size() + managedLoads_->textures.size() + managedLoads_->files.size() : 0);
}

void GpuResources::uploadLoaded(bool& meshes, bool& textures) {
    ME_PROFILE_SCOPE("Assets: upload loaded");
    followRuntimeMeshes();
    if (managedLoads_ && !managedLoads_->gone.empty()) {
        const auto old = std::chrono::steady_clock::now() - std::chrono::milliseconds(500);
        std::erase_if(managedLoads_->gone, [&](const auto& g) {
            if (g.second > old) return false;
            dropMesh(g.first);
            return true;
        });
    }
    if (arena_) arena_->trim();
    static const perf::MetricId uploads = perf::metric("Assets: time uploading", perf::Unit::Milliseconds, perf::Kind::Time, "Assets");
    perf::Measure measure(uploads);
    const bool queued = async_ && !(async_->meshTickets.empty() && async_->textureTickets.empty());
    const bool managed = managedLoads_ && !(managedLoads_->meshes.empty() && managedLoads_->textures.empty() && managedLoads_->files.empty());
    if (!queued && !managed) return;
    ME_PROFILE_SCOPE("Renderer: background loads");
    const auto start = std::chrono::steady_clock::now();
    const auto budget = std::chrono::milliseconds(4);  // uploads per call (the scene view and the game view each call)
    if (managed) {  // what the AssetManager has read meanwhile
        bool spent = false;
        for (auto it = managedLoads_->meshes.begin(); it != managedLoads_->meshes.end() && !spent;) {
            if (it->second.state() == AssetState::Loading) {
                ++it;
                continue;
            }
            const uint64_t id = it->first;
            const std::shared_ptr<const MeshData> mesh = it->second.get();
            it = managedLoads_->meshes.erase(it);
            placeMesh(id, mesh.get());
            meshes = true;
            spent = std::chrono::steady_clock::now() - start > budget;
        }
        for (auto it = managedLoads_->textures.begin(); it != managedLoads_->textures.end() && !spent;) {
            if (it->second.state() == AssetState::Loading) {
                ++it;
                continue;
            }
            const uint64_t id = it->first;
            const std::shared_ptr<const TextureData> texture = it->second.get();
            it = managedLoads_->textures.erase(it);
            texturesByAsset_[id] = texture && !texture->mips.empty() ? storeTexture(*texture, id) : 0;
            changedTextures_.push_back(id);
            textures = true;
            spent = std::chrono::steady_clock::now() - start > budget;
        }
        for (auto it = managedLoads_->files.begin(); it != managedLoads_->files.end() && !spent;) {
            if (it->second.state() == AssetState::Loading) {
                ++it;
                continue;
            }
            const uint64_t id = it->first;
            const std::shared_ptr<const TextureFile> file = it->second.get();
            it = managedLoads_->files.erase(it);
            if (file && file->levels == 0) {
                managedLoads_->wholeTextures.insert(id);
                loadWholeTexture(id);
                continue;
            }
            texturesByAsset_[id] = file ? placeTextureFile(id, file) : 0;
            changedTextures_.push_back(id);
            textures = true;
            spent = std::chrono::steady_clock::now() - start > budget;
        }
    }
    while (queued) {
        AsyncLoads::Done d;
        {
            std::lock_guard lock(async_->mutex);
            if (async_->done.empty()) break;
            d = std::move(async_->done.front());
            async_->done.pop_front();
        }
        auto& tickets = d.texture ? async_->textureTickets : async_->meshTickets;
        auto it = tickets.find(d.id);
        if (it == tickets.end() || it->second != d.ticket) continue;  // invalidated meanwhile
        tickets.erase(it);
        if (d.texture) {
            texturesByAsset_[d.id] = d.ok ? storeTexture(d.tex, d.id) : 0;
            changedTextures_.push_back(d.id);
            textures = true;
        } else {
            placeMesh(d.id, d.ok ? &d.mesh : nullptr);
            meshes = true;
        }
        if (std::chrono::steady_clock::now() - start > budget) break;
    }
}

void SceneRenderer::applyAsyncLoads(rhi::CommandList& cmd) {
    bool meshes = false, textures = false;
    uploadLoaded(meshes, textures);
    if (meshes) clearShadowCaches();  // cached shadows were drawn without the new meshes
    if (meshes || textures) texturesArrived_ = true;
    planTextures();
    streamTextures(cmd);
    // the materials that show them point at the defaults, or at the image before
    std::sort(changedTextures_.begin(), changedTextures_.end());
    bool clipped = false;
    for (GpuMaterial& m : materials_) {
        if (changedTextures_.empty()) break;
        if (!m.alive || m.dirty) continue;
        if (std::none_of(m.textureIds.begin(), m.textureIds.end(),
                         [this](uint64_t id) { return id && std::binary_search(changedTextures_.begin(), changedTextures_.end(), id); }))
            continue;
        m.dirty = true;
        clipped |= m.shader < shaders_.size() && shaders_[m.shader].meta && shaders_[m.shader].meta->state.clips();
    }
    changedTextures_.clear();
    shadowsBlurred_ |= clipped;
    // shadows kept from before have the holes of the textures of then; made again once, when nothing gets sharper any more
    if (shadowsBlurred_ && (!streamer_ || streamer_->stats().waiting == 0)) {
        shadowsBlurred_ = false;
        clearShadowCaches();
    }
}

MeshHandle GpuResources::meshFailed(uint64_t assetId) {
    auto [it, inserted] = meshErrors_.try_emplace(assetId, "the model is not imported or its mesh file cannot be read");
    if (inserted) logWarn("mesh {}: {} (drawn as the error mesh)", AssetDatabase::idToString(assetId), it->second);
    return errorMesh_;
}

std::string GpuResources::meshError(uint64_t assetId) const {
    if (assetId == 0) return "no mesh";
    auto it = meshErrors_.find(assetId);
    return it == meshErrors_.end() ? std::string() : it->second;
}

namespace {
// Which content a mesh made by code has: 0 when there is none (yet, or any more).
uint64_t runtimeRevision(uint64_t assetId) {
    if (isRuntimeMesh(assetId)) return RuntimeMeshes::instance().drawnRevision(assetId);
    return hasRuntimeMesh(assetId) ? 1 : 0;  // addRuntimeMesh: one content for good
}
}  // namespace

void GpuResources::placeMesh(uint64_t assetId, const MeshData* mesh) {
    const auto it = byAsset_.find(assetId);
    const MeshHandle old = it != byAsset_.end() && it->second != kMeshNone && it->second != errorMesh_ ? it->second : 0;
    MeshHandle handle = mesh && !mesh->indices.empty() ? upload(*mesh) : 0;
    if (handle) {
        if (old) {  // the new content under the old handle: items of this frame name it
            std::swap(meshes_[old], meshes_[handle]);
            dropMesh(handle);
            useMesh(old);
            handle = old;
        }
        meshes_[handle].asset = assetId;
        publishBlendShapes(assetId, meshes_[handle].shapes ? meshes_[handle].shapes->set : nullptr);
    } else if (mesh && mesh->indices.empty()) {
        handle = kMeshNone;  // read but empty: an animation-only model, nothing to draw
    } else if (isRuntimeMesh(assetId) && runtimeRevision(assetId) == 0) {
        return;  // removed while it was read
    } else {
        handle = meshFailed(assetId);
    }
    byAsset_[assetId] = handle;
}

void GpuResources::followRuntimeMeshes() {
    if (!managedLoads_ || managedLoads_->runtime.empty()) return;
    const uint64_t generation = RuntimeMeshes::instance().generation();
    if (managedLoads_->runtimeGeneration == generation) return;
    managedLoads_->runtimeGeneration = generation;
    for (auto it = managedLoads_->runtime.begin(); it != managedLoads_->runtime.end();) {
        const uint64_t id = it->first, revision = runtimeRevision(id);
        if (revision == it->second) {
            ++it;
            continue;
        }
        managedLoads_->meshes.erase(id);  // a read of the old content on its way
        if (async_) async_->meshTickets.erase(id);
        if (revision == 0) {
            if (const auto known = byAsset_.find(id); known != byAsset_.end()) {
                if (known->second != 0 && known->second != kMeshNone && known->second != errorMesh_) {
                    meshes_[known->second].asset = 0;  // (freeUnusedMeshes() leaves it to this list)
                    managedLoads_->gone.emplace_back(known->second, std::chrono::steady_clock::now());
                }
                byAsset_.erase(known);
            }
            meshErrors_.erase(id);
            it = managedLoads_->runtime.erase(it);
            continue;
        }
        it->second = revision;
        ++it;
        if (!byAsset_.contains(id)) continue;  // meshFor() asks for it
        if (managedAssets()) {
            registerRenderingAssetLoaders();
            managedLoads_->meshes[id] = async_ ? AssetManager::instance().load<MeshData>(id) : AssetManager::instance().loadNow<MeshData>(id);
        } else if (loader_ && async_) {
            async_->request(false, id, loader_, {});
        } else if (MeshData data; loader_ && loader_(id, data)) {
            placeMesh(id, &data);
        }
    }
}

MeshHandle GpuResources::meshFor(uint64_t assetId) {
    if (assetId == 0) return kMeshNone;  // "none": nothing is drawn
    followRuntimeMeshes();
    auto it = byAsset_.find(assetId);
    if (it != byAsset_.end()) {
        useMesh(it->second);
        return it->second;
    }
    const uint64_t revision = runtimeRevision(assetId);
    if (revision) managedLoads().runtime[assetId] = revision;
    else if (isRuntimeMesh(assetId)) return kMeshLoading;  // game code has not made it yet
    MeshHandle handle = 0;
    MeshData data;
    const bool builtin = builtinMesh(assetId, data);
    if (!builtin && managedAssets()) {
        // the project's mesh: the AssetManager reads it (once for every renderer of the process)
        if (managedLoads_ && managedLoads_->meshes.contains(assetId)) return kMeshLoading;  // uploaded by applyAsyncLoads()
        registerRenderingAssetLoaders();
        AssetManager& manager = AssetManager::instance();
        const AssetRef<MeshData> ref = async_ ? manager.load<MeshData>(assetId) : manager.loadNow<MeshData>(assetId);
        if (ref.state() == AssetState::Loading) {
            managedLoads().meshes[assetId] = ref;
            return kMeshLoading;
        }
        const std::shared_ptr<const MeshData> mesh = ref.get();
        if (mesh && !mesh->indices.empty()) handle = upload(*mesh);
        else if (mesh) handle = kMeshNone;  // read but empty: an animation-only model (Mixamo "without skin"), nothing to draw
    } else if (!builtin && async_ && loader_) {
        async_->request(false, assetId, loader_, {});
        return kMeshLoading;
    } else if (builtin) {
        handle = upload(data);
    } else if (loader_ && loader_(assetId, data)) {
        handle = data.indices.empty() ? kMeshNone : upload(data);
    }
    if (handle == kMeshNone) {
        byAsset_[assetId] = kMeshNone;
        return kMeshNone;
    }
    if (handle) {
        meshes_[handle].asset = assetId;
        publishBlendShapes(assetId, meshes_[handle].shapes ? meshes_[handle].shapes->set : nullptr);
    }
    else handle = meshFailed(assetId);
    byAsset_[assetId] = handle;  // the error mesh is cached too: no retry every frame until invalidated
    return handle;
}

void GpuResources::invalidateMesh(uint64_t assetId) {
    if (async_) async_->meshTickets.erase(assetId);  // a read on its way is dropped
    if (managedLoads_) managedLoads_->meshes.erase(assetId);
    if (managedAssets()) AssetManager::instance().invalidate<MeshData>(assetId);  // the file is read again
    meshErrors_.erase(assetId);
    auto it = byAsset_.find(assetId);
    if (it == byAsset_.end()) return;
    if (it->second != 0 && it->second != errorMesh_ && it->second != kMeshNone) dropMesh(it->second);
    byAsset_.erase(it);
}

void GpuResources::invalidateAllMeshes() {
    std::vector<uint64_t> ids;
    for (auto& [id, h] : byAsset_) ids.push_back(id);
    for (uint64_t id : ids) invalidateMesh(id);
}

const std::vector<SubMesh>& GpuResources::submeshes(MeshHandle mesh) const {
    static const std::vector<SubMesh> none;
    return mesh < meshes_.size() && meshes_[mesh].indexCount ? meshes_[mesh].submeshes : none;
}

GpuResources::IndexRange GpuResources::itemIndices(const DrawItem& item, uint32_t lod) const {
    const bool known = item.mesh < meshes_.size() && meshes_[item.mesh].indexCount;
    const GpuMesh& mesh = meshes_[known ? item.mesh : 0];
    const bool part = known && item.indexCount > 0 && uint64_t{item.firstIndex} + item.indexCount <= mesh.indexCount;
    if (known && lod > 0 && lod <= mesh.lods.size()) {
        const GpuMesh::Lod& copy = mesh.lods[lod - 1];
        if (!part) return copy.indices;
        for (size_t p = 0; p < mesh.submeshes.size() && p < copy.parts.size(); ++p)
            if (mesh.submeshes[p].firstIndex == item.firstIndex && mesh.submeshes[p].indexCount == item.indexCount) return copy.parts[p];
        // (a range that is no part of the mesh: only the full mesh has it)
    }
    if (part) return {item.firstIndex, item.indexCount};
    return {0, mesh.indexCount};
}

bool GpuResources::meshBuffers(MeshHandle mesh, MeshBuffers& out) const {
    if (mesh >= meshes_.size()) return false;
    const GpuMesh& m = meshes_[mesh];
    out = {meshVertices(m), meshIndices(m), m.vertexCount, m.indexCount, m.firstVertex, m.firstIndex};
    return true;
}

void GpuResources::meshBounds(MeshHandle mesh, Vec3& mn, Vec3& mx) const {
    if (mesh >= meshes_.size()) mesh = 0;
    mn = meshes_.empty() ? Vec3{-0.5f, 0, -0.5f} : meshes_[mesh].boundsMin;
    mx = meshes_.empty() ? Vec3{0.5f, 1, 0.5f} : meshes_[mesh].boundsMax;
}

// ================================================================================== textures

TextureHandle GpuResources::uploadTexture(const TextureData& data, uint64_t asset) {
    if (!data.flat()) {
        logError("texture {}: layers and cube maps cannot be used as a material's texture", AssetDatabase::idToString(asset));
        return 0;
    }
    GpuTexture tex;
    tex.width = data.width;
    tex.height = data.height;
    tex.asset = asset;
    tex.lightProfile = data.lightProfile;
    tex.image.image = createTexture(*ctx_, data, "Texture", rhi::texture_usage::TransferSrc);
    if (!tex.image.image) return 0;
    rhi::ViewDesc vd;
    vd.mipCount = static_cast<uint32_t>(data.mips.size());
    tex.image.view = ctx_->createView(tex.image.image, vd);
    if (!tex.image.view) {
        destroyImageLater(tex.image);
        return 0;
    }
    tex.serial = ++textureSerial_;
    tex.bytes = data.bytes();
    textureBytes_ += tex.bytes;
    textures_.push_back(tex);
    return static_cast<TextureHandle>(textures_.size() - 1);
}

void GpuResources::destroyTexture(GpuTexture& texture) {
    if (textureTable_ && texture.serial) textureTable_->forget(texture.serial);
    destroyImageLater(texture.image);
    textureBytes_ -= texture.bytes;
    texture = GpuTexture{};
}

TextureHandle GpuResources::storeTexture(const TextureData& data, uint64_t assetId) {
    // reuse a free slot (a texture dropped after re-import)
    for (TextureHandle i = 4; i < textures_.size(); ++i)
        if (!textures_[i].image.image) {
            TextureHandle fresh = uploadTexture(data, assetId);
            if (!fresh) return 0;
            textures_[i] = textures_[fresh];
            textures_.pop_back();
            return i;
        }
    return uploadTexture(data, assetId);
}

bool GpuResources::renderTextureSize(uint64_t assetId, uint32_t& width, uint32_t& height) const {
    if (assetId == 0) return false;
    if (auto it = definedRenderTextures_.find(assetId); it != definedRenderTextures_.end()) {
        width = it->second.first;
        height = it->second.second;
        return true;
    }
    const std::shared_ptr<const RenderTextureAsset> asset = renderTextureAsset(assetId);
    if (!asset) return false;
    width = asset->width;
    height = asset->height;
    return true;
}

void GpuResources::defineRenderTexture(uint64_t assetId, uint32_t width, uint32_t height) {
    if (assetId == 0) return;
    definedRenderTextures_[assetId] = {std::clamp(width, RenderTextureAsset::kMinSize, RenderTextureAsset::kMaxSize),
                                       std::clamp(height, RenderTextureAsset::kMinSize, RenderTextureAsset::kMaxSize)};
}

TextureHandle GpuResources::createRenderTexture(uint64_t assetId, uint32_t width, uint32_t height, TextureHandle slot) {
    GpuTexture tex;
    tex.width = width;
    tex.height = height;
    tex.asset = assetId;
    tex.renderTexture = true;
    tex.serial = ++textureSerial_;
    // sRGB: the cameras' pictures are sRGB-encoded RGBA8 (the copy keeps the bytes), materials read linear colors
    if (!createImage(tex.image, "Render Texture", rhi::Format::RGBA8Srgb, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc, rhi::aspect::Color,
                     width, height)) {
        logError("render texture {}: cannot create a {}x{} image", AssetDatabase::idToString(assetId), width, height);
        destroyImageLater(tex.image);
        return 0;
    }
    rhi::Texture image = tex.image.image;
    ctx_->immediate([image](rhi::CommandList& cmd) {  // black until a camera draws
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear,
                          rhi::access::TransferWrite);
        cmd.clearColor(image, rhi::Layout::TransferDst, black);
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                          rhi::access::TransferWrite, rhi::stage::VertexShader | rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    });
    if (slot >= 4 && slot < textures_.size()) {
        destroyTexture(textures_[slot]);
        textures_[slot] = tex;
        return slot;
    }
    for (TextureHandle i = 4; i < textures_.size(); ++i)
        if (!textures_[i].image.image) {
            textures_[i] = tex;
            return i;
        }
    textures_.push_back(tex);
    return static_cast<TextureHandle>(textures_.size() - 1);
}

TextureHandle GpuResources::textureFor(uint64_t assetId) {
    if (assetId == 0) return 0;
    auto it = texturesByAsset_.find(assetId);
    if (it != texturesByAsset_.end()) return it->second;
    if (uint32_t width = 0, height = 0; renderTextureSize(assetId, width, height)) {  // drawn by cameras, not read from a file
        const TextureHandle handle = createRenderTexture(assetId, width, height);
        texturesByAsset_[assetId] = handle;
        return handle;
    }
    if (managedAssets()) {
        // the project's texture: the AssetManager reads it (once for every renderer of the process)
        if (managedLoads_ && (managedLoads_->textures.contains(assetId) || managedLoads_->files.contains(assetId))) return 0;  // uploaded by applyAsyncLoads()
        if (!streamer_ || (managedLoads_ && managedLoads_->wholeTextures.contains(assetId))) return loadWholeTexture(assetId);
        registerRenderingAssetLoaders();
        AssetManager& manager = AssetManager::instance();
        const AssetRef<TextureFile> ref = async_ ? manager.load<TextureFile>(assetId) : manager.loadNow<TextureFile>(assetId);
        if (ref.state() == AssetState::Loading) {
            managedLoads().files[assetId] = ref;
            return 0;
        }
        const std::shared_ptr<const TextureFile> file = ref.get();
        if (file && file->levels == 0) {
            managedLoads().wholeTextures.insert(assetId);
            return loadWholeTexture(assetId);
        }
        const TextureHandle stored = file ? placeTextureFile(assetId, file) : 0;
        texturesByAsset_[assetId] = stored;
        return stored;
    }
    if (async_ && assetLoader_.texture) {  // read in the background: the default until it is there
        async_->request(true, assetId, {}, assetLoader_.texture);
        return 0;
    }
    TextureHandle handle = 0;
    TextureData data;
    if (assetLoader_.texture && assetLoader_.texture(assetId, data) && !data.mips.empty()) handle = storeTexture(data, assetId);
    texturesByAsset_[assetId] = handle;
    return handle;
}

uint64_t GpuResources::firstTextureSerial() {
    static std::atomic<uint64_t> renderers{0};
    return renderers.fetch_add(1) << 40;
}

uint64_t GpuResources::textureSerial(uint64_t assetId) {
    const TextureHandle t = textureFor(assetId);
    return t == 0 || t >= textures_.size() ? 0 : textures_[t].serial;
}

bool GpuResources::lightProfile(uint64_t assetId) {
    const TextureHandle t = textureFor(assetId);
    return t != 0 && t < textures_.size() && textures_[t].lightProfile;
}

TextureHandle GpuResources::loadWholeTexture(uint64_t assetId) {
    registerRenderingAssetLoaders();
    AssetManager& manager = AssetManager::instance();
    const AssetRef<TextureData> ref = async_ ? manager.load<TextureData>(assetId) : manager.loadNow<TextureData>(assetId);
    if (ref.state() == AssetState::Loading) {
        managedLoads().textures[assetId] = ref;
        return 0;
    }
    const std::shared_ptr<const TextureData> texture = ref.get();
    const TextureHandle stored = texture && !texture->mips.empty() ? storeTexture(*texture, assetId) : 0;
    texturesByAsset_[assetId] = stored;
    changedTextures_.push_back(assetId);
    return stored;
}

TextureHandle GpuResources::placeTextureFile(uint64_t assetId, const std::shared_ptr<const TextureFile>& file) {
    const TextureHandle t = storeTexture(file->tail, assetId);
    if (!t || file->tailLevel == 0 || !streamer_) return t;
    GpuTexture& texture = textures_[t];
    texture.width = file->width;  // materials are told the whole texture's size
    texture.height = file->height;
    textureBytes_ -= texture.bytes;
    texture.bytes = 0;
    streamer_->add(assetId, file, texture.image.image);
    texturesArrived_ = true;
    return t;
}

void GpuResources::loadRestNow(uint64_t assetId, TextureHandle texture) {
    TextureData data;
    std::string error;
    if (!readTextureLevels(*streamer_->file(assetId), data, &error)) {
        logWarn("texture {}: {}", AssetDatabase::idToString(assetId), error);
        streamer_->remove(assetId);  // (it stays as it is)
        return;
    }
    const TextureHandle whole = uploadTexture(data, assetId);
    if (!whole) return;
    streamer_->replaceWhole(assetId);
    std::swap(textures_[texture], textures_[whole]);
    destroyTexture(textures_[whole]);  // (once the GPU is done with it: materials of this frame may show it)
    if (whole + 1 == textures_.size()) textures_.pop_back();
    changedTextures_.push_back(assetId);
}

void GpuResources::streamTextures(rhi::CommandList& cmd) {
    if (!streamer_) return;
    streamer_->settings.memory = uint64_t{textureStreaming_.memoryMB} << 20;
    streamer_->settings.uploadPerFrame = uint64_t{std::max(textureStreaming_.uploadMB, 1u)} << 20;
    streamer_->update(cmd, [this](uint64_t asset, rhi::Texture image, uint32_t, bool) {
        const auto it = texturesByAsset_.find(asset);
        if (it == texturesByAsset_.end() || it->second < 4) return ctx_->destroyTexture(image);
        GpuTexture& t = textures_[it->second];
        if (textureTable_) textureTable_->forget(t.serial);
        destroyImageLater(t.image);
        t.image.image = image;
        t.image.view = ctx_->createView(image, {});
        t.serial = ++textureSerial_;
        changedTextures_.push_back(asset);
    });
}

GpuResources::TextureStreamingStats GpuResources::textureStreamingStats() const {
    TextureStreamingStats r;
    r.bytes = textureBytes_;
    if (!streamer_) return r;
    const TextureStreamer::Stats s = streamer_->stats();
    r.textures = s.textures;
    r.waiting = s.waiting;
    r.bytes += s.bytes;
    r.wanted = textureBytes_ + s.wanted;
    r.uploaded = s.uploaded;
    r.loss = s.loss;
    return r;
}

uint32_t GpuResources::textureLevel(uint64_t assetId) const { return streamer_ ? streamer_->firstLevel(assetId) : 0; }

bool GpuResources::textureLoading(uint64_t assetId) const {
    if (assetId == 0) return false;
    const auto it = texturesByAsset_.find(assetId);
    if (it == texturesByAsset_.end()) return true;
    return it->second != 0 && streamer_ && streamer_->contains(assetId);  // (its first levels are there, others were asked for)
}

rhi::TextureView GpuResources::textureView(uint64_t assetId, uint32_t* width, uint32_t* height) {
    const TextureHandle t = textureFor(assetId);
    if (t == 0 || t >= textures_.size()) return {};
    if (streamer_ && streamer_->contains(assetId) && !streamer_->require(assetId, UINT32_MAX, true)) {
        if (async_) return {};
        loadRestNow(assetId, t);
    }
    if (width) *width = textures_[t].width;
    if (height) *height = textures_[t].height;
    return textures_[t].image.view;
}

rhi::TextureView GpuResources::textureAtLeast(uint64_t assetId, uint32_t side, uint32_t* width, uint32_t* height) {
    const TextureHandle t = textureFor(assetId);
    if (t == 0 || t >= textures_.size()) return {};
    uint32_t level = 0;
    if (streamer_ && streamer_->contains(assetId)) {
        if (!streamer_->require(assetId, side)) return {};
        level = streamer_->firstLevel(assetId);
    }
    if (width) *width = std::max(textures_[t].width >> level, 1u);
    if (height) *height = std::max(textures_[t].height >> level, 1u);
    return textures_[t].image.view;
}

bool GpuResources::createSamplers(float mipBias) {
    auto at = std::find_if(samplerSets_.begin(), samplerSets_.end(), [&](const auto& set) { return set.first == mipBias; });
    if (at == samplerSets_.end()) {
        std::array<rhi::Sampler, 9> set{};
        for (int f = 0; f < 3; ++f)
            for (int w = 0; w < 3; ++w) {
                rhi::SamplerDesc si;
                si.magFilter = f == 0 ? rhi::Filter::Nearest : rhi::Filter::Linear;
                si.minFilter = si.magFilter;
                si.mipmapMode = f == 2 ? rhi::MipmapMode::Linear : rhi::MipmapMode::Nearest;
                const rhi::AddressMode mode = w == 0   ? rhi::AddressMode::Repeat
                                              : w == 1 ? rhi::AddressMode::ClampToEdge
                                                       : rhi::AddressMode::MirroredRepeat;
                si.addressU = si.addressV = si.addressW = mode;
                si.mipLodBias = mipBias;
                rhi::Sampler& s = set[static_cast<size_t>(f * 3 + w)];
                s = ctx_->createSampler(si);
                if (s) continue;
                for (rhi::Sampler made : set)
                    if (made) ctx_->destroySampler(made);
                return false;
            }
        samplerSets_.emplace_back(mipBias, set);
        at = samplerSets_.end() - 1;
    }
    for (int f = 0; f < 3; ++f)
        for (int w = 0; w < 3; ++w) samplers_[f][w] = at->second[static_cast<size_t>(f * 3 + w)];
    mipBias_ = mipBias;
    return true;
}

rhi::Sampler GpuResources::samplerFor(SamplerFilter filter, SamplerWrap wrap) const {
    return samplers_[std::min<int>(static_cast<int>(filter), 2)][std::min<int>(static_cast<int>(wrap), 2)];
}

// ================================================================================== shaders & materials

ShaderHandle PipelineCache::shaderFor(uint64_t assetId, std::string* error, bool background) {
    auto it = shadersByAsset_.find(assetId);
    if (it != shadersByAsset_.end()) return it->second;
    auto meta = std::make_shared<CompiledShader>();
    ShaderHandle handle = 0;
    if (!assetLoader_.shader || !assetLoader_.shader(assetId, *meta)) {
        if (error) *error = "the shader graph is not compiled (open it and fix its errors, or reimport it)";
    } else if (ctx_->caps().backend == rhi::Backend::WebGPU && !meta->useWebGpuStages()) {
        if (error) *error = "the shader graph was compiled without its WebGPU stages (reimport it)";
    } else if (ctx_->caps().backend != rhi::Backend::WebGPU && ctx_->caps().tier == rhi::Tier::Compat && !meta->useCompatStages()) {
        if (error) *error = "the shader graph was compiled without the Compat tier's stages (reimport it)";
    } else if (static_cast<void>(textureTable_ && meta->useTextureTable()); rhi::Pipeline pipeline = createShaderPipeline(*meta, error, kNoShader, assetId, background)) {
        GpuShader s;
        s.meta = meta;
        s.pipeline = pipeline;
        s.asset = assetId;
        s.alive = true;
        recordRecipe(s, PipelineRecipe::Kind::Main, kHdrFormat, kDepthFormat, -1, -1, -1, 1);
        handle = static_cast<ShaderHandle>(shaders_.size());
        for (ShaderHandle i = 1; i < shaders_.size(); ++i)
            if (!shaders_[i].alive && !shaders_[i].pipeline) {
                handle = i;
                break;
            }
        if (handle == shaders_.size()) shaders_.push_back(s);
        else shaders_[handle] = s;
    }
    shadersByAsset_[assetId] = handle;  // 0 = failed (cached until invalidated)
    return handle;
}

ShaderHandle PipelineCache::createShader(const CompiledShader& source, std::string* error) {
    // the stages of this device's tier (a visual effect's shaders arrive with them chosen already)
    auto meta = std::make_shared<CompiledShader>(source);
    if (ctx_->caps().backend == rhi::Backend::WebGPU) {
        if (!meta->wgslVertex.empty()) meta->useWebGpuStages();
    } else if (ctx_->caps().tier == rhi::Tier::Compat && !meta->compatVertexSpirv.empty()) {
        meta->useCompatStages();
    }
    if (textureTable_) meta->useTextureTable();
    rhi::Pipeline pipeline = createShaderPipeline(*meta, error);
    if (!pipeline) return 0;
    GpuShader s;
    s.meta = std::move(meta);
    s.pipeline = pipeline;
    s.alive = true;
    for (ShaderHandle i = 1; i < shaders_.size(); ++i)
        if (!shaders_[i].alive && !shaders_[i].pipeline) {
            shaders_[i] = s;
            return i;
        }
    shaders_.push_back(s);
    return static_cast<ShaderHandle>(shaders_.size() - 1);
}

ShaderHandle PipelineCache::flatFormOf(ShaderHandle handle, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive || !shaders_[handle].meta->state.silhouettes) return handle;
    if (const ShaderHandle flat = shaders_[handle].flat) return flat;
    auto meta = std::make_shared<CompiledShader>(*shaders_[handle].meta);
    meta->state.silhouettes = false;
    // (WebGPU's stages have no such constant: they ask the frame and the material, with the pixels they would have cut)
    for (std::vector<uint32_t>* code : {&meta->fragmentSpirv, &meta->shadowSpirv, &meta->gbufferSpirv}) *code = withConstant(std::move(*code), kSilhouettesConstant, false);
    std::string error;
    const rhi::Pipeline pipeline = createShaderPipeline(*meta, &error, kNoShader, shaders_[handle].asset, background);
    if (!pipeline) {
        logWarn("shader '{}' without silhouettes: {}", meta->name, error);
        return handle;
    }
    GpuShader s;
    s.meta = std::move(meta);
    s.pipeline = pipeline;
    s.asset = shaders_[handle].asset;
    s.alive = true;
    const ShaderHandle flat = static_cast<ShaderHandle>(shaders_.size());
    shaders_.push_back(std::move(s));
    shaders_[handle].flat = flat;
    return flat;
}

void MaterialSystem::chooseForm(GpuMaterial& m) {
    m.shader = m.base;
    if (m.base >= shaders_.size() || !shaders_[m.base].meta || !shaders_[m.base].meta->state.silhouettes) return;
    bool on = silhouettes_;
    if (const ShaderProperty* p = shaders_[m.base].meta->find(kSilhouettesReference)) {
        const auto own = m.values.values.find(kSilhouettesReference);
        on &= (own != m.values.values.end() ? own->second : p->value)[0] != 0.0f;
    }
    if (!on) m.shader = flatFormOf(m.base, ctx_->pipelinePhase() == rhi::PipelinePhase::Gameplay && (m.missingPipeline == 2 || (m.missingPipeline == 0 && missingPolicy_ == MissingPipelinePolicy::SkipUntilReady)));
}

bool MaterialSystem::useSilhouettes(bool on) {
    if (on == silhouettes_) return false;
    silhouettes_ = on;
    if (!ctx_) return false;
    for (GpuMaterial& m : materials_) {
        if (!m.alive) continue;
        const ShaderHandle before = m.shader;
        chooseForm(m);
        if (m.shader != before) m.dirty = true;
    }
    return true;
}

void MaterialSystem::destroyShader(ShaderHandle handle) {
    if (handle == 0 || handle >= shaders_.size() || !shaders_[handle].alive) return;
    if (const ShaderHandle flat = std::exchange(shaders_[handle].flat, 0)) destroyShader(flat);
    GpuShader& s = shaders_[handle];
    rhi::Device& device = *ctx_;
    rhi::Pipeline pipeline = s.pipeline;
    if (pipeline) device.destroyPipeline(pipeline);
    rhi::Pipeline shadowPipeline = s.shadowPipeline;
    if (shadowPipeline) device.destroyPipeline(shadowPipeline);
    for (rhi::Pipeline prepassPipeline : s.prepassPipeline)
        if (prepassPipeline) device.destroyPipeline(prepassPipeline);
    for (rhi::Pipeline p : s.depthPipeline)
        if (p) device.destroyPipeline(p);
    for (rhi::Pipeline p : s.lightPipeline)
        if (p) device.destroyPipeline(p);
    for (rhi::Pipeline p : s.gbufferPipeline)
        if (p) device.destroyPipeline(p);
    for (const PipelineVariant& v : s.variants)
        if (rhi::Pipeline p = v.pipeline) device.destroyPipeline(p);
    s.lean.destroy(device);
    s = GpuShader{};
    // materials still pointing at it fall back to the default shader
    for (GpuMaterial& m : materials_)
        if (m.alive && (m.shader == handle || m.base == handle)) {
            if (m.base == handle) m.base = 0;
            m.shader = m.base;
            m.dirty = true;
        }
}

MaterialHandle MaterialSystem::allocMaterial() {
    for (MaterialHandle i = 1; i < materials_.size(); ++i)
        if (!materials_[i].alive && !materials_[i].textures) return i;
    materials_.emplace_back();
    return static_cast<MaterialHandle>(materials_.size() - 1);
}

MaterialHandle MaterialSystem::materialFor(uint64_t assetId) {
    if (!ctx_) return 0;
    if (assetId == static_cast<uint64_t>(BuiltinMaterial::DefaultLit)) return 0;  // the default material (its parts: their own)
    if (assetId == 0) return errorMaterial_;                                       // "none": visibly so
    auto it = materialsByAsset_.find(assetId);
    if (it != materialsByAsset_.end()) return it->second;
    MaterialHandle handle = 0;
    std::string error;
    MaterialFile file;
    if (!assetLoader_.material || !assetLoader_.material(assetId, file)) {
        error = "not a material or shader graph";
    } else if (file.shader == 0) {
        error = "the material has no shader graph";
    } else if (ShaderHandle shader = shaderFor(file.shader, &error,
                                              ctx_->pipelinePhase() == rhi::PipelinePhase::Gameplay &&
                                                  (file.missingPipeline == 2 || (file.missingPipeline == 0 && missingPolicy_ == MissingPipelinePolicy::SkipUntilReady)))) {
        handle = allocMaterial();
        GpuMaterial& m = materials_[handle];
        m = GpuMaterial{};
        m.base = shader;
        m.missingPipeline = file.missingPipeline;
        m.values = std::move(file);
        chooseForm(m);
        m.asset = assetId;
        m.version = ++materialVersions_;
        m.alive = true;
    }
    if (handle == 0) {
        auto [entry, inserted] = materialErrors_.insert_or_assign(assetId, error);
        if (inserted) logWarn("material {}: {} (drawn with the error material)", AssetDatabase::idToString(assetId), error);
        handle = errorMaterial_;  // a broken material shows, it is never replaced by a default silently
    } else {
        materialErrors_.erase(assetId);
    }
    materialsByAsset_[assetId] = handle;
    return handle;
}

std::string MaterialSystem::materialError(uint64_t assetId) const {
    if (assetId == 0) return "no material";
    auto it = materialErrors_.find(assetId);
    return it == materialErrors_.end() ? std::string() : it->second;
}

bool MaterialSystem::isTwoSided(MaterialHandle handle) const {
    if (handle >= materials_.size() || !materials_[handle].alive) return false;
    const uint32_t shader = materials_[handle].shader;
    return shader < shaders_.size() && shaders_[shader].meta && shaders_[shader].meta->state.cull != CullMode::Back;
}

bool MaterialSystem::materialShows(MaterialHandle handle, uint64_t textureAsset, bool* twoSided) const {
    if (!textureAsset || handle >= materials_.size() || !materials_[handle].alive) return false;
    const GpuMaterial& m = materials_[handle];
    const CompiledShader* shader = m.shader < shaders_.size() ? shaders_[m.shader].meta.get() : nullptr;
    if (!shader) return false;
    std::vector<AssetId> slots;
    materialTextures(*shader, &m.values, slots);
    if (std::find(slots.begin(), slots.end(), textureAsset) == slots.end()) return false;
    if (twoSided) *twoSided = shader->state.cull != CullMode::Back;
    return true;
}

MaterialHandle MaterialSystem::createMaterial(ShaderHandle shader, const MaterialFile& values) {
    MaterialHandle handle = allocMaterial();
    GpuMaterial& m = materials_[handle];
    m = GpuMaterial{};
    m.base = shader < shaders_.size() && shaders_[shader].alive ? shader : 0;
    m.values = values;
    chooseForm(m);
    m.version = ++materialVersions_;
    m.alive = true;
    return handle;
}

void MaterialSystem::updateMaterial(MaterialHandle handle, const MaterialFile& values) {
    if (handle == 0 || handle == errorMaterial_ || handle >= materials_.size() || !materials_[handle].alive) return;  // shared: never edited
    materials_[handle].values = values;
    chooseForm(materials_[handle]);
    materials_[handle].version = ++materialVersions_;
    materials_[handle].dirty = true;
}

void MaterialSystem::freeSetLater(rhi::ResourceSetPool pool, rhi::ResourceSet set) {
    if (!set) return;
    // The pools may be gone by the time this runs (shutdown): the shared list is empty then.
    rhi::Device* device = ctx_;
    ctx_->defer([device, pools = texturePools_, pool, set] {
        if (!pools->empty()) device->freeSet(pool, set);
    });
}

rhi::ResourceSet MaterialSystem::allocateTextureSet(rhi::ResourceSetPool& pool) {
    std::vector<rhi::ResourceSetPool>& pools = *texturePools_;
    for (const rhi::ResourceSetPool p : pools)
        if (const rhi::ResourceSet set = ctx_->allocateSet(p, textureSetLayout_)) {
            pool = p;
            return set;
        }
    const rhi::PoolSize size{rhi::ResourceType::CombinedTextureSampler, setsPerTexturePool_ * kMaxMaterialTextures};
    pool = ctx_->createSetPool(setsPerTexturePool_, std::span<const rhi::PoolSize>(&size, 1), true);
    if (!pool) return {};
    pools.push_back(pool);
    return ctx_->allocateSet(pool, textureSetLayout_);
}

rhi::ResourceSet MaterialSystem::textureTable() const { return textureTable_ ? textureTable_->set() : rhi::ResourceSet{}; }

MaterialLook MaterialSystem::materialLook(MaterialHandle handle, const MaterialValues* values) {
    if (handle >= materials_.size() || !materials_[handle].alive) handle = 0;
    GpuMaterial& m = materials_[handle];
    prepareMaterial(m);
    if (m.lookKnown && !values) return m.look;
    MaterialLook look;
    const CompiledShader& shader = *shaders_[m.shader].meta;
    look.twoSided = shader.state.cull != CullMode::Back;
    look.transparent = shader.state.transparent;
    look.vertexColor = handle == 0;  // Default Lit: its color is in the vertices
    if (handle == 0) {
        m.look = look;
        m.lookKnown = true;
        return look;
    }
    const auto valueOf = [&](const ShaderProperty& p) {
        std::array<float, 4> v = p.value;
        if (const auto it = m.values.values.find(p.reference); it != m.values.values.end()) v = it->second;
        if (values)
            for (int i = 0; i < MaterialValues::kSlots; ++i)
                if (p.reference == values->property(i)) std::copy_n(values->value(i), 4, v.begin());
        return shaderValue(p, v);
    };
    const auto placeOf = [&](const ShaderProperty& p) -> uint32_t {  // (0: a texture of a shader that does not use the table)
        return p.slot >= 0 && static_cast<size_t>(p.slot) < m.places.size() ? m.places[static_cast<size_t>(p.slot)] + 1 : 0u;
    };
    const auto named = [&](std::initializer_list<const char*> names) -> const ShaderProperty* {
        for (const char* n : names)
            if (const ShaderProperty* p = shader.find(n)) return p;
        return nullptr;
    };
    // the names a bake of the light looks for too (me.lightbaking), else the first color and the first texture
    const ShaderProperty* color = named({"_BaseColor", "_Color"});
    const ShaderProperty* map = named({"_BaseMap", "_MainTex", "_Albedo"});
    const ShaderProperty* glow = named({"_EmissionColor", "_Emission"});
    const ShaderProperty* glowMap = named({"_EmissionMap"});
    for (const ShaderProperty& p : shader.properties) {
        if (!color && p.type == ShaderPropertyType::Color && &p != glow) color = &p;
        if (!map && p.type == ShaderPropertyType::Texture2D && p.textureDefault != TextureDefault::Normal && &p != glowMap) map = &p;
    }
    if (color && color->type == ShaderPropertyType::Color) std::copy_n(valueOf(*color).begin(), 3, look.baseColor);
    if (map && map->type == ShaderPropertyType::Texture2D) look.baseMap = placeOf(*map);
    if (glow && glow->type == ShaderPropertyType::Color) {
        std::copy_n(valueOf(*glow).begin(), 3, look.emission);
        if (glowMap && glowMap->type == ShaderPropertyType::Texture2D) look.emissionMap = placeOf(*glowMap);
    }
    if (const ShaderProperty* p = named({"_Smoothness", "_Glossiness"}); p && p->type == ShaderPropertyType::Float) look.smoothness = valueOf(*p)[0];
    if (shader.state.alphaClip) {
        if (const ShaderProperty* p = named({"_AlphaClip", "_AlphaClipThreshold", "_Cutoff"}); p && p->type == ShaderPropertyType::Float) look.cutoff = valueOf(*p)[0];
        // Cuts nothing off (cloth and leaves with a shader that could): as solid as any other surface. Rays that have to ask the
        // texture at every triangle cost several times as much.
        look.clip = look.cutoff > 0.0f;
    }
    if (!values) {
        m.look = look;
        m.lookKnown = true;
    }
    return look;
}

void MaterialSystem::releaseTextures(GpuMaterial& m) {
    if (textureTable_)
        for (const uint32_t place : m.places) textureTable_->release(place);
    m.places.clear();
    if (const auto it = textureSets_.find(m.textureKey); m.textures && it != textureSets_.end() && --it->second.uses == 0) {
        freeSetLater(it->second.pool, it->second.set);
        textureSets_.erase(it);
    }
    m.textures = {};
    m.textureKey = 0;
}

uint64_t MaterialSystem::batchKey(MaterialHandle material) const {
    const GpuMaterial& m = materials_[material];
    if (!m.textures || !shaders_[m.shader].meta->state.instancedMaterials) return 0;
    return hashCombine(hashCombine(uint64_t{m.shader} + 1, m.textureKey), skipsMissing(material) ? 1 : 0) | 1;
}

MaterialHandle MaterialSystem::createMaterialFrom(uint64_t assetId) {
    const MaterialHandle shared = materialFor(assetId);
    if (shared == 0 && assetId != 0) return 0;
    return createMaterial(materials_[shared].base, materials_[shared].values);
}

void MaterialSystem::setMaterialValue(MaterialHandle handle, const std::string& reference, std::array<float, 4> value) {
    if (handle >= materials_.size() || !materials_[handle].alive) return;
    MaterialFile values = materials_[handle].values;
    values.values[reference] = value;
    updateMaterial(handle, values);
}

bool MaterialSystem::appendValueBlock(MaterialHandle handle, const MaterialValues& values, std::vector<float>& out) const {
    if (handle >= materials_.size() || !materials_[handle].alive || materials_[handle].block.empty()) return false;
    const GpuMaterial& m = materials_[handle];
    const CompiledShader* shader = m.shader < shaders_.size() ? shaders_[m.shader].meta.get() : nullptr;
    if (!shader) return false;
    bool overrides = false, changes = false;
    for (const ShaderProperty& p : shader->properties) overrides |= p.reference == kMaterialIdReference;
    if (!overrides) return false;  // a shader that does not read them (built-in, compiled by an older engine)
    const size_t start = out.size();
    out.resize(start + m.block.size() / sizeof(float));
    std::memcpy(out.data() + start, m.block.data(), m.block.size());
    for (int i = 0; i < MaterialValues::kSlots; ++i) {
        const char* name = values.property(i);
        if (!name[0]) continue;
        for (const ShaderProperty& p : shader->properties) {
            if (p.type == ShaderPropertyType::Texture2D || p.reference != name || p.offset + 16 > m.block.size()) continue;
            std::array<float, 4> v;
            std::memcpy(v.data(), values.value(i), sizeof(v));
            v = shaderValue(p, v);
            std::memcpy(out.data() + start + p.offset / sizeof(float), v.data(), sizeof(v));
            changes = true;
        }
    }
    if (!changes) out.resize(start);  // nothing of this material: draw it with its own block
    return changes;
}

void MaterialSystem::destroyMaterial(MaterialHandle handle) {
    if (handle == 0 || handle >= materials_.size() || !materials_[handle].alive) return;
    GpuMaterial& m = materials_[handle];
    releaseTextures(m);
    m = GpuMaterial{};
}

size_t MaterialSystem::TexturedKeyHash::operator()(const TexturedKey& k) const {
    uint64_t h = k.material;
    for (size_t i = 0; i < k.properties.size(); ++i) h = hashCombine(hashCombine(h, k.properties[i]), k.textures[i]);
    return static_cast<size_t>(h);
}

MaterialHandle MaterialSystem::texturedMaterial(MaterialHandle handle, const MaterialValues& values) {
    static_assert(MaterialValues::kSlots == std::tuple_size_v<decltype(TexturedKey::textures)>);
    if (!(values.texture0 | values.texture1 | values.texture2 | values.texture3) || handle >= materials_.size() || !materials_[handle].alive) return handle;
    const CompiledShader& shader = *shaders_[materials_[handle].shader].meta;
    // the texture of every property, in the shader's order (so that the slots' order makes no other material)
    TexturedKey key;
    key.material = handle;
    size_t count = 0;
    for (uint32_t k = 0; k < shader.properties.size() && count < key.textures.size(); ++k) {
        const ShaderProperty& p = shader.properties[k];
        if (p.type != ShaderPropertyType::Texture2D) continue;
        uint64_t texture = 0;
        for (int i = 0; i < MaterialValues::kSlots; ++i)
            if (values.texture(i) && p.reference == values.property(i)) texture = values.texture(i);
        if (!texture || (textureFor(texture) == 0 && !texturesByAsset_.contains(texture))) continue;  // not set, or still being read
        key.properties[count] = k + 1;
        key.textures[count++] = texture;
    }
    if (count == 0) return handle;
    const uint64_t frame = ctx_->frameNumber();
    if (const auto it = textured_.find(key); it != textured_.end()) {
        Textured& t = it->second;
        t.frame = frame;
        if (t.version == materials_[handle].version && materials_[t.material].shader == materials_[handle].shader) return t.material;
        destroyMaterial(t.material);
        textured_.erase(it);
    }
    MaterialFile file = materials_[handle].values;
    for (size_t i = 0; i < count; ++i) file.textures[shader.properties[key.properties[i] - 1].reference] = key.textures[i];
    const MaterialHandle made = createMaterial(materials_[handle].base, file);
    materials_[made].missingPipeline = materials_[handle].missingPipeline;
    materials_[made].asset = materials_[handle].asset;  // (what the Frame Debugger names)
    textured_[key] = {made, materials_[handle].version, frame};
    return made;
}

void MaterialSystem::dropTextured() {
    for (const auto& [key, t] : textured_) destroyMaterial(t.material);
    textured_.clear();
}

void MaterialSystem::dropUnusedTextured() {
    constexpr uint64_t kKeptFrames = 240;  // an entity that leaves the view and comes back finds its material
    const uint64_t frame = ctx_->frameNumber();
    if (textured_.empty() || frame < texturedSwept_ + kKeptFrames / 4) return;
    texturedSwept_ = frame;
    std::erase_if(textured_, [&](const auto& entry) {
        if (frame <= entry.second.frame + kKeptFrames) return false;
        destroyMaterial(entry.second.material);
        return true;
    });
}

void MaterialSystem::dropAssetMaterials() {
    dropTextured();
    for (MaterialHandle i = 1; i < materials_.size(); ++i) {
        if (!materials_[i].alive) continue;
        if (materials_[i].asset) destroyMaterial(i);
        else materials_[i].dirty = true;  // previews: re-resolve their textures
    }
    materialsByAsset_.clear();
    materialErrors_.clear();
}

void SceneRenderer::invalidateAsset(uint64_t assetId) {
    if (!ctx_ || assetId == 0) return;
    clearShadowCaches();  // handles of meshes / shaders may be reused for different content
    if (async_) async_->textureTickets.erase(assetId);
    if (managedLoads_) {
        managedLoads_->textures.erase(assetId);
        managedLoads_->files.erase(assetId);
        managedLoads_->wholeTextures.erase(assetId);
    }
    if (streamer_) streamer_->remove(assetId);
    if (managedAssets()) {  // the file is read again
        AssetManager::instance().invalidate<TextureData>(assetId);
        AssetManager::instance().invalidate<TextureFile>(assetId);
    }
    invalidateMesh(assetId);
    if (auto it = texturesByAsset_.find(assetId); it != texturesByAsset_.end()) {
        if (it->second >= 4) destroyTexture(textures_[it->second]);
        texturesByAsset_.erase(it);
    }
    if (auto it = shadersByAsset_.find(assetId); it != shadersByAsset_.end()) {
        if (it->second) destroyShader(it->second);
        shadersByAsset_.erase(it);
    }
    for (ExtensionSlot& s : extensions_) s.extension->invalidateAsset(assetId);
    for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(assetId);
    dropAssetMaterials();
}

void SceneRenderer::invalidateAllAssets() {
    if (!ctx_) return;
    if (async_) async_->drain();  // the loaders may read the project that is about to close
    if (managedLoads_) {
        managedLoads_->meshes.clear();
        managedLoads_->textures.clear();
        managedLoads_->files.clear();
        managedLoads_->wholeTextures.clear();
    }
    if (streamer_) streamer_->clear();
    if (managedAssets()) {
        AssetManager::instance().invalidateAll<TextureFile>(true);
        AssetManager::instance().invalidateAll<MeshData>(true);
        AssetManager::instance().invalidateAll<TextureData>(true);
    }
    clearShadowCaches();
    invalidateAllMeshes();
    for (auto& [id, h] : texturesByAsset_)
        if (h >= 4) destroyTexture(textures_[h]);
    texturesByAsset_.clear();
    for (auto& [id, h] : shadersByAsset_)
        if (h) destroyShader(h);
    shadersByAsset_.clear();
    for (ExtensionSlot& s : extensions_) s.extension->invalidateAsset(0);
    for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(0);
    dropAssetMaterials();
}

void SceneRenderer::setTextureStreaming(const TextureStreaming& settings) {
    const bool toggled = settings.enabled != textureStreaming_.enabled;
    textureStreaming_ = settings;
    if (!ctx_ || !toggled) return;
    // textures are read again, the other way (render textures stay)
    if (settings.enabled) streamer_ = std::make_unique<TextureStreamer>(*ctx_);
    else streamer_.reset();
    if (managedLoads_) {
        managedLoads_->textures.clear();
        managedLoads_->files.clear();
    }
    std::erase_if(texturesByAsset_, [this](const auto& entry) {
        if (entry.second >= 4 && textures_[entry.second].renderTexture) return false;
        if (entry.second >= 4) destroyTexture(textures_[entry.second]);
        return true;
    });
    for (GpuMaterial& m : materials_)
        if (m.alive) m.dirty = true;
    for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(0);
}

void MaterialSystem::prepareMaterial(GpuMaterial& m) {
    if (!m.dirty) return;
    m.dirty = false;
    m.lookKnown = false;
    const CompiledShader& shader = *shaders_[m.shader].meta;
    buildMaterialBlock(shader, &m.values, m.block);
    // shader graphs: the handle, which tells per-entity values (MaterialValues) of this material apart
    for (const ShaderProperty& p : shader.properties)
        if (p.reference == kMaterialIdReference && p.offset + 16 <= m.block.size()) {
            const float id[4] = {static_cast<float>(&m - materials_.data() + 1), 0, 0, 0};
            std::memcpy(m.block.data() + p.offset, id, sizeof(id));
        }
    std::vector<AssetId> ids;
    materialTextures(shader, &m.values, ids);
    m.textureIds.assign(ids.begin(), ids.end());

    // what the shader samples in each slot (the renderer's white texture where it has none)
    TextureTable::Entry images[kMaxMaterialTextures];
    images[0] = {textures_[0].serial, textures_[0].image.view, samplers_[1][0]};
    std::fill(images + 1, images + kMaxMaterialTextures, images[0]);
    uint32_t used = 0;
    for (const ShaderProperty& p : shader.properties) {
        if (p.type != ShaderPropertyType::Texture2D || p.slot < 0 || p.slot >= static_cast<int32_t>(kMaxMaterialTextures)) continue;
        const AssetId id = static_cast<size_t>(p.slot) < ids.size() ? ids[static_cast<size_t>(p.slot)] : 0;
        TextureHandle t = textureFor(id);
        if (t == 0 || !textures_[t].image.view) t = static_cast<TextureHandle>(p.textureDefault);  // built-in 0..3
        const GpuTexture& tex = textures_[t];
        images[p.slot] = {tex.serial, tex.image.view, samplerFor(p.filter, p.wrap)};
        used = std::max(used, static_cast<uint32_t>(p.slot) + 1);
        if (p.offset + 16 <= m.block.size()) {
            const float texel[4] = {1.0f / static_cast<float>(tex.width), 1.0f / static_cast<float>(tex.height), static_cast<float>(tex.width),
                                    static_cast<float>(tex.height)};
            std::memcpy(m.block.data() + p.offset, texel, sizeof(texel));
        }
    }

    // what it had is released after the new ones are taken: textures that stay keep their places
    GpuMaterial before;
    before.textures = m.textures;
    before.textureKey = m.textureKey;
    before.places.swap(m.places);
    if (shader.textureTable) {
        // the places of the textures in the table, four to a property; set 1 is there but not read
        std::vector<float> places((kMaxMaterialTextures + 3) / 4 * 4, 0.0f);
        for (uint32_t i = 0; i < used; ++i) {
            m.places.push_back(textureTable_->acquire(images[i]));
            places[i] = static_cast<float>(m.places.back());
        }
        for (const ShaderProperty& p : shader.properties)
            if (p.reference.starts_with(kTextureIndicesReference) && p.offset + 16 <= m.block.size()) {
                const size_t group = static_cast<size_t>(std::atoi(p.reference.c_str() + std::strlen(kTextureIndicesReference)));
                if (group * 4 + 4 <= places.size()) std::memcpy(m.block.data() + p.offset, places.data() + group * 4, 16);
            }
        std::fill(images, images + used, TextureTable::Entry{textures_[0].serial, textures_[0].image.view, samplers_[1][0]});
    }

    // Set 1 is shared by the materials with these textures. One in use by a frame in flight must not change: other textures
    // are another set.
    uint64_t key = 0x5445ull;
    for (const TextureTable::Entry& e : images) key = hashCombine(hashCombine(key, e.serial), e.sampler.value);
    TextureSet& shared = textureSets_[key];
    if (!shared.set) shared.set = allocateTextureSet(shared.pool);
    if (!shared.set) {
        logError("out of material descriptor sets");
        textureSets_.erase(key);
        m.textures = {};
        m.textureKey = 0;
        releaseTextures(before);
        return;
    }
    if (shared.uses++ == 0) {
        rhi::ResourceWrite writes[kMaxMaterialTextures];
        for (uint32_t i = 0; i < kMaxMaterialTextures; ++i)
            writes[i] = rhi::textureWrite(i, rhi::ResourceType::CombinedTextureSampler, images[i].view, rhi::Layout::ShaderReadOnly, images[i].sampler);
        ctx_->updateSet(shared.set, writes);
    }
    m.textures = shared.set;
    m.textureKey = key;
    releaseTextures(before);
}

}  // namespace me::render
