#include "MeshArena.h"

#include <span>

#include "me/assets/Mesh.h"
#include "me/core/Log.h"

namespace me::render {

namespace {
constexpr uint32_t kVertexStride = sizeof(MeshVertex), kIndexStride = sizeof(uint32_t);
constexpr uint64_t kFirstBytes = 1u << 20;  // what a page starts with: previews have a few small meshes
constexpr uint64_t kGrowBytes = 16u << 20;  // the most a page grows at once: doubling up to the end left half of a big page empty
}  // namespace

bool MeshArena::fits(const Side& side, uint64_t count, uint32_t stride) const {
    if (count == 0) return true;
    const uint64_t needed = side.ranges.capacityFor(count);
    // an empty side takes a mesh of any size (a page of its own)
    return needed <= side.ranges.capacity() || needed * stride <= pageBytes_ || side.ranges.capacity() == 0;
}

bool MeshArena::reserve(Side& side, uint64_t count, uint32_t stride, const char* name, rhi::BufferUsage usage) {
    if (count == 0) return true;
    const uint64_t needed = side.ranges.capacityFor(count), old = side.ranges.capacity();
    if (needed <= old) return true;
    uint64_t capacity = std::max(old + std::min(old, kGrowBytes / stride), kFirstBytes / stride);
    capacity = std::max(std::min(capacity, pageBytes_ / stride), needed);
    const rhi::Buffer bigger = device_.createBuffer({capacity * stride, usage, rhi::Memory::GpuOnly, name});
    if (!bigger) return false;
    if (side.buffer) {
        const rhi::Buffer from = side.buffer;
        device_.submitAsync([&](rhi::CommandList& cmd) {
            const rhi::BufferCopy all{0, 0, old * stride};
            cmd.copyBuffer(from, bigger, std::span<const rhi::BufferCopy>(&all, 1));
            uploadBarrier(cmd, device_.caps().rayQuery);
        });
        device_.destroyBuffer(from);  // (deferred: draws recorded this frame still use it)
        ++grown_;
    }
    side.buffer = bigger;
    side.ranges.grow(capacity);
    return true;
}

void MeshArena::uploadBarrier(rhi::CommandList& cmd, bool rayQuery) {
    // (ShaderRead is also what builds of ray tracing structures read their triangles with)
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite,
                                   rhi::stage::VertexAttributeInput | rhi::stage::IndexInput | rhi::stage::ComputeShader | rhi::stage::Copy |
                                       (rayQuery ? rhi::stage::AccelerationStructureBuild : rhi::stage::None),
                                   rhi::access::VertexAttributeRead | rhi::access::IndexRead | rhi::access::ShaderRead | rhi::access::TransferRead |
                                       rhi::access::TransferWrite});
}

bool MeshArena::allocateIn(uint32_t page, uint32_t vertexCount, uint32_t indexCount, Range& out) {
    Page& p = (*pages_)[page];
    if (!fits(p.vertices, vertexCount, kVertexStride) || !fits(p.indices, indexCount, kIndexStride)) return false;
    // device addresses / storage: visual effects read vertices and indices in compute (Position: Mesh)
    const rhi::BufferUsage usage = rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc | rhi::buffer_usage::DeviceAddress |
                                   rhi::buffer_usage::Storage | (device_.caps().rayQuery ? rhi::buffer_usage::AccelerationStructureInput : 0u);
    if (!reserve(p.vertices, vertexCount, kVertexStride, "Mesh arena vertices", usage | rhi::buffer_usage::Vertex) ||
        !reserve(p.indices, indexCount, kIndexStride, "Mesh arena indices", usage | rhi::buffer_usage::Index))
        return false;
    out.page = page;
    out.firstVertex = vertexCount ? static_cast<uint32_t>(p.vertices.ranges.allocate(vertexCount)) : 0;
    out.firstIndex = static_cast<uint32_t>(p.indices.ranges.allocate(indexCount));
    out.vertexCount = vertexCount;
    out.indexCount = indexCount;
    return true;
}

bool MeshArena::allocate(uint32_t vertexCount, uint32_t indexCount, Range& out) {
    if (indexCount == 0) return false;
    for (uint32_t page = 0; page < pages_->size(); ++page)
        if (allocateIn(page, vertexCount, indexCount, out)) return true;
    pages_->emplace_back();
    if (allocateIn(static_cast<uint32_t>(pages_->size() - 1), vertexCount, indexCount, out)) return true;
    // out of memory: the caller tries buffers of the mesh's size
    if (const rhi::Buffer half = pages_->back().vertices.buffer) device_.destroyBuffer(half);
    pages_->pop_back();
    return false;
}

void MeshArena::release(const Range& range) {
    if (range.page == kNoPage) return;
    device_.defer([pages = pages_, range] {
        if (range.page >= pages->size()) return;  // (shut down meanwhile)
        Page& p = (*pages)[range.page];
        p.vertices.ranges.release(range.firstVertex, range.vertexCount);
        p.indices.ranges.release(range.firstIndex, range.indexCount);
    });
}

void MeshArena::trim() {
    for (Page& p : *pages_) {
        if (p.vertices.ranges.used() || p.indices.ranges.used()) continue;
        if (p.vertices.buffer) device_.destroyBuffer(p.vertices.buffer);
        if (p.indices.buffer) device_.destroyBuffer(p.indices.buffer);
        p = Page{};
    }
}

void MeshArena::shutdown() {
    for (Page& p : *pages_) {
        if (p.vertices.buffer) device_.destroyBuffer(p.vertices.buffer);
        if (p.indices.buffer) device_.destroyBuffer(p.indices.buffer);
    }
    pages_->clear();
}

MeshArena::Stats MeshArena::stats() const {
    Stats s;
    s.grown = grown_;
    for (const Page& p : *pages_) {
        if (p.vertices.buffer || p.indices.buffer) ++s.pages;
        s.usedBytes += p.vertices.ranges.used() * kVertexStride + p.indices.ranges.used() * kIndexStride;
        s.bytes += p.vertices.ranges.capacity() * kVertexStride + p.indices.ranges.capacity() * kIndexStride;
    }
    return s;
}

}  // namespace me::render
