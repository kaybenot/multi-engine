#include "LiveScene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_set>

#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr uint64_t kScratchBytes = 32ull << 20;  // for building several meshes at a time
constexpr uint64_t kForgetFrames = 300;          // structures of meshes nobody saw for so long
constexpr uint64_t kSpareFrames = 60;            // structures of meshes whose objects are all in groups: made again when one moves
constexpr uint32_t kSeen = 1, kCasts = 2;        // instance masks (LIVE_SEEN, LIVE_CASTS)
constexpr uint32_t kVertexColor = 1, kTwoSided = 2, kClip = 4, kMoves = 8, kGone = 16, kCarrierShift = 8;  // ME_LIVE_*
constexpr uint32_t kSomeGone = 1u << 23;         // of an instance's index: a group with objects that are not there (LIVE_SOME_GONE)
constexpr uint64_t kStillFrames = 60;            // an object that has not moved for so long may join a group
constexpr uint64_t kPlanFrames = 30;             // how often groups are thought about
constexpr uint64_t kCopyTriangles = 1'000'000;   // copies of a model share its structure; in groups each has its own triangles: so many at most
constexpr size_t kItemGrain = 1024;              // items a job looks at
static_assert(sizeof(MeshVertex) == 44);        // LIVE_VERTEX in shaders/livelight.slang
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

uint64_t partOf(uint32_t entity, uint32_t firstIndex) { return (uint64_t{entity} << 32) | firstIndex; }

// What was built is read by `next` (builds use the scratch memory of those before them again).
void built(rhi::CommandList& cmd, rhi::Stages next) {
    using namespace rhi;
    const Access both = access::AccelerationStructureRead | access::AccelerationStructureWrite;
    cmd.barrier(MemoryBarrier{stage::AccelerationStructureBuild, both, next, next == stage::AccelerationStructureBuild ? both : access::AccelerationStructureRead});
}

}  // namespace

bool LiveScene::init(SceneRenderer& renderer, rhi::Device& device, bool ownTree) {
    renderer_ = &renderer;
    device_ = &device;
    ownTree_ = ownTree;
    if (ownTree_) trees_.init(device);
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
    for (const auto& g : groups_)
        if (g) device_->destroyAccelerationStructure(g->structure);
    groups_.clear();
    joined_.clear();
    groupsHere_.clear();
    plans_.clear();
    ++groupsMade_;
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
            destroy(s->transforms);
        }
        frame.clear();
    }
    tree_ = nullptr;
    trees_.shutdown();
    destroy(scratch_);
    items_.clear();
    looks_.clear();
    view_ = nullptr;
    slot_ = nullptr;
    device_ = nullptr;
}

void LiveScene::nextFrame() {
    // nobody asked for the scene for a while: its structures were let go, and what is built first is no hall without its walls
    if (frame_ + kForgetFrames <= device_->frameNumber()) complete_ = false;
    frame_ = device_->frameNumber();
    nextSlot_ = 0;
    trianglesLeft_ = settings_.trianglesPerFrame;
    const size_t erased = std::erase_if(meshes_, [&](auto& m) {
        if (m.second.used + kForgetFrames > frame_) {
            if (m.second.structure && m.second.placed + kSpareFrames <= frame_) {  // (all of its objects are in groups)
                device_->destroyAccelerationStructure(m.second.structure);
                m.second.structure = {};
                ++structures_;
            }
            return false;
        }
        if (m.second.structure) device_->destroyAccelerationStructure(m.second.structure), ++structures_;
        return true;
    });
    if (erased)
        for (const auto& view : items_)
            for (Kept& k : view->now) k.entry = nullptr;
    for (auto& g : groups_) {
        if (!g || g->used + kForgetFrames > frame_) continue;
        for (Member& m : g->members)
            if (!m.left) joined_.erase(m.part);
        device_->destroyAccelerationStructure(g->structure);
        ++structures_;
        g.reset();
        ++groupsMade_;
    }
    std::erase_if(ground_, [&](auto& g) {
        if (g.second.used + (ownTree_ ? 60 : 4) > frame_) return false;
        if (g.second.structure) device_->destroyAccelerationStructure(g.second.structure), ++structures_;
        for (Buffer* b : {&g.second.vertices, &g.second.indices, &g.second.staging}) destroy(*b);
        return true;
    });
}

const MaterialLook& LiveScene::lookOf(MaterialHandle material) {
    if (material >= looks_.size()) looks_.resize(size_t{material} + 1);
    Look& l = looks_[material];
    if (l.frame != frame_ + 1) {
        l.look = renderer_->materialLook(material, nullptr);
        l.look.transparent = renderer_->isTransparent(material);
        l.frame = frame_ + 1;
    }
    return l.look;
}

// A part of the frame's items, on any thread: what is still as it was in the last frame keeps what was worked out.
void LiveScene::known(size_t begin, size_t end, std::span<const DrawItem> items, Items& all, bool inPlace, const ExtensionFrame& frame) {
    const Vec3 shift = frame.origin - all.origin;  // the render origin moved: everything has another place in it
    const bool sameOrigin = lengthSq(shift) == 0.0f;
    std::ptrdiff_t offset = 0;  // items that came or went in front of these
    for (size_t i = begin; i < end; ++i) {
        const DrawItem& item = items[i];
        const SceneInstance& in = item.instance;
        Kept& k = all.now[i];
        const Kept* before = nullptr;
        if (inPlace) {
            if (k.valid && k.entity == item.entity && k.mesh.firstIndex == item.firstIndex) before = &k;
        } else {
            const auto here = static_cast<std::ptrdiff_t>(i), at = here + offset;
            if (at >= 0 && at < static_cast<std::ptrdiff_t>(all.last.size())) {
                const Kept& l = all.last[static_cast<size_t>(at)];
                if (l.valid && l.entity == item.entity && l.mesh.firstIndex == item.firstIndex) before = &l;
            }
            if (!before && item.entity)
                if (const auto it = all.byEntity.find(partOf(item.entity, item.firstIndex)); it != all.byEntity.end()) {
                    before = &all.last[it->second];
                    offset = static_cast<std::ptrdiff_t>(it->second) - here;
                }
        }

        SceneRenderer::MeshBuffers buffers;
        if (!renderer_->meshBuffers(item.mesh, buffers)) {
            k = Kept{};
            k.entity = item.entity;
            k.mesh.firstIndex = item.firstIndex;
            all.near[i] = 0;
            continue;
        }
        rhi::Buffer vertices;
        uint64_t vertexOffset = 0;
        const bool posed = renderer_->skinnedVertices(i, frameIndex_, vertices, vertexOffset);
        const MeshKey mesh{item.mesh, item.firstIndex, item.indexCount ? item.indexCount : buffers.indexCount};
        const float position[4] = {in.position[0], in.position[1], in.position[2], in.yaw}, scale[4] = {in.scale[0], in.scale[1], in.scale[2], in.pitch};
        const bool same = before && sameOrigin && !posed && !before->posed && before->mesh == mesh && before->material == item.material && before->tint == in.tint &&
                          before->roll == in.roll && std::memcmp(before->position, position, sizeof(position)) == 0 && std::memcmp(before->scale, scale, sizeof(scale)) == 0;
        const bool seen = before != nullptr;
        if (same) {
            if (!inPlace) k = *before;
            k.moves = false;
            const float here[6] = {position[0], position[1], position[2], position[3], scale[3], in.roll};
            std::copy_n(here, 6, k.was);
        } else {
            Kept old;
            if (before) {
                old = *before;
                before = &old;
            }
            k.moves = posed;
            if (before && !posed && item.entity) {
                for (int c = 0; c < 3 && !k.moves; ++c)
                    k.moves = std::abs(before->position[c] - (&shift.x)[c] - position[c]) > 1e-3f || std::abs(before->scale[c] - scale[c]) > 1e-5f;
                k.moves |= std::abs(before->position[3] - position[3]) > 1e-5f || std::abs(before->scale[3] - scale[3]) > 1e-5f || std::abs(before->roll - in.roll) > 1e-5f;
            }
            const float here[6] = {position[0], position[1], position[2], position[3], scale[3], in.roll};
            std::copy_n(here, 6, k.was);
            if (before) {
                const float there[6] = {before->position[0] - shift.x, before->position[1] - shift.y, before->position[2] - shift.z, before->position[3], before->scale[3], before->roll};
                std::copy_n(there, 6, k.was);
            }
            k.carrier = before ? before->carrier : 0;
            std::copy_n(position, 4, k.position);
            std::copy_n(scale, 4, k.scale);
            k.roll = in.roll;
            k.tint = in.tint;
            k.entity = item.entity;
            k.material = item.material;
            k.entry = before && before->mesh == mesh ? before->entry : nullptr;
            k.since = before && !k.moves ? before->since : frame_;
            k.looked = 0;
            k.mesh = mesh;
            k.posed = posed;
            k.valid = true;
            Vec3 lo = item.boundsMin, hi = item.boundsMax;
            if (!posed) renderer_->meshBounds(item.mesh, lo, hi);
            const float largest = std::max({std::abs(in.scale[0]), std::abs(in.scale[1]), std::abs(in.scale[2])});
            const Vec3 a{lo.x * in.scale[0], lo.y * in.scale[1], lo.z * in.scale[2]}, b{hi.x * in.scale[0], hi.y * in.scale[1], hi.z * in.scale[2]};
            k.low = {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
            k.high = {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
            k.radius = (std::sqrt(lengthSq((lo + hi) * 0.5f)) + std::sqrt(lengthSq((hi - lo) * 0.5f))) * largest;
            rowsOf(in, k.rows);
            for (int c = 0; c < 3; ++c) k.color[c] = srgbToLinear(static_cast<float>((in.tint >> (8 * c)) & 255u) / 255.0f);
        }
        k.seen = seen;
        // how far, how big
        const Vec3 d = Vec3{position[0], position[1], position[2]} - frame.camera;
        k.distance = std::max(std::sqrt(lengthSq(d)) - k.radius, 0.0f);
        all.near[i] = k.distance <= settings_.range && k.radius >= 0.003f * k.distance;
    }
}

void LiveScene::gather(const ExtensionFrame& frame, const Settings& settings, const LiveGround* ground) {
    ME_PROFILE_SCOPE("Render: live light scene");
    settings_ = settings;
    frameIndex_ = frame.frameIndex;
    if (frame_ != device_->frameNumber()) nextFrame();
    auto& slots = slots_[frameIndex_];
    if (nextSlot_ == slots.size()) slots.push_back(std::make_unique<Slot>());
    if (nextSlot_ == items_.size()) items_.push_back(std::make_unique<Items>());
    view_ = items_[nextSlot_].get();
    slot_ = slots[nextSlot_++].get();
    origin_ = frame.origin;
    stats_ = {};

    const std::span<const DrawItem> items = renderer_->frameItems();
    Items& all = *view_;
    // Items that came or went put the others at other places of the list: then they are found by their entity.
    std::atomic<bool> shifted = items.size() != all.now.size();
    if (!shifted)
        JobSystem::instance().parallelFor(items.size(), kItemGrain * 4, [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end && !shifted.load(std::memory_order_relaxed); ++i)
                if (all.now[i].entity != items[i].entity || all.now[i].mesh.firstIndex != items[i].firstIndex) shifted = true;
        });
    const bool inPlace = !shifted, first = all.now.empty();
    if (!inPlace) {
        std::swap(all.now, all.last);
        all.now.resize(items.size());
        all.near.resize(items.size());
        all.byEntity.clear();
        all.byEntity.reserve(all.last.size());
        for (size_t i = 0; i < all.last.size(); ++i)
            if (all.last[i].valid && all.last[i].entity) all.byEntity.emplace(partOf(all.last[i].entity, all.last[i].mesh.firstIndex), static_cast<uint32_t>(i));
    }
    JobSystem::instance().parallelFor(items.size(), kItemGrain, [&](size_t begin, size_t end, unsigned) { known(begin, end, items, all, inPlace, frame); });
    all.origin = frame.origin;

    for (const uint32_t g : groupsHere_)
        if (groups_[g]) groups_[g]->here.clear();
    groupsHere_.clear();

    // --- which of them the scene has
    uint32_t asked = 0, seen = 0;
    posed_.clear();
    waiting_.clear();
    inside_.clear();
    moved_.clear();
    grouped_ = 0;
    bodies_.clear();
    for (size_t i = 0; i < items.size(); ++i) {
        const bool near = all.near[i] != 0;
        Kept& k = all.now[i];
        if (near) {
            asked += k.entity != 0;
            seen += k.entity != 0 && k.seen;
        } else if (!k.valid || k.posed || joined_.empty()) {
            continue;
        }
        if (k.looked != groupsMade_) findGroup(k);
        if (!near && !k.joined.group) continue;  // (what is in a group of near objects stays in it)
        if (k.mesh.indexCount < 3) continue;
        if (const MaterialLook& look = lookOf(k.material); look.transparent || (raysPass(look) && !items[i].values)) continue;
        if (near && k.entity && k.seen && (k.moves || k.carrier)) {
            LiveCarriers::Body& b = bodies_.emplace_back();
            b.entity = k.entity;
            b.now = LiveCarriers::Pose::of({k.position[0], k.position[1], k.position[2]}, k.position[3], k.scale[3], k.roll);
            b.before = LiveCarriers::Pose::of({k.was[0], k.was[1], k.was[2]}, k.was[3], k.was[4], k.was[5]);
            b.low = k.low;
            b.high = k.high;
            b.distance = k.distance;
        }
        if (k.moves || (!k.seen && !first && k.entity)) moved_.push_back({{k.position[0], k.position[1], k.position[2]}, k.radius});
        if (k.posed) {
            posed_.push_back(static_cast<uint32_t>(i));
            continue;
        }
        if (!k.entry) k.entry = &meshes_[k.mesh];
        Mesh& m = *k.entry;
        m.used = frame_;
        if (m.checked != frame_ + 1) {
            m.checked = frame_ + 1;
            SceneRenderer::MeshBuffers b;
            renderer_->meshBuffers(k.mesh.mesh, b);
            const uint32_t serial = renderer_->meshSerial(k.mesh.mesh);
            if (m.structure && m.serial != serial) {  // another mesh has this handle now, or it was loaded again
                device_->destroyAccelerationStructure(m.structure);
                m.structure = {};
                ++structures_;
            }
            if (m.serial != serial) m.tree.reset();
            m.serial = serial;
            m.vertices = device_->bufferAddress(b.vertices) + b.vertexOffset();
            m.indices = device_->bufferAddress(b.indices) + b.indexOffset() + uint64_t{k.mesh.firstIndex} * 4;
            m.triangles = k.mesh.indexCount / 3;
        }
        if (k.joined.group && staysInGroup(k, m, items[i], static_cast<uint32_t>(i))) {
            groups_[k.joined.group - 1]->near |= near;
            k.waited = false;
            ++grouped_;
            continue;
        }
        if (!near) continue;
        m.placed = frame_;
        // (a door whose tree comes some frames after it shut: only then does the light change)
        if (there(m) && k.waited && complete_) moved_.push_back({{k.position[0], k.position[1], k.position[2]}, k.radius});
        k.waited = !there(m);
        if (k.waited) waiting_.push_back(static_cast<uint32_t>(i));
        inside_.push_back(static_cast<uint32_t>(i));
    }
    replaced_ = !first && asked > 0 && seen * 2 < asked;
    std::erase_if(groupsHere_, [&](uint32_t n) {
        Group& g = *groups_[n];
        if (g.near) g.used = frame_;
        else g.here.clear();
        return !g.near;
    });
    planGroups();

    // the nearest characters (each with all of its parts); near meshes get their structures first
    const auto nearer = [&](uint32_t a, uint32_t b) { return all.now[a].distance < all.now[b].distance; };
    std::sort(posed_.begin(), posed_.end(), nearer);
    std::sort(waiting_.begin(), waiting_.end(), nearer);
    std::unordered_set<uint32_t> kept;
    std::erase_if(posed_, [&](uint32_t i) {
        const uint32_t entity = all.now[i].entity;
        if (kept.size() < settings.characters) kept.insert(entity);
        return !kept.contains(entity);
    });
    stats_.characters = static_cast<uint32_t>(kept.size());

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

// ================================================================================== groups of still objects

void LiveScene::findGroup(Kept& k) {
    k.looked = groupsMade_;
    k.joined = {};
    if (!k.valid || k.posed || !k.entity) return;
    const auto it = joined_.find(partOf(k.entity, k.mesh.firstIndex));
    if (it == joined_.end()) return;
    Group& g = *groups_[it->second.group - 1];
    Member& m = g.members[it->second.member];
    if (!(m.mesh == k.mesh)) return;  // (another part of the same object that begins at the same index)
    const Vec3 shift = g.origin - origin_;
    for (int c = 0; c < 12; ++c) {
        const bool place = c % 4 == 3;
        const float was = m.rows[c] + (place ? (&shift.x)[c / 4] : 0.0f);
        if (std::abs(was - k.rows[c]) > (place ? 2e-3f : 1e-4f * std::max(1.0f, std::abs(was)))) {
            leave(g, m);
            return;
        }
    }
    k.joined = it->second;
}

void LiveScene::leave(Group& g, Member& m) {
    joined_.erase(m.part);
    m.left = true;
    g.gone += m.triangles;
}

// Whether an object is still what its group was made with. Then the group stands for it.
bool LiveScene::staysInGroup(Kept& k, const Mesh& mesh, const DrawItem& item, uint32_t index) {
    const uint32_t at = k.joined.group - 1;
    Group& g = *groups_[at];
    Member& m = g.members[k.joined.member];
    if (!m.left && (m.serial != mesh.serial || item.values || ((g.mask & kCasts) != 0) != item.castShadows || (looks_[k.material].look.clip && !m.cut))) leave(g, m);
    if (m.left) {
        k.joined = {};
        return false;
    }
    if (g.here.empty()) {
        g.here.assign(g.members.size(), 0);
        g.near = false;
        groupsHere_.push_back(at);
    }
    g.here[k.joined.member] = index + 1;
    m.seen = frame_;
    return true;
}

// Which still objects should share a structure: neighbors, up to groupTriangles together. Now and then, and only once all meshes near
// the camera have their structures.
void LiveScene::planGroups() {
    if (!plans_.empty() && frame_ > plannedAt_ + kForgetFrames) plans_.clear();  // (the view they are for is gone)
    if (ownTree_ || !waiting_.empty() || !plans_.empty() || frame_ < plannedAt_ + kPlanFrames) return;
    plannedAt_ = frame_;
    if (settings_.groupTriangles == 0) return;
    ME_PROFILE_SCOPE("Render: live light groups");
    const uint64_t limit = settings_.groupTriangles;
    const std::vector<Kept>& kept = view_->now;
    const std::span<const DrawItem> items = renderer_->frameItems();
    struct Still {
        uint64_t part;
        uint32_t triangles, mask;
        Vec3 lo, hi;
    };
    std::vector<Still> all;
    std::unordered_set<uint64_t> listed;
    uint64_t triangles = 0;
    const auto add = [&](uint32_t i) {
        const Kept& k = kept[i];
        const uint64_t part = partOf(k.entity, k.mesh.firstIndex);
        if (!listed.insert(part).second) return;
        Still s{part, k.mesh.indexCount / 3, kSeen | (items[i].castShadows ? kCasts : 0u), {}, {}};
        Vec3 lo, hi;
        renderer_->meshBounds(k.mesh.mesh, lo, hi);
        const Vec3 middle = (lo + hi) * 0.5f, half = (hi - lo) * 0.5f;
        for (int r = 0; r < 3; ++r) {
            const float* m = k.rows + r * 4;
            const float at = m[0] * middle.x + m[1] * middle.y + m[2] * middle.z + m[3], reach = std::abs(m[0]) * half.x + std::abs(m[1]) * half.y + std::abs(m[2]) * half.z;
            (&s.lo.x)[r] = at - reach;
            (&s.hi.x)[r] = at + reach;
        }
        triangles += s.triangles;
        all.push_back(s);
    };
    for (const uint32_t i : inside_) kept[i].entry->users = 0;
    for (const uint32_t i : inside_) ++kept[i].entry->users;
    uint64_t copies = 0;
    for (const uint32_t i : inside_) {
        const Kept& k = kept[i];
        if (!k.entity || k.since + kStillFrames > frame_ || items[i].values || k.entry->triangles > limit || joined_.contains(partOf(k.entity, k.mesh.firstIndex))) continue;
        if (k.entry->users > 1) {
            if (copies + k.entry->triangles > kCopyTriangles || k.entry->triangles * uint64_t{k.entry->users} > kCopyTriangles / 8) continue;
            copies += k.entry->triangles;
        }
        add(i);
    }
    // what is worth the work: enough new ones, or groups that lost a good part of theirs
    bool worth = all.size() >= 8 || (all.size() >= 2 && triangles * 8 >= limit);
    for (const uint32_t n : groupsHere_) {
        Group& g = *groups_[n];
        for (Member& m : g.members)
            if (!m.left && m.seen + kForgetFrames < frame_) leave(g, m);
        worth |= uint64_t{g.gone} * 4 > g.triangles;
    }
    if (!worth) return;
    for (const uint32_t n : groupsHere_) {
        const Group& g = *groups_[n];
        if (uint64_t{g.gone} * 4 <= g.triangles && uint64_t{g.triangles} * 4 >= limit) continue;
        for (const uint32_t i : g.here)
            if (i) add(i - 1);
    }

    // Halves with the least surface times triangles, until the parts are small enough.
    std::vector<float> after;
    const auto divide = [&](const auto& self, std::span<Still> part) -> void {
        uint64_t sum = 0;
        for (const Still& s : part) sum += s.triangles;
        if (part.empty()) return;
        if (sum <= limit || part.size() == 1) {
            Plan p;
            p.mask = part.front().mask;
            for (const Still& s : part) p.parts.push_back(s.part);
            plans_.push_back(std::move(p));
            return;
        }
        struct Box {
            Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            void add(const Still& s) {
                lo = {std::min(lo.x, s.lo.x), std::min(lo.y, s.lo.y), std::min(lo.z, s.lo.z)};
                hi = {std::max(hi.x, s.hi.x), std::max(hi.y, s.hi.y), std::max(hi.z, s.hi.z)};
            }
            float area() const {
                const Vec3 d = hi - lo;
                return d.x * d.y + d.y * d.z + d.z * d.x;
            }
        };
        const auto sortBy = [&](int axis) {
            std::sort(part.begin(), part.end(), [axis](const Still& a, const Still& b) {
                const float x = (&a.lo.x)[axis] + (&a.hi.x)[axis], y = (&b.lo.x)[axis] + (&b.hi.x)[axis];
                return x != y ? x < y : a.part < b.part;
            });
        };
        float best = 1e38f;
        int axis = 0;
        size_t cut = part.size() / 2;
        for (int x = 0; x < 3; ++x) {
            sortBy(x);
            after.assign(part.size() + 1, 0.0f);
            Box right, left;
            float count = 0;
            for (size_t i = part.size() - 1; i > 0; --i) {
                right.add(part[i]);
                count += static_cast<float>(part[i].triangles);
                after[i] = right.area() * count;
            }
            count = 0;
            for (size_t i = 1; i < part.size(); ++i) {
                left.add(part[i - 1]);
                count += static_cast<float>(part[i - 1].triangles);
                if (const float cost = left.area() * count + after[i]; cost < best) {
                    best = cost;
                    axis = x;
                    cut = i;
                }
            }
        }
        sortBy(axis);
        self(self, part.first(cut));
        self(self, part.subspan(cut));
    };
    const auto shadowless = std::partition(all.begin(), all.end(), [](const Still& s) { return (s.mask & kCasts) != 0; });
    divide(divide, {all.begin(), shadowless});
    divide(divide, {shadowless, all.end()});
    planned_ = view_;
}

rhi::AccelerationGeometry LiveScene::geometryOf(const MeshKey& mesh, const SceneRenderer::MeshBuffers& b) const {
    rhi::AccelerationGeometry g;
    g.vertices = b.vertices;
    g.vertexOffset = b.vertexOffset();
    g.vertexStride = sizeof(MeshVertex);
    g.vertexCount = b.vertexCount;
    g.indices = b.indices;
    g.indexOffset = b.indexOffset() + uint64_t{mesh.firstIndex} * 4;
    g.indexCount = mesh.indexCount;
    g.opaque = false;  // (instances whose material has no holes say so themselves)
    return g;
}

// Makes a planned group of what is still there and still. From this frame on it stands for its objects.
LiveScene::Group* LiveScene::join(const Plan& plan, std::vector<rhi::AccelerationGeometry>& geometries) {
    std::vector<Kept>& kept = view_->now;
    const std::span<const DrawItem> items = renderer_->frameItems();
    std::unordered_map<uint64_t, uint32_t> found;
    found.reserve(plan.parts.size());
    for (const uint64_t p : plan.parts) found.emplace(p, 0);
    const auto look = [&](uint32_t i) {
        const Kept& k = kept[i];
        if (!k.entity || k.since + kStillFrames > frame_ || items[i].values || (kSeen | (items[i].castShadows ? kCasts : 0u)) != plan.mask) return;
        if (const auto it = found.find(partOf(k.entity, k.mesh.firstIndex)); it != found.end() && it->second == 0) it->second = i + 1;
    };
    for (const uint32_t n : groupsHere_)
        for (const uint32_t i : groups_[n]->here)
            if (i) look(i - 1);
    for (const uint32_t i : inside_) look(i);
    std::vector<uint32_t> members;
    for (const uint64_t p : plan.parts)
        if (const uint32_t i = found[p]) members.push_back(i - 1);

    auto g = std::make_unique<Group>();
    rhi::Buffer transforms;
    if (members.size() > 1) {
        const uint64_t bytes = members.size() * sizeof(Member::rows);
        transforms = device_->createBuffer({bytes, rhi::buffer_usage::AccelerationStructureInput | rhi::buffer_usage::DeviceAddress, rhi::Memory::Upload, "Live light group places"});
        if (!transforms) return nullptr;
        auto* rows = static_cast<uint8_t*>(device_->mapped(transforms));
        for (const uint32_t i : members) {
            const Kept& k = kept[i];
            SceneRenderer::MeshBuffers b;
            if (!renderer_->meshBuffers(k.mesh.mesh, b)) continue;
            rhi::AccelerationGeometry geometry = geometryOf(k.mesh, b);
            Member m;
            m.part = partOf(k.entity, k.mesh.firstIndex);
            m.mesh = k.mesh;
            m.serial = k.entry->serial;
            m.triangles = k.mesh.indexCount / 3;
            m.cut = looks_[k.material].look.clip;
            m.seen = frame_;
            std::copy_n(k.rows, 12, m.rows);
            geometry.opaque = !m.cut;
            geometry.transforms = transforms;
            geometry.transformOffset = g->members.size() * sizeof(m.rows);
            std::memcpy(rows + geometry.transformOffset, m.rows, sizeof(m.rows));
            geometries.push_back(geometry);
            g->triangles += m.triangles;
            g->here.push_back(i + 1);
            g->members.push_back(m);
        }
        device_->flush(transforms, 0, bytes);
        rhi::AccelerationStructureDesc desc;
        desc.geometries = geometries;
        desc.name = "Live light still objects";
        g->structure = device_->createAccelerationStructure(desc);
        device_->destroyBuffer(transforms);  // (once this frame is done)
    }
    // out of the groups they were in; one alone goes on with a structure of its own
    for (const uint32_t i : members)
        if (const auto it = joined_.find(partOf(kept[i].entity, kept[i].mesh.firstIndex)); it != joined_.end() && (g->structure || members.size() == 1)) {
            Group& old = *groups_[it->second.group - 1];
            if (g->structure && !old.here.empty()) old.here[it->second.member] = 0;
            leave(old, old.members[it->second.member]);
        }
    if (!g->structure) return nullptr;
    g->address = device_->accelerationStructureAddress(g->structure);
    g->origin = origin_;
    g->mask = plan.mask;
    g->used = frame_;
    g->near = true;
    ++groupsMade_;
    size_t place = 0;
    while (place < groups_.size() && groups_[place]) ++place;
    if (place == groups_.size()) groups_.emplace_back();
    std::unordered_set<uint32_t> taken;
    for (size_t n = 0; n < g->members.size(); ++n) {
        joined_[g->members[n].part] = {static_cast<uint32_t>(place + 1), static_cast<uint32_t>(n)};
        taken.insert(g->here[n] - 1);
    }
    std::erase_if(inside_, [&](uint32_t i) { return taken.contains(i); });
    std::erase_if(groupsHere_, [&](uint32_t n) { return std::none_of(groups_[n]->here.begin(), groups_[n]->here.end(), [](uint32_t i) { return i != 0; }); });
    groups_[place] = std::move(g);
    groupsHere_.push_back(static_cast<uint32_t>(place));
    return groups_[place].get();
}

void LiveScene::carry(const LiveCarriers& carriers) {
    const bool all = view_->carriers != carriers.version();  // (else only what moves can be news to this view)
    view_->carriers = carriers.version();
    if (!all && carriers.empty()) return;
    for (Kept& k : view_->now)
        if (all || k.moves) k.carrier = k.entity ? carriers.carrierOf(k.entity) : 0;
}

// What rays read about an object.
LiveInstance LiveScene::recordOf(const Kept& k, const MaterialLook& look, uint64_t vertices, uint64_t indices) {
    LiveInstance r;
    r.vertices = vertices;
    r.indices = indices;
    for (int c = 0; c < 3; ++c) {
        r.baseColor[c] = look.baseColor[c] * k.color[c];
        r.emission[c] = look.emission[c];
    }
    r.baseMap = look.baseMap;
    r.emissionMap = look.emissionMap;
    r.cutoff = look.cutoff;
    r.smoothness = look.vertexColor ? 0.25f : look.smoothness;  // (default.slang)
    r.flags = (look.vertexColor ? kVertexColor : 0u) | (look.twoSided ? kTwoSided : 0u) | (look.clip && look.baseMap ? kClip : 0u) | (k.moves ? kMoves : 0u) | (k.carrier << kCarrierShift);
    return r;
}

bool LiveScene::uploadGround(rhi::CommandList& cmd, GroundMesh& g) {
    using namespace rhi;
    const uint64_t vertexBytes = g.piece->vertices.size() * sizeof(MeshVertex), indexBytes = g.piece->indices.size() * 4;
    const BufferUsage usage = buffer_usage::DeviceAddress | buffer_usage::Storage | buffer_usage::TransferDst | (ownTree_ ? 0u : buffer_usage::AccelerationStructureInput);
    if (!reserve(g.vertices, vertexBytes, usage, Memory::GpuOnly, "Live light ground vertices") || !reserve(g.indices, indexBytes, usage, Memory::GpuOnly, "Live light ground indices") ||
        !reserve(g.staging, vertexBytes + indexBytes, buffer_usage::TransferSrc, Memory::Upload, "Live light ground upload"))
        return false;
    std::memcpy(g.staging.mapped, g.piece->vertices.data(), vertexBytes);
    std::memcpy(g.staging.mapped + vertexBytes, g.piece->indices.data(), indexBytes);
    device_->flush(g.staging.buffer, 0, vertexBytes + indexBytes);
    cmd.copyBuffer(g.staging.buffer, g.vertices.buffer, BufferCopy{0, 0, vertexBytes});
    cmd.copyBuffer(g.staging.buffer, g.indices.buffer, BufferCopy{vertexBytes, 0, indexBytes});
    return true;
}

// A tree over the objects may be some frames old: what it points at must still be what it was.
bool LiveScene::stillThere(const ShownList& shown) const {
    for (const Shown& m : shown.meshes) {
        SceneRenderer::MeshBuffers b;
        if (!renderer_->meshBuffers(m.mesh.mesh, b) || renderer_->meshSerial(m.mesh.mesh) != m.serial ||
            m.record.vertices != device_->bufferAddress(b.vertices) + b.vertexOffset() || m.record.indices != device_->bufferAddress(b.indices) + b.indexOffset() + uint64_t{m.mesh.firstIndex} * 4)
            return false;
    }
    return std::all_of(shown.ground.begin(), shown.ground.end(), [&](uint64_t id) { return ground_.contains(id); });
}

// What comes later, a few objects at a time, is something that moved: the patches around it wake.
void LiveScene::seeWhetherComplete(size_t objects) {
    constexpr uint32_t kLoading = 1200, kStopped = 20;  // frames
    constexpr uint32_t kPatience = 240;  // frames in which nothing came: a mesh there is no memory for never does
    if (complete_ && stats_.waiting * 2 > objects) complete_ = false;  // (another map)
    if (complete_) {
        // Still loading: what was there first was whole, but it was not all. When no more comes, light begins anew (LiveLight asks
        // whether the scene has just become complete).
        ++sinceComplete_;
        unchanged_ = objects == objectsBefore_ ? unchanged_ + 1 : 0;
        objectsBefore_ = objects;
        if (sinceComplete_ < kLoading && unchanged_ == kStopped && objects * 4 > objectsThen_ * 5) complete_ = false;
        return;
    }
    incomplete_ = stats_.waiting < waitingBefore_ ? 0 : incomplete_ + 1;
    waitingBefore_ = stats_.waiting;
    if ((objects > 0 && stats_.waiting == 0) || (incomplete_ > kPatience && stats_.waiting * 10 <= objects)) {
        complete_ = true;
        incomplete_ = 0;
        sinceComplete_ = unchanged_ = 0;
        objectsThen_ = objectsBefore_ = objects;
    }
}

// The scene without ray tracing units: trees of our own (LiveTree.h).
bool LiveScene::buildTree(rhi::CommandList& cmd) {
    using namespace rhi;
    const size_t index = nextSlot_ - 1;
    const std::vector<Kept>& kept = view_->now;
    const std::span<const DrawItem> items = renderer_->frameItems();
    cmd.barrier(MemoryBarrier{stage::Copy | stage::ComputeShader, access::TransferWrite | access::ShaderWrite, stage::Copy | stage::ComputeShader, access::TransferRead | access::ShaderRead});
    trees_.advance(cmd);
    for (const uint64_t id : groundHere_) {
        GroundMesh& g = ground_[id];
        if (g.tree || !g.piece) continue;
        if (uploadGround(cmd, g)) g.tree = trees_.build(g.piece);
    }
    for (const uint32_t i : waiting_) {
        Mesh& m = *kept[i].entry;
        SceneRenderer::MeshBuffers b;
        if (m.tree || trianglesLeft_ == 0 || !renderer_->meshBuffers(kept[i].mesh.mesh, b)) continue;
        trianglesLeft_ -= std::min<uint64_t>(trianglesLeft_, m.triangles);
        m.tree = trees_.read(cmd, b.vertices, b.vertexOffset(), b.vertexCount, b.indices, b.indexOffset() + uint64_t{kept[i].mesh.firstIndex} * 4, kept[i].mesh.indexCount);
    }
    cmd.barrier(MemoryBarrier{stage::Copy, access::TransferWrite, stage::ComputeShader, access::ShaderRead});

    // --- the view's objects
    auto known = std::make_shared<ShownList>();
    std::vector<LiveTree::Item> objects;
    objects.reserve(inside_.size() + groundHere_.size());
    known->objects.reserve(objects.capacity());
    std::unordered_set<const Mesh*> listed;
    const size_t total = inside_.size() + groundHere_.size();
    for (const uint32_t i : inside_) {
        const Kept& k = kept[i];
        const Mesh& m = *k.entry;
        if (!there(m)) {
            ++stats_.waiting;
            continue;
        }
        Shown s;
        s.material = k.material;
        s.mesh = k.mesh;
        s.serial = m.serial;
        s.ownValues = items[i].values != nullptr;
        std::copy_n(k.color, 3, s.color);
        s.record = recordOf(k, s.ownValues ? renderer_->materialLook(k.material, items[i].values) : looks_[k.material].look, m.vertices, m.indices);
        LiveTree::Item o;
        o.mesh = m.tree;
        std::copy_n(k.rows, 12, o.rows);
        o.mask = kSeen | (items[i].castShadows ? kCasts : 0u);
        o.clip = (s.record.flags & kClip) != 0;
        o.tag = static_cast<uint32_t>(known->objects.size());
        objects.push_back(std::move(o));
        if (listed.insert(&m).second) known->meshes.push_back(s);
        known->objects.push_back(s);
    }
    for (const uint64_t id : groundHere_) {
        const GroundMesh& g = ground_[id];
        if (!LiveTree::ready(g.tree)) {
            ++stats_.waiting;
            continue;
        }
        Shown s;
        s.record.vertices = device_->bufferAddress(g.vertices.buffer);
        s.record.indices = device_->bufferAddress(g.indices.buffer);
        s.record.flags = kVertexColor;
        const Vec3 at = g.piece->origin - WorldPosition(origin_);
        LiveTree::Item o;
        o.mesh = g.tree;
        const float rows[12] = {1, 0, 0, at.x, 0, 1, 0, at.y, 0, 0, 1, at.z};
        std::copy_n(rows, 12, o.rows);
        o.mask = kSeen | kCasts;
        o.tag = static_cast<uint32_t>(known->objects.size());
        objects.push_back(std::move(o));
        known->ground.push_back(id);
        known->objects.push_back(s);
    }
    seeWhetherComplete(total);

    const LiveTree::Scene* before = trees_.last(index);
    const bool now = before && before->valid && !stillThere(*static_cast<const ShownList*>(before->known.get()));
    tree_ = &trees_.scene(cmd, index, std::move(objects), std::move(known), origin_, now);
    if (!tree_->valid) return false;
    // --- what they look like, in the order of the tree. The material's part as it is now: its textures' places may have changed
    const ShownList& shown = *static_cast<const ShownList*>(tree_->known.get());
    if (!reserve(slot_->records, std::max<uint64_t>(tree_->items.size(), 256) * sizeof(LiveInstance), buffer_usage::Storage, Memory::Upload, "Live light instance looks")) return false;
    auto* records = reinterpret_cast<LiveInstance*>(slot_->records.mapped);
    for (size_t i = 0; i < tree_->items.size(); ++i) {
        const Shown& s = shown.objects[tree_->items[i].tag];
        LiveInstance record = s.record;
        if (s.mesh.indexCount != 0) {
            const MaterialLook& look = lookOf(s.material);
            record.baseMap = look.baseMap;
            record.emissionMap = look.emissionMap;
            for (int c = 0; c < 3 && !s.ownValues; ++c) {
                record.baseColor[c] = look.baseColor[c] * s.color[c];
                record.emission[c] = look.emission[c];
            }
        }
        std::memcpy(&records[i], &record, sizeof(record));
    }
    if (!tree_->items.empty()) device_->flush(slot_->records.buffer, 0, tree_->items.size() * sizeof(LiveInstance));
    stats_.instances = static_cast<uint32_t>(tree_->items.size());
    stats_.meshes = static_cast<uint32_t>(meshes_.size());
    for (const auto& [key, m] : meshes_) stats_.bytes += LiveTree::bytes(m.tree);
    return true;
}

bool LiveScene::build(rhi::CommandList& cmd) {
    using namespace rhi;
    ME_PROFILE_SCOPE("Render: live light structures");
    if (!view_) return false;
    if (ownTree_) return buildTree(cmd);
    const std::vector<Kept>& kept = view_->now;
    const std::span<const DrawItem> items = renderer_->frameItems();
    const uint64_t align = device_->caps().accelerationScratchAlignment;
    struct Build {
        AccelerationStructure structure;
        std::vector<AccelerationGeometry> geometries;
    };
    std::vector<Build> builds;
    // --- the ground's triangles onto the card
    for (const uint64_t id : groundHere_) {
        GroundMesh& g = ground_[id];
        if (g.structure || !g.piece) continue;
        AccelerationGeometry geometry;
        if (!uploadGround(cmd, g)) continue;
        geometry.vertices = g.vertices.buffer;
        geometry.vertexStride = sizeof(MeshVertex);
        geometry.vertexCount = static_cast<uint32_t>(g.piece->vertices.size());
        geometry.indices = g.indices.buffer;
        geometry.indexCount = static_cast<uint32_t>(g.piece->indices.size());
        AccelerationStructureDesc desc;
        desc.geometries = {&geometry, 1};
        desc.name = "Live light ground";
        g.structure = device_->createAccelerationStructure(desc);
        if (g.structure) builds.push_back({g.structure, {geometry}});
        g.built = static_cast<bool>(g.structure);
    }

    // --- structures of characters in this frame's pose, of meshes that have none yet
    struct PosedItem {
        AccelerationStructure structure;
        uint64_t vertices = 0, indices = 0;
    };
    std::vector<PosedItem> characters(posed_.size());
    for (size_t n = 0; n < posed_.size(); ++n) {
        const Kept& k = kept[posed_[n]];
        SceneRenderer::MeshBuffers b;
        if (!renderer_->meshBuffers(k.mesh.mesh, b)) continue;
        AccelerationGeometry geometry = geometryOf(k.mesh, b);
        if (!renderer_->skinnedVertices(posed_[n], frameIndex_, geometry.vertices, geometry.vertexOffset)) continue;
        if (n >= slot_->posed.size()) slot_->posed.resize(n + 1);
        Posed& p = slot_->posed[n];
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
        builds.push_back({p.structure, {geometry}});
        characters[n] = {p.structure, device_->bufferAddress(geometry.vertices) + geometry.vertexOffset, device_->bufferAddress(geometry.indices) + geometry.indexOffset};
    }
    for (const uint32_t i : waiting_) {
        const Kept& k = kept[i];
        Mesh& m = *k.entry;
        if (m.structure) continue;  // (an item before this one had it built)
        SceneRenderer::MeshBuffers b;
        if (trianglesLeft_ == 0 || !renderer_->meshBuffers(k.mesh.mesh, b)) {
            ++stats_.waiting;
            continue;
        }
        const AccelerationGeometry geometry = geometryOf(k.mesh, b);
        trianglesLeft_ -= std::min<uint64_t>(trianglesLeft_, m.triangles);
        AccelerationStructureDesc desc;
        desc.geometries = {&geometry, 1};
        desc.name = "Live light mesh";
        m.structure = device_->createAccelerationStructure(desc);
        m.address = m.structure ? device_->accelerationStructureAddress(m.structure) : 0;
        if (m.structure) builds.push_back({m.structure, {geometry}});
    }

    // (what is in a group counts as before: a building that was joined is not another map)
    seeWhetherComplete(inside_.size() + grouped_ + groundHere_.size());
    if (!waiting_.empty()) std::erase_if(inside_, [&](uint32_t i) { return !kept[i].entry->structure; });

    // --- one of the planned groups
    if (!plans_.empty() && planned_ == view_ && waiting_.empty()) {
        Build b;
        if (const Group* g = join(plans_.back(), b.geometries)) {
            b.structure = g->structure;
            builds.push_back(std::move(b));
        }
        plans_.pop_back();
    }

    // --- the view's objects
    const uint32_t most = static_cast<uint32_t>(inside_.size() + posed_.size() + groundHere_.size() + groupsHere_.size());
    size_t inGroups = 0;
    for (const uint32_t n : groupsHere_) inGroups += groups_[n]->members.size();
    if (!slot_->top || slot_->capacity < most) {
        if (slot_->top) device_->destroyAccelerationStructure(slot_->top);
        slot_->capacity = std::max({most, slot_->capacity * 2, 256u});
        AccelerationStructureDesc desc;
        desc.topLevel = true;
        desc.maxInstances = slot_->capacity;
        desc.name = "Live light scene";
        slot_->top = device_->createAccelerationStructure(desc);
        slot_->holds.clear();
    }
    if (!slot_->top) return false;
    if (!reserve(slot_->places, uint64_t{slot_->capacity} * sizeof(AccelerationInstance), kInput, Memory::Upload, "Live light instances") ||
        !reserve(slot_->records, (slot_->capacity + inGroups) * sizeof(LiveInstance), buffer_usage::Storage, Memory::Upload, "Live light instance looks") ||
        (inGroups && !reserve(slot_->transforms, inGroups * sizeof(Member::rows), buffer_usage::Storage | buffer_usage::DeviceAddress, Memory::Upload, "Live light group transforms")))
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

    objects_.resize(most);
    auto* places = objects_.data();
    auto* records = reinterpret_cast<LiveInstance*>(slot_->records.mapped);
    const auto write = [&](uint32_t at, uint64_t structure, const float rows[12], uint32_t mask, const LiveInstance& look) {
        AccelerationInstance p;
        std::copy_n(rows, 12, p.transform);
        p.customIndex = at;
        p.mask = mask;
        p.flags = acceleration_instance::DisableCulling | (look.flags & kClip ? 0u : acceleration_instance::ForceOpaque);
        p.structure = structure;
        std::memcpy(&places[at], &p, sizeof(p));
        std::memcpy(&records[at], &look, sizeof(look));
    };
    const auto writeItem = [&](uint32_t at, const Kept& k, const DrawItem& item, const MaterialLook& look, uint64_t structure, uint64_t vertices, uint64_t indices) {
        write(at, structure, k.rows, kSeen | (item.castShadows ? kCasts : 0u), recordOf(k, look, vertices, indices));
    };
    JobSystem::instance().parallelFor(inside_.size(), kItemGrain, [&](size_t begin, size_t end, unsigned) {
        for (size_t at = begin; at < end; ++at) {
            const uint32_t i = inside_[at];
            const Kept& k = kept[i];
            const Mesh& m = *k.entry;
            if (!items[i].values) writeItem(static_cast<uint32_t>(at), k, items[i], looks_[k.material].look, m.address, m.vertices, m.indices);
        }
    });
    for (size_t at = 0; at < inside_.size(); ++at) {  // values of their own: the renderer looks them up, on this thread
        const uint32_t i = inside_[at];
        if (!items[i].values) continue;
        const Mesh& m = *kept[i].entry;
        writeItem(static_cast<uint32_t>(at), kept[i], items[i], renderer_->materialLook(kept[i].material, items[i].values), m.address, m.vertices, m.indices);
    }
    uint32_t count = static_cast<uint32_t>(inside_.size());
    for (size_t n = 0; n < posed_.size(); ++n) {
        if (!characters[n].structure) continue;
        const size_t i = posed_[n];
        writeItem(count++, kept[i], items[i], renderer_->materialLook(kept[i].material, items[i].values), device_->accelerationStructureAddress(characters[n].structure), characters[n].vertices,
                  characters[n].indices);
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
        write(count++, device_->accelerationStructureAddress(g.structure), rows, kSeen | kCasts, r);
    }
    // the groups: an instance each, whose index says where the looks of its objects begin
    uint32_t looks = count, grouped = 0;
    for (const uint32_t n : groupsHere_) {
        const Group& g = *groups_[n];
        const Vec3 at = g.origin - origin_;
        const float rows[12] = {1, 0, 0, at.x, 0, 1, 0, at.y, 0, 0, 1, at.z};
        AccelerationInstance p;
        std::copy_n(rows, 12, p.transform);
        uint32_t first = looks;
        for (const uint32_t here : g.here) {
            LiveInstance look;
            look.flags = kGone;
            if (here) {
                const Kept& k = kept[here - 1];
                look = recordOf(k, looks_[k.material].look, k.entry->vertices, k.entry->indices);
                look.place = grouped + 1;
                std::memcpy(slot_->transforms.mapped + uint64_t{grouped++} * sizeof(k.rows), k.rows, sizeof(k.rows));
            } else {
                first |= kSomeGone;
            }
            std::memcpy(&records[looks++], &look, sizeof(look));
        }
        p.customIndex = first;
        p.mask = g.mask;
        p.flags = acceleration_instance::DisableCulling;
        p.structure = g.address;
        objects_[count++] = p;
    }
    slot_->transformsAddress = grouped ? device_->bufferAddress(slot_->transforms.buffer) : 0;
    if (grouped) device_->flush(slot_->transforms.buffer, 0, uint64_t{grouped} * sizeof(Member::rows));
    if (count) {
        device_->flush(slot_->records.buffer, 0, uint64_t{looks} * sizeof(LiveInstance));
    }

    // Nothing moved since this slot's last build: its structure is still right. (Compared in the CPU's own memory, not in the card's.)
    if (!builds.empty()) ++structures_;
    objects_.resize(count);
    const auto same = [&] {
        return slot_->structures == structures_ && slot_->holds.size() == count && (count == 0 || std::memcmp(slot_->holds.data(), objects_.data(), count * sizeof(AccelerationInstance)) == 0);
    };
    // --- the builds: after the copies and the skinning, a scratch buffer full at a time
    cmd.barrier(MemoryBarrier{stage::Copy | stage::ComputeShader, access::TransferWrite | access::ShaderWrite,
                              stage::AccelerationStructureBuild | stage::ComputeShader, access::ShaderRead});
    if (!same()) {
        if (count) {
            std::memcpy(slot_->places.mapped, objects_.data(), count * sizeof(AccelerationInstance));
            device_->flush(slot_->places.buffer, 0, uint64_t{count} * sizeof(AccelerationInstance));
        }
        slot_->holds.swap(objects_);
        slot_->structures = structures_;
        built(cmd, stage::AccelerationStructureBuild);  // (another view or the last frame used the scratch memory)
        uint64_t used = 0;
        for (const Build& b : builds) {
            const uint64_t bytes = (device_->accelerationScratchSize(b.structure) + align - 1) / align * align;
            if (used + bytes > room) {
                built(cmd, stage::AccelerationStructureBuild);
                used = 0;
            }
            cmd.buildBottomLevel(b.structure, b.geometries, scratch_.buffer, start + used);
            used += bytes;
        }
        if (!builds.empty()) built(cmd, stage::AccelerationStructureBuild);
        cmd.buildTopLevel(slot_->top, slot_->places.buffer, 0, count, scratch_.buffer, start);
        built(cmd, stage::ComputeShader);
    }
    stats_.instances = count;
    stats_.groups = static_cast<uint32_t>(groupsHere_.size());
    stats_.grouped = grouped;
    for (const auto& g : groups_)
        if (g) stats_.bytes += device_->accelerationStructureSize(g->structure);
    stats_.meshes = static_cast<uint32_t>(meshes_.size());
    for (const auto& [key, m] : meshes_)
        if (m.structure) stats_.bytes += device_->accelerationStructureSize(m.structure);
    return true;
}

}  // namespace me::render
