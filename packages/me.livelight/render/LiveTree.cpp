#include "LiveTree.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>

#include "me/core/Profiler.h"
#include "me/rhi/CommandList.h"

namespace me::render {
namespace {

constexpr uint64_t kUploadPerFrame = 32ull << 20;  // of trees that are done
constexpr size_t kAtOnce = 256;                    // so few objects are put into a tree right in the frame
constexpr uint32_t kMaxLeaf = 3;

using raytracing::Bounds;
using raytracing::WideBvh;
using raytracing::WideNode;

// Three uint4 per triangle in the order of the leaves: a corner each, the first with the triangle's number.
struct Corner {
    float at[3];
    uint32_t triangle;
};
static_assert(sizeof(Corner) == 16);

void inverseOf(const float m[12], float out[12]) {
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    const float s = std::abs(det) > 1e-30f ? 1.0f / det : 0.0f;
    const float r[9] = {(e * i - f * h) * s, (c * h - b * i) * s, (b * f - c * e) * s, (f * g - d * i) * s, (a * i - c * g) * s,
                        (c * d - a * f) * s, (d * h - e * g) * s, (b * g - a * h) * s, (a * e - b * d) * s};
    for (int k = 0; k < 3; ++k) {
        for (int j = 0; j < 3; ++j) out[k * 4 + j] = r[k * 3 + j];
        out[k * 4 + 3] = -(r[k * 3] * m[3] + r[k * 3 + 1] * m[7] + r[k * 3 + 2] * m[11]);
    }
}

}  // namespace

struct LiveTree::Mesh {
    rhi::Device* device = nullptr;
    // where its triangles come from: a copy that arrives with the frame `copied`, or the ground's
    rhi::Buffer copy = {};
    uint64_t copied = 0;
    uint32_t vertexCount = 0, indexCount = 0;
    std::shared_ptr<const LiveGroundPiece> piece;
    // built by the job
    std::vector<WideNode> nodes;
    std::vector<Corner> corners;
    Bounds bounds;
    JobSystem::Handle job;
    std::atomic<bool> built = false;
    // on the card
    rhi::Buffer buffer = {};
    uint64_t nodesAt = 0, cornersAt = 0;  // addresses
    uint64_t bytes = 0;

    ~Mesh() {
        if (copy) device->destroyBuffer(copy);
        if (buffer) device->destroyBuffer(buffer);
    }
    void build(const MeshVertex* vertices, const uint32_t* indices) {
        const uint32_t triangles = indexCount / 3;
        std::vector<Bounds> boxes(triangles);
        const auto corner = [&](uint32_t i) {
            const uint32_t v = indices[i];
            const float* p = vertices[v < vertexCount ? v : 0].position;
            return Vec3{p[0], p[1], p[2]};
        };
        for (uint32_t t = 0; t < triangles; ++t)
            for (uint32_t c = 0; c < 3; ++c) boxes[t].add(corner(t * 3 + c));
        WideBvh tree = raytracing::buildWideBvh(boxes, kMaxLeaf);
        nodes = std::move(tree.nodes);
        bounds = tree.bounds;
        corners.resize(tree.order.size() * 3);
        for (size_t i = 0; i < tree.order.size(); ++i)
            for (uint32_t c = 0; c < 3; ++c) {
                const Vec3 p = corner(tree.order[i] * 3 + c);
                corners[i * 3 + c] = {{p.x, p.y, p.z}, tree.order[i]};
            }
    }
};

struct LiveTree::TopJob {
    std::vector<Item> items;
    std::shared_ptr<const void> known;
    Vec3 origin;
    std::vector<WideNode> nodes;
    std::vector<uint32_t> order;
    std::vector<LiveTreeInstance> instances;
    JobSystem::Handle handle;
    std::atomic<bool> done = false;

    void run() {
        std::vector<Bounds> boxes(items.size());
        for (size_t i = 0; i < items.size(); ++i) {
            const Bounds& b = items[i].mesh->bounds;
            if (b.empty()) {
                boxes[i].add(Vec3{items[i].rows[3], items[i].rows[7], items[i].rows[11]});
                continue;
            }
            for (int c = 0; c < 8; ++c) {
                const Vec3 p{c & 1 ? b.max.x : b.min.x, c & 2 ? b.max.y : b.min.y, c & 4 ? b.max.z : b.min.z};
                const float* r = items[i].rows;
                boxes[i].add(Vec3{r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3], r[4] * p.x + r[5] * p.y + r[6] * p.z + r[7], r[8] * p.x + r[9] * p.y + r[10] * p.z + r[11]});
            }
        }
        WideBvh tree = raytracing::buildWideBvh(boxes, 1);
        nodes = std::move(tree.nodes);
        order = std::move(tree.order);
        instances.resize(order.size());
        for (size_t i = 0; i < order.size(); ++i) {
            const Item& item = items[order[i]];
            LiveTreeInstance& out = instances[i];
            std::copy_n(item.rows, 12, out.toWorld);
            inverseOf(item.rows, out.toObject);
            out.nodes = item.mesh->nodesAt;
            out.triangles = item.mesh->cornersAt;
            out.mask = item.mask;
            out.clip = item.clip ? 1u : 0u;
        }
        done.store(true, std::memory_order_release);
    }
};

void LiveTree::destroy(rhi::Buffer& b) {
    if (b) device_->destroyBuffer(b);
    b = {};
}

void LiveTree::shutdown() {
    if (!device_) return;
    for (const MeshRef& m : pending_)
        if (m->job.valid()) JobSystem::instance().wait(m->job);
    pending_.clear();
    for (const auto& v : views_) {
        if (v->job && v->job->handle.valid()) JobSystem::instance().wait(v->job->handle);
        for (Memory& m : v->memory) {
            destroy(m.card);
            destroy(m.staging);
        }
    }
    views_.clear();
    device_ = nullptr;
}

bool LiveTree::ready(const MeshRef& mesh) { return mesh && mesh->nodesAt != 0; }
uint64_t LiveTree::bytes(const MeshRef& mesh) { return mesh ? mesh->bytes : 0; }

LiveTree::MeshRef LiveTree::read(rhi::CommandList& cmd, rhi::Buffer vertices, uint64_t vertexOffset, uint32_t vertexCount, rhi::Buffer indices, uint64_t indexOffset,
                                 uint32_t indexCount) {
    auto m = std::make_shared<Mesh>();
    m->device = device_;
    m->vertexCount = vertexCount;
    m->indexCount = indexCount;
    const uint64_t vertexBytes = uint64_t{vertexCount} * sizeof(MeshVertex), indexBytes = uint64_t{indexCount} * 4;
    m->copy = device_->createBuffer({vertexBytes + indexBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Live light mesh read back"});
    if (!m->copy) return nullptr;
    m->copied = device_->frameNumber();
    cmd.copyBuffer(vertices, m->copy, rhi::BufferCopy{vertexOffset, 0, vertexBytes});
    cmd.copyBuffer(indices, m->copy, rhi::BufferCopy{indexOffset, vertexBytes, indexBytes});
    pending_.push_back(m);
    return m;
}

LiveTree::MeshRef LiveTree::build(std::shared_ptr<const LiveGroundPiece> piece) {
    auto m = std::make_shared<Mesh>();
    m->device = device_;
    m->vertexCount = static_cast<uint32_t>(piece->vertices.size());
    m->indexCount = static_cast<uint32_t>(piece->indices.size());
    m->piece = std::move(piece);
    pending_.push_back(m);
    return m;
}

void LiveTree::advance(rhi::CommandList& cmd) {
    if (pending_.empty()) return;
    ME_PROFILE_SCOPE("Render: live light trees");
    const uint64_t frame = device_->frameNumber();
    uint64_t left = kUploadPerFrame;
    bool copied = false;
    std::erase_if(pending_, [&](const MeshRef& m) {
        if (!m->job.valid()) {
            if (m.use_count() == 1) return true;  // (nobody wants it any more)
            if (!m->piece) {
                if (m->copied + rhi::Device::kFramesInFlight > frame) return false;  // still on its way
                device_->invalidate(m->copy, 0, uint64_t{m->vertexCount} * sizeof(MeshVertex) + uint64_t{m->indexCount} * 4);
            }
            m->job = JobSystem::instance().run(
                [m = m.get()] {  // (pending_ keeps it until it is built)
                    if (m->piece) m->build(m->piece->vertices.data(), m->piece->indices.data());
                    else {
                        const auto* from = static_cast<const uint8_t*>(m->device->mapped(m->copy));
                        m->build(reinterpret_cast<const MeshVertex*>(from), reinterpret_cast<const uint32_t*>(from + size_t{m->vertexCount} * sizeof(MeshVertex)));
                    }
                    m->built.store(true, std::memory_order_release);
                },
                JobSystem::Priority::Background);
            return false;
        }
        if (!m->built.load(std::memory_order_acquire) || left == 0) return false;
        if (m->copy) device_->destroyBuffer(std::exchange(m->copy, {}));
        m->piece.reset();
        const uint64_t nodeBytes = (m->nodes.size() * sizeof(WideNode) + 15) / 16 * 16, bytes = nodeBytes + std::max<uint64_t>(m->corners.size() * sizeof(Corner), 48);
        rhi::Buffer staging = device_->createBuffer({bytes, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Live light tree upload"});
        m->buffer = device_->createBuffer({bytes, rhi::buffer_usage::TransferDst | rhi::buffer_usage::Storage | rhi::buffer_usage::DeviceAddress, rhi::Memory::GpuOnly, "Live light tree"});
        if (staging && m->buffer) {
            auto* to = static_cast<uint8_t*>(device_->mapped(staging));
            std::memcpy(to, m->nodes.data(), m->nodes.size() * sizeof(WideNode));
            if (!m->corners.empty()) std::memcpy(to + nodeBytes, m->corners.data(), m->corners.size() * sizeof(Corner));
            device_->flush(staging, 0, bytes);
            cmd.copyBuffer(staging, m->buffer, rhi::BufferCopy{0, 0, bytes});
            m->nodesAt = device_->bufferAddress(m->buffer);
            m->cornersAt = m->nodesAt + nodeBytes;
            m->bytes = bytes;
            copied = true;
        }
        if (staging) device_->destroyBuffer(staging);
        m->nodes = {};
        m->corners = {};
        left -= std::min(left, bytes);
        return true;
    });
    if (copied) cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::ComputeShader, rhi::access::ShaderRead});
}

bool LiveTree::install(rhi::CommandList& cmd, View& view) {
    TopJob& job = *view.job;
    const uint64_t nodeBytes = (job.nodes.size() * sizeof(WideNode) + 15) / 16 * 16, instanceBytes = job.instances.size() * sizeof(LiveTreeInstance);
    const uint64_t bytes = nodeBytes + std::max<uint64_t>(instanceBytes, sizeof(LiveTreeInstance));
    // memory no frame in flight reads
    const uint64_t now = device_->frameNumber() + 1;
    size_t at = 0;
    while (at < view.memory.size() && view.memory[at].used != 0 && view.memory[at].used + rhi::Device::kFramesInFlight > now) ++at;
    if (at == view.memory.size()) view.memory.emplace_back();
    Memory& m = view.memory[at];
    if (m.size < bytes) {
        destroy(m.card);
        destroy(m.staging);
        m.size = std::max<uint64_t>(bytes + bytes / 2, 64 << 10);
        m.card = device_->createBuffer({m.size, rhi::buffer_usage::TransferDst | rhi::buffer_usage::Storage | rhi::buffer_usage::DeviceAddress, rhi::Memory::GpuOnly, "Live light scene tree"});
        m.staging = device_->createBuffer({m.size, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Live light scene tree upload"});
        m.mapped = m.staging ? static_cast<uint8_t*>(device_->mapped(m.staging)) : nullptr;
        if (!m.card || !m.mapped) {
            destroy(m.card);
            destroy(m.staging);
            m = Memory{};
            return false;
        }
    }
    std::memcpy(m.mapped, job.nodes.data(), job.nodes.size() * sizeof(WideNode));
    if (instanceBytes) std::memcpy(m.mapped + nodeBytes, job.instances.data(), instanceBytes);
    device_->flush(m.staging, 0, nodeBytes + instanceBytes);
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderRead, rhi::stage::Copy, rhi::access::TransferWrite});
    cmd.copyBuffer(m.staging, m.card, rhi::BufferCopy{0, 0, nodeBytes + instanceBytes});
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::ComputeShader, rhi::access::ShaderRead});
    view.at = at;
    Scene& s = view.shown;
    s.nodes = device_->bufferAddress(m.card);
    s.instances = s.nodes + nodeBytes;
    s.origin = job.origin;
    s.known = job.known;
    s.items.resize(job.order.size());
    for (size_t i = 0; i < job.order.size(); ++i) s.items[i] = job.items[job.order[i]];
    s.valid = true;
    return true;
}

const LiveTree::Scene& LiveTree::scene(rhi::CommandList& cmd, size_t index, std::vector<Item>&& items, std::shared_ptr<const void> known, Vec3 origin, bool now) {
    ME_PROFILE_SCOPE("Render: live light scene tree");
    while (views_.size() <= index) views_.push_back(std::make_unique<View>());
    View& v = *views_[index];
    if (v.job && (now || v.job->done.load(std::memory_order_acquire))) {
        if (v.job->handle.valid()) JobSystem::instance().wait(v.job->handle);
        if (!now && !install(cmd, v)) v.shown.valid = false;
        v.job.reset();
    }
    const bool same = !now && v.shown.valid && lengthSq(v.madeOrigin - origin) == 0.0f && v.made == items;
    if (!v.job && same) v.shown.known = std::move(known);
    if (!v.job && !same) {
        v.job = std::make_shared<TopJob>();
        v.made = items;
        v.madeOrigin = origin;
        v.job->items = std::move(items);
        v.job->known = std::move(known);
        v.job->origin = origin;
        if (now || !v.shown.valid || v.made.size() <= kAtOnce) {
            v.job->run();
            if (!install(cmd, v)) v.shown.valid = false;
            v.job.reset();
        }
        else v.job->handle = JobSystem::instance().run([job = v.job.get()] { job->run(); });
    }
    if (v.shown.valid) v.memory[v.at].used = device_->frameNumber() + 1;
    return v.shown;
}

}  // namespace me::render
