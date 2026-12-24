#include "PlantBuffers.h"

#include <algorithm>

namespace me::render {

uint32_t PlantBuffers::Cell::count(float below) const {
    return static_cast<uint32_t>(std::lower_bound(order.begin(), order.end(), below) - order.begin());
}

void PlantBuffers::shutdown() {
    if (!device_) return;
    for (auto& [serial, cell] : cells_)
        if (cell.buffer) device_->destroyBuffer(cell.buffer);
    cells_.clear();
    for (Frame& f : frames_) {
        if (f.staging) device_->destroyBuffer(f.staging);
        f = Frame{};
    }
    uploads_.clear();
    frame_ = nullptr;
    device_ = nullptr;
}

void PlantBuffers::begin(uint32_t frameIndex) {
    frame_ = &frames_[frameIndex];
    uploads_.clear();
    if (frame_->frame == device_->frameNumber()) return;  // several renders a frame append
    frame_->frame = device_->frameNumber();
    frame_->used = 0;
}

uint8_t* PlantBuffers::reserve(uint64_t bytes, uint64_t& offset) {
    Frame& f = *frame_;
    if (f.used + bytes > f.size) {
        // a new one: what is recorded keeps the old one until the GPU is done
        if (f.staging) device_->destroyBuffer(f.staging);
        f.size = std::max<uint64_t>(bytes * 4, 1u << 20);
        f.used = 0;
        f.staging = device_->createBuffer({f.size, rhi::buffer_usage::TransferSrc | rhi::buffer_usage::Vertex, rhi::Memory::Upload, name_});
        f.mapped = f.staging ? static_cast<uint8_t*>(device_->mapped(f.staging)) : nullptr;
        if (!f.mapped) {
            f.size = 0;
            return nullptr;
        }
    }
    offset = f.used;
    f.used += (bytes + 15) & ~uint64_t{15};
    return f.mapped + offset;
}

const PlantBuffers::Cell* PlantBuffers::cell(const PlantCell& cell) {
    Cell& c = cells_[cell.serial];
    c.used = device_->frameNumber();
    if (c.buffer || cell.plants.empty()) return &c;
    const uint64_t bytes = cell.plants.size() * stride_;
    uint64_t offset = 0;
    uint8_t* out = reserve(bytes, offset);
    if (!out) return nullptr;
    c.buffer = device_->createBuffer({bytes, rhi::buffer_usage::Vertex | rhi::buffer_usage::TransferDst, rhi::Memory::GpuOnly, name_});
    if (!c.buffer) return nullptr;
    c.order.resize(cell.plants.size());
    for (size_t i = 0; i < cell.plants.size(); ++i) {
        write_(cell.plants[i], out + i * stride_);
        c.order[i] = cell.plants[i].order;
    }
    device_->flush(frame_->staging, offset, bytes);
    uploads_.push_back({frame_->staging, c.buffer, {offset, 0, bytes}});
    return &c;
}

uint8_t* PlantBuffers::temporary(size_t count, rhi::Buffer& buffer, uint64_t& offset) {
    uint8_t* out = reserve(count * stride_, offset);
    buffer = frame_->staging;
    return out;
}

void PlantBuffers::record(RenderGraph& graph) {
    if (!uploads_.empty())
        graph.addPass("Plants Upload", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // buffers the graph does not track
            return [uploads = std::move(uploads_)](RGContext& c) {
                std::vector<rhi::BufferBarrier> barriers;
                for (const Upload& u : uploads) {
                    c.cmd.copyBuffer(u.from, u.to, u.copy);
                    rhi::BufferBarrier barrier;
                    barrier.buffer = u.to;
                    barrier.srcStages = rhi::stage::AllTransfer;
                    barrier.srcAccess = rhi::access::TransferWrite;
                    barrier.dstStages = rhi::stage::VertexInput;
                    barrier.dstAccess = rhi::access::VertexAttributeRead;
                    barriers.push_back(barrier);
                }
                c.cmd.barrier({}, barriers);
            };
        });
    uploads_.clear();
    const uint64_t now = device_->frameNumber();
    if (now % 64 == 0)  // what nobody drew for ten seconds or so
        std::erase_if(cells_, [&](auto& c) {
            if (c.second.used + 600 > now) return false;
            if (c.second.buffer) device_->destroyBuffer(c.second.buffer);
            return true;
        });
}

}  // namespace me::render
