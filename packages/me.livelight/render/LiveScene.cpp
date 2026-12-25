#include "LiveScene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

#include "me/core/Log.h"

namespace me::render {
namespace {

constexpr uint64_t kScratchBytes = 32ull << 20;  // for building several meshes at a time
constexpr uint64_t kForgetFrames = 300;          // structures of meshes nobody saw for so long
constexpr uint32_t kSeen = 1, kCasts = 2;        // instance masks (LIVE_SEEN, LIVE_CASTS)
constexpr uint32_t kVertexColor = 1, kTwoSided = 2, kClip = 4, kMoves = 8;  // ME_LIVE_*
constexpr rhi::BufferUsage kInput = rhi::buffer_usage::AccelerationStructureInput | rhi::buffer_usage::DeviceAddress | rhi::buffer_usage::Storage;

// Rows of the matrix a mesh instance is drawn with (me_core.slang: meObjectToWorld).
void rowsOf(const SceneInstance& i, float out[12]) {
    const float sr = std::sin(i.roll), cr = std::cos(i.roll), sp = std::sin(i.pitch), cp = std::cos(i.pitch), sy = std::sin(i.yaw), cy = std::cos(i.yaw);
    const auto column = [&](int c, float x, float y, float z) {
        const float x1 = x * cr - y * sr, y1 = x * sr + y * cr;
        const float y2 = y1 * cp - z * sp, z2 = y1 * sp + z * cp;
        out[c] = x1 * cy + z2 * sy;
        out[4 + c] = y2;
        out[8 + c] = -x1 * sy + z2 * cy;
    };
    column(0, i.scale[0], 0, 0);
    column(1, 0, i.scale[1], 0);
    column(2, 0, 0, i.scale[2]);
    for (int r = 0; r < 3; ++r) out[r * 4 + 3] = i.position[r];
}

// What was built is read by `next` (builds use the scratch memory of those before them again).
void built(rhi::CommandList& cmd, rhi::Stages next) {
    using namespace rhi;
    const Access both = access::AccelerationStructureRead | access::AccelerationStructureWrite;
    cmd.barrier(MemoryBarrier{stage::AccelerationStructureBuild, both, next, next == stage::AccelerationStructureBuild ? both : access::AccelerationStructureRead});
}

}  // namespace

bool LiveScene::init(SceneRenderer& renderer, rhi::Device& device) {
    renderer_ = &renderer;
    device_ = &device;
    return true;
}

void LiveScene::destroy(Buffer& b) {
    if (b.buffer) device_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool LiveScene::reserve(Buffer& b, uint64_t bytes, rhi::BufferUsage usage, rhi::Memory memory, const char* name) {
    if (b.buffer && b.size >= bytes) return true;
    const uint64_t size = std::max(bytes, b.size + b.size / 2);
    destroy(b);
    b.buffer = device_->createBuffer({size, usage, memory, name});
    if (!b.buffer) return false;
    b.size = size;
    b.mapped = memory == rhi::Memory::Upload ? static_cast<uint8_t*>(device_->mapped(b.buffer)) : nullptr;
    return true;
}

bool LiveScene::scratch(uint64_t bytes) {
    const uint64_t align = device_->caps().accelerationScratchAlignment;
    return reserve(scratch_, bytes + align, rhi::buffer_usage::Storage | rhi::buffer_usage::DeviceAddress, rhi::Memory::GpuOnly, "Live light build scratch");
}

void LiveScene::shutdown() {
    if (!device_) return;
    for (auto& [key, m] : meshes_)
        if (m.structure) device_->destroyAccelerationStructure(m.structure);
    meshes_.clear();
    for (auto& [id, g] : ground_) {
        if (g.structure) device_->destroyAccelerationStructure(g.structure);
        for (Buffer* b : {&g.vertices, &g.indices, &g.staging}) destroy(*b);
    }
    ground_.clear();
    for (auto& frame : slots_) {
        for (auto& s : frame) {
            if (s->top) device_->destroyAccelerationStructure(s->top);
            for (const Posed& p : s->posed)
                if (p.structure) device_->destroyAccelerationStructure(p.structure);
            destroy(s->places);
            destroy(s->records);
        }
        frame.clear();
    }
    destroy(scratch_);
    motion_.clear();
    slot_ = nullptr;
    device_ = nullptr;
}

void LiveScene::nextFrame() {
    frame_ = device_->frameNumber();
    nextSlot_ = 0;
    trianglesLeft_ = settings_.trianglesPerFrame;
    std::erase_if(meshes_, [&](auto& m) {
        if (m.second.used + kForgetFrames > frame_) return false;
        if (m.second.structure) device_->destroyAccelerationStructure(m.second.structure);
        return true;
    });
    std::erase_if(ground_, [&](auto& g) {
        if (g.second.used + 4 > frame_) return false;
        if (g.second.structure) device_->destroyAccelerationStructure(g.second.structure);
        for (Buffer* b : {&g.second.vertices, &g.second.indices, &g.second.staging}) destroy(*b);
        return true;
    });
    if (frame_ % 64 == 0) std::erase_if(motion_, [&](const auto& m) { return m.second.frame + 64 < frame_; });
}

void LiveScene::gather(const ExtensionFrame& frame, const Settings& settings, const LiveGround* ground) {
    settings_ = settings;
    frameIndex_ = frame.frameIndex;
    const uint64_t before = frame_;
    if (frame_ != device_->frameNumber()) nextFrame();
    auto& slots = slots_[frameIndex_];
    if (nextSlot_ == slots.size()) slots.push_back(std::make_unique<Slot>());
    slot_ = slots[nextSlot_++].get();
    origin_ = frame.origin;
    objects_.clear();
    stats_ = {};

    const std::span<const DrawItem> items = renderer_->frameItems();
    uint32_t known = 0, asked = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        const DrawItem& item = items[i];
        SceneRenderer::MeshBuffers buffers;
        if (!renderer_->meshBuffers(item.mesh, buffers) || renderer_->isTransparent(item.material)) continue;
        // how far, how big
        rhi::Buffer posedVertices;
        uint64_t posedOffset = 0;
        const bool posed = renderer_->skinnedVertices(i, frameIndex_, posedVertices, posedOffset);
        Vec3 lo = item.boundsMin, hi = item.boundsMax;
        if (!posed) renderer_->meshBounds(item.mesh, lo, hi);
        const SceneInstance& in = item.instance;
        const float scale = std::max({std::abs(in.scale[0]), std::abs(in.scale[1]), std::abs(in.scale[2])});
        const float radius = (std::sqrt(lengthSq((lo + hi) * 0.5f)) + std::sqrt(lengthSq((hi - lo) * 0.5f))) * scale;  // around its position
        const Vec3 d = Vec3{in.position[0], in.position[1], in.position[2]} - frame.camera;
        const float distance = std::max(std::sqrt(lengthSq(d)) - radius, 0.0f);
        if (distance > settings.range || radius < 0.003f * distance) continue;

        Object o;
        o.item = i;
        o.mesh = {item.mesh, item.firstIndex, item.indexCount ? item.indexCount : buffers.indexCount};
        o.distance2 = distance * distance;
        o.posed = posed;
        o.moves = posed;
        if (item.entity) {
            const Vec3 at = Vec3{in.position[0], in.position[1], in.position[2]} + frame.origin;
            const float now[9] = {at.x, at.y, at.z, in.yaw, in.pitch, in.roll, in.scale[0], in.scale[1], in.scale[2]};
            Motion& m = motion_[(uint64_t{item.entity} << 32) | item.firstIndex];
            if (m.frame != frame_) {
                bool same = m.frame != 0;
                for (int k = 0; k < 9 && same; ++k) same = std::abs(m.at[k] - now[k]) <= (k < 3 ? 1e-3f : 1e-5f);
                m.moved = m.frame != 0 && !same;
                known += same;
                ++asked;
                m.frame = frame_;
                std::copy_n(now, 9, m.at);
            }
            o.moves |= m.moved;
        }
        objects_.push_back(o);
    }
    replaced_ = before != UINT64_MAX && asked > 0 && known * 2 < asked;

    // the nearest characters (each with all of its parts)
    std::vector<size_t> characters;
    for (size_t i = 0; i < objects_.size(); ++i)
        if (objects_[i].posed) characters.push_back(i);
    std::sort(characters.begin(), characters.end(), [&](size_t a, size_t b) { return objects_[a].distance2 < objects_[b].distance2; });
    std::unordered_set<uint32_t> kept;
    std::vector<bool> drop(objects_.size(), false);
    for (const size_t i : characters) {
        const uint32_t entity = items[objects_[i].item].entity;
        if (kept.size() < settings.characters) kept.insert(entity);
        drop[i] = !kept.contains(entity);
    }
    stats_.characters = static_cast<uint32_t>(kept.size());
    size_t end = 0;
    for (size_t i = 0; i < objects_.size(); ++i)
        if (!drop[i]) objects_[end++] = objects_[i];
    objects_.resize(end);
    // near ones first: they get their structures first
    std::stable_sort(objects_.begin(), objects_.end(), [](const Object& a, const Object& b) { return a.distance2 < b.distance2; });

    groundHere_.clear();
    if (ground)
        for (const auto& [key, tile] : ground->tiles())
            for (const std::shared_ptr<const LiveGroundPiece>& p : tile.pieces) {
                GroundMesh& g = ground_[p->id];
                g.piece = p;
                g.used = frame_;
                groundHere_.push_back(p->id);
            }
}

bool LiveScene::build(rhi::CommandList& cmd) {
    using namespace rhi;
    const std::span<const DrawItem> items = renderer_->frameItems();
    const uint64_t align = device_->caps().accelerationScratchAlignment;
    struct Build {
        AccelerationStructure structure;
        AccelerationGeometry geometry;
    };
    std::vector<Build> builds;
    const auto geometryOf = [](const Object& o, const SceneRenderer::MeshBuffers& b) {
        AccelerationGeometry g;
        g.vertices = b.vertices;
        g.vertexOffset = b.vertexOffset();
        g.vertexStride = sizeof(MeshVertex);
        g.vertexCount = b.vertexCount;
        g.indices = b.indices;
        g.indexOffset = b.indexOffset() + uint64_t{o.mesh.firstIndex} * 4;
        g.indexCount = o.mesh.indexCount;
        g.opaque = false;  // (instances whose material has no holes say so themselves)
        return g;
    };

    // --- the ground's triangles onto the card
    for (const uint64_t id : groundHere_) {
        GroundMesh& g = ground_[id];
        if (g.structure || !g.piece) continue;
        const uint64_t vertexBytes = g.piece->vertices.size() * sizeof(MeshVertex), indexBytes = g.piece->indices.size() * 4;
        AccelerationGeometry geometry;
        if (!reserve(g.vertices, vertexBytes, kInput | buffer_usage::TransferDst, Memory::GpuOnly, "Live light ground vertices") ||
            !reserve(g.indices, indexBytes, kInput | buffer_usage::TransferDst, Memory::GpuOnly, "Live light ground indices") ||
            !reserve(g.staging, vertexBytes + indexBytes, buffer_usage::TransferSrc, Memory::Upload, "Live light ground upload"))
            continue;
        std::memcpy(g.staging.mapped, g.piece->vertices.data(), vertexBytes);
        std::memcpy(g.staging.mapped + vertexBytes, g.piece->indices.data(), indexBytes);
        device_->flush(g.staging.buffer, 0, vertexBytes + indexBytes);
        cmd.copyBuffer(g.staging.buffer, g.vertices.buffer, BufferCopy{0, 0, vertexBytes});
        cmd.copyBuffer(g.staging.buffer, g.indices.buffer, BufferCopy{vertexBytes, 0, indexBytes});
        geometry.vertices = g.vertices.buffer;
        geometry.vertexStride = sizeof(MeshVertex);
        geometry.vertexCount = static_cast<uint32_t>(g.piece->vertices.size());
        geometry.indices = g.indices.buffer;
        geometry.indexCount = static_cast<uint32_t>(g.piece->indices.size());
        AccelerationStructureDesc desc;
        desc.geometries = {&geometry, 1};
        desc.name = "Live light ground";
        g.structure = device_->createAccelerationStructure(desc);
        if (g.structure) builds.push_back({g.structure, geometry});
        g.built = static_cast<bool>(g.structure);
    }

    // --- structures of meshes that have none yet, of characters in this frame's pose
    std::vector<AccelerationStructure> structures(objects_.size());
    std::vector<uint64_t> vertexAddress(objects_.size());
    size_t posed = 0;
    for (size_t i = 0; i < objects_.size(); ++i) {
        const Object& o = objects_[i];
        SceneRenderer::MeshBuffers b;
        if (!renderer_->meshBuffers(o.mesh.mesh, b) || o.mesh.indexCount < 3) continue;
        AccelerationGeometry geometry = geometryOf(o, b);
        if (o.posed) {
            if (!renderer_->skinnedVertices(o.item, frameIndex_, geometry.vertices, geometry.vertexOffset)) continue;
            if (posed == slot_->posed.size()) slot_->posed.emplace_back();
            Posed& p = slot_->posed[posed++];
            if (!p.structure || p.vertices < geometry.vertexCount || p.indices < geometry.indexCount) {
                if (p.structure) device_->destroyAccelerationStructure(p.structure);
                p.vertices = std::max(p.vertices, geometry.vertexCount);
                p.indices = std::max(p.indices, geometry.indexCount);
                AccelerationGeometry most = geometry;
                most.vertexCount = p.vertices;
                most.indexCount = p.indices;
                AccelerationStructureDesc desc;
                desc.geometries = {&most, 1};
                desc.fastBuild = true;
                desc.name = "Live light character";
                p.structure = device_->createAccelerationStructure(desc);
                if (!p.structure) p = Posed{};
            }
            if (!p.structure) continue;
            structures[i] = p.structure;
            builds.push_back({p.structure, geometry});
        } else {
            Mesh& m = meshes_[o.mesh];
            const uint32_t serial = renderer_->meshSerial(o.mesh.mesh);
            if (m.structure && m.serial != serial) {  // another mesh has this handle now, or it was loaded again
                device_->destroyAccelerationStructure(m.structure);
                m = Mesh{};
            }
            m.used = frame_;
            if (!m.structure) {
                const uint64_t triangles = geometry.indexCount / 3;
                if (trianglesLeft_ == 0) {
                    ++stats_.waiting;
                    continue;
                }
                trianglesLeft_ -= std::min(trianglesLeft_, triangles);
                AccelerationStructureDesc desc;
                desc.geometries = {&geometry, 1};
                desc.name = "Live light mesh";
                m.structure = device_->createAccelerationStructure(desc);
                m.serial = serial;
                if (!m.structure) continue;
                builds.push_back({m.structure, geometry});
            }
            structures[i] = m.structure;
        }
        vertexAddress[i] = device_->bufferAddress(geometry.vertices) + geometry.vertexOffset;
    }

    // --- the view's objects
    const uint32_t most = static_cast<uint32_t>(objects_.size() + groundHere_.size());
    if (!slot_->top || slot_->capacity < most) {
        if (slot_->top) device_->destroyAccelerationStructure(slot_->top);
        slot_->capacity = std::max({most, slot_->capacity * 2, 256u});
        AccelerationStructureDesc desc;
        desc.topLevel = true;
        desc.maxInstances = slot_->capacity;
        desc.name = "Live light scene";
        slot_->top = device_->createAccelerationStructure(desc);
    }
    if (!slot_->top) return false;
    if (!reserve(slot_->places, uint64_t{slot_->capacity} * sizeof(AccelerationInstance), kInput, Memory::Upload, "Live light instances") ||
        !reserve(slot_->records, uint64_t{slot_->capacity} * sizeof(LiveInstance), buffer_usage::Storage, Memory::Upload, "Live light instance looks"))
        return false;
    uint64_t biggest = device_->accelerationScratchSize(slot_->top), all = 0;
    for (const Build& b : builds) {
        const uint64_t bytes = (device_->accelerationScratchSize(b.structure) + align - 1) / align * align;
        biggest = std::max(biggest, bytes);
        all += bytes;
    }
    if (!scratch(std::max(biggest, std::min(all, kScratchBytes)))) return false;
    const uint64_t address = device_->bufferAddress(scratch_.buffer);
    const uint64_t start = (address + align - 1) / align * align - address, room = scratch_.size - start;

    auto* places = reinterpret_cast<AccelerationInstance*>(slot_->places.mapped);
    auto* records = reinterpret_cast<LiveInstance*>(slot_->records.mapped);
    uint32_t count = 0;
    const auto add = [&](AccelerationStructure structure, const float rows[12], uint32_t mask, const LiveInstance& look) {
        AccelerationInstance p;
        std::copy_n(rows, 12, p.transform);
        p.customIndex = count;
        p.mask = mask;
        p.flags = acceleration_instance::DisableCulling | (look.flags & kClip ? 0u : acceleration_instance::ForceOpaque);
        p.structure = device_->accelerationStructureAddress(structure);
        std::memcpy(&places[count], &p, sizeof(p));
        std::memcpy(&records[count], &look, sizeof(look));
        ++count;
    };
    for (size_t i = 0; i < objects_.size(); ++i) {
        if (!structures[i]) continue;
        const Object& o = objects_[i];
        const DrawItem& item = items[o.item];
        SceneRenderer::MeshBuffers b;
        renderer_->meshBuffers(o.mesh.mesh, b);
        const MaterialLook look = renderer_->materialLook(item.material, item.values);
        LiveInstance r;
        r.vertices = vertexAddress[i];
        r.indices = device_->bufferAddress(b.indices) + b.indexOffset() + uint64_t{o.mesh.firstIndex} * 4;
        for (int c = 0; c < 3; ++c) {
            const float tint = srgbToLinear(static_cast<float>((item.instance.tint >> (8 * c)) & 255u) / 255.0f);
            r.baseColor[c] = look.baseColor[c] * tint;
            r.emission[c] = look.emission[c];
        }
        r.baseMap = look.baseMap;
        r.emissionMap = look.emissionMap;
        r.cutoff = look.cutoff;
        r.smoothness = look.vertexColor ? 0.25f : look.smoothness;  // (default.slang)
        r.flags = (look.vertexColor ? kVertexColor : 0u) | (look.twoSided ? kTwoSided : 0u) | (look.clip ? kClip : 0u) | (o.moves ? kMoves : 0u);
        float rows[12];
        rowsOf(item.instance, rows);
        add(structures[i], rows, kSeen | (item.castShadows ? kCasts : 0u), r);
    }
    for (const uint64_t id : groundHere_) {
        const GroundMesh& g = ground_[id];
        if (!g.built) continue;
        const Vec3 at = g.piece->origin - WorldPosition(origin_);
        const float rows[12] = {1, 0, 0, at.x, 0, 1, 0, at.y, 0, 0, 1, at.z};
        LiveInstance r;
        r.vertices = device_->bufferAddress(g.vertices.buffer);
        r.indices = device_->bufferAddress(g.indices.buffer);
        r.flags = kVertexColor;
        add(g.structure, rows, kSeen | kCasts, r);
    }
    if (count) {
        device_->flush(slot_->places.buffer, 0, uint64_t{count} * sizeof(AccelerationInstance));
        device_->flush(slot_->records.buffer, 0, uint64_t{count} * sizeof(LiveInstance));
    }

    // --- the builds: after the copies and the skinning, a scratch buffer full at a time
    cmd.barrier(MemoryBarrier{stage::Copy | stage::ComputeShader, access::TransferWrite | access::ShaderWrite,
                              stage::AccelerationStructureBuild | stage::ComputeShader, access::ShaderRead});
    built(cmd, stage::AccelerationStructureBuild);  // (another view or the last frame used the scratch memory)
    uint64_t used = 0;
    for (const Build& b : builds) {
        const uint64_t bytes = (device_->accelerationScratchSize(b.structure) + align - 1) / align * align;
        if (used + bytes > room) {
            built(cmd, stage::AccelerationStructureBuild);
            used = 0;
        }
        cmd.buildBottomLevel(b.structure, {&b.geometry, 1}, scratch_.buffer, start + used);
        used += bytes;
    }
    if (!builds.empty()) built(cmd, stage::AccelerationStructureBuild);
    cmd.buildTopLevel(slot_->top, slot_->places.buffer, 0, count, scratch_.buffer, start);
    built(cmd, stage::ComputeShader);
    stats_.instances = count;
    stats_.meshes = static_cast<uint32_t>(meshes_.size());
    for (const auto& [key, m] : meshes_)
        if (m.structure) stats_.bytes += device_->accelerationStructureSize(m.structure);
    return true;
}

}  // namespace me::render
