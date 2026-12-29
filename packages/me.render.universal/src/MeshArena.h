#pragma once
// The mesh arena (docs/design/mesh-arena.md): the vertices and indices of static meshes in shared buffers, so that one
// multi-draw indirect call covers different meshes (src/GpuDriven.cpp) and passes bind buffers once instead of per mesh.
//
// A page is one vertex and one index buffer. Each starts small and doubles (a GPU copy) up to the page size (Project
// Settings > Rendering > Mesh arena); then another page is added. A mesh that is bigger than a page gets a page of its
// own size. Ranges of dropped meshes are used again once the GPU is done with them.
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <vector>

#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

// Which elements of a buffer are taken. Best fit; neighbouring free ranges are joined.
class RangeAllocator {
public:
    static constexpr uint64_t kNone = UINT64_MAX;
    uint64_t capacity() const { return capacity_; }
    uint64_t used() const { return used_; }
    // More room at the end (never less).
    void grow(uint64_t capacity) {
        if (capacity <= capacity_) return;
        const uint64_t added = capacity - capacity_;
        insert(capacity_, added);
        capacity_ = capacity;
    }
    uint64_t allocate(uint64_t count) {
        auto best = free_.end();
        for (auto it = free_.begin(); it != free_.end(); ++it)
            if (it->second >= count && (best == free_.end() || it->second < best->second)) best = it;
        if (count == 0 || best == free_.end()) return kNone;
        const uint64_t first = best->first, rest = best->second - count;
        free_.erase(best);
        if (rest) free_.emplace(first + count, rest);
        used_ += count;
        return first;
    }
    void release(uint64_t first, uint64_t count) {
        if (count == 0) return;
        insert(first, count);
        used_ -= count;
    }
    // The capacity at which allocate(count) succeeds: today's when a free range is big enough.
    uint64_t capacityFor(uint64_t count) const {
        for (const auto& [first, size] : free_)
            if (size >= count) return capacity_;
        uint64_t tail = 0;  // free at the end: growing makes it longer
        if (!free_.empty())
            if (const auto last = std::prev(free_.end()); last->first + last->second == capacity_) tail = last->second;
        return capacity_ + count - tail;
    }
    size_t freeRanges() const { return free_.size(); }

private:
    void insert(uint64_t first, uint64_t count) {
        auto next = free_.lower_bound(first);
        if (next != free_.begin()) {
            const auto before = std::prev(next);
            if (before->first + before->second == first) {
                first = before->first;
                count += before->second;
                free_.erase(before);
            }
        }
        if (next != free_.end() && first + count == next->first) {
            count += next->second;
            free_.erase(next);
        }
        free_.emplace(first, count);
    }
    std::map<uint64_t, uint64_t> free_;  // first -> count
    uint64_t capacity_ = 0, used_ = 0;
};

class MeshArena {
public:
    static constexpr uint32_t kNoPage = UINT32_MAX;
    struct Range {
        uint32_t page = kNoPage;
        uint32_t firstVertex = 0, vertexCount = 0;
        uint32_t firstIndex = 0, indexCount = 0;
    };

    explicit MeshArena(rhi::Device& device) : device_(device), pages_(std::make_shared<std::vector<Page>>()) {}
    // Bytes of vertices and bytes of indices per page (for pages that grow or are added from now on).
    // At most what 32-bit indices of an index buffer reach.
    void setPageBytes(uint64_t bytes) { pageBytes_ = std::clamp<uint64_t>(bytes, 1, uint64_t{UINT32_MAX} * sizeof(uint32_t)); }
    // Room for a mesh (vertexCount 0: for its indices only); false when the device has no memory for it.
    bool allocate(uint32_t vertexCount, uint32_t indexCount, Range& out);
    // The mesh is gone: its room is free once the GPU is done with the frames that draw it.
    void release(const Range& range);
    // Frees the buffers of pages without meshes.
    void trim();
    void shutdown();
    // After copies into the arena: what draws and compute passes read is visible to them.
    static void uploadBarrier(rhi::CommandList& cmd, bool rayQuery);
    rhi::Buffer vertices(uint32_t page) const { return page < pages_->size() ? (*pages_)[page].vertices.buffer : rhi::Buffer{}; }
    rhi::Buffer indices(uint32_t page) const { return page < pages_->size() ? (*pages_)[page].indices.buffer : rhi::Buffer{}; }
    struct Stats {
        uint32_t pages = 0;               // with buffers
        uint64_t usedBytes = 0, bytes = 0;  // vertices + indices
        uint32_t grown = 0;               // times a buffer was replaced by a bigger one
    };
    Stats stats() const;

private:
    struct Side {
        rhi::Buffer buffer = {};
        RangeAllocator ranges;
    };
    struct Page {
        Side vertices, indices;
    };
    bool fits(const Side& side, uint64_t count, uint32_t stride) const;
    bool reserve(Side& side, uint64_t count, uint32_t stride, const char* name, rhi::BufferUsage usage);
    bool allocateIn(uint32_t page, uint32_t vertexCount, uint32_t indexCount, Range& out);

    rhi::Device& device_;
    std::shared_ptr<std::vector<Page>> pages_;  // (shared with the deferred releases)
    uint64_t pageBytes_ = 1;
    uint32_t grown_ = 0;
};

}  // namespace me::render
