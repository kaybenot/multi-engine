#pragma once
// The plants of cells (VegetationStore) in buffers on the GPU, for what draws them with a shader of its own (grass,
// impostors): made when a cell is first drawn, freed when nothing drew it for a while.
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "me/render/RenderGraph.h"
#include "me/rhi/Rhi.h"
#include "me/vegetation/VegetationStore.h"

namespace me::render {

class PlantBuffers {
public:
    struct Cell {
        rhi::Buffer buffer = {};
        std::vector<float> order;  // PlantInstance::order, rising: how many of them are drawn
        uint64_t used = 0;
        // how many come before an order
        uint32_t count(float below) const;
    };
    using Write = std::function<void(const PlantInstance& plant, uint8_t* out)>;

    // `stride`: bytes of a plant, which `write` writes.
    PlantBuffers(const char* name, uint32_t stride, Write write) : name_(name), stride_(stride), write_(std::move(write)) {}
    void init(rhi::Device& device) { device_ = &device; }
    void shutdown();
    // Once per render(), before the others.
    void begin(uint32_t frameIndex);
    // nullptr: out of memory.
    const Cell* cell(const PlantCell& cell);
    // Memory for `count` plants of this frame only: write them, draw them from `buffer` at `offset`. nullptr: out of memory.
    uint8_t* temporary(size_t count, rhi::Buffer& buffer, uint64_t& offset);
    // After the last cell() of this render(): the pass that brings the new ones to the GPU.
    void record(RenderGraph& graph);

private:
    struct Frame {
        uint64_t frame = UINT64_MAX;
        rhi::Buffer staging = {};
        uint8_t* mapped = nullptr;
        uint64_t size = 0, used = 0;
    };
    struct Upload {
        rhi::Buffer from = {}, to = {};
        rhi::BufferCopy copy;
    };
    uint8_t* reserve(uint64_t bytes, uint64_t& offset);

    const char* name_;
    uint32_t stride_;
    Write write_;
    rhi::Device* device_ = nullptr;
    std::unordered_map<uint64_t, Cell> cells_;  // by PlantCell::serial
    Frame frames_[rhi::Device::kFramesInFlight];
    Frame* frame_ = nullptr;
    std::vector<Upload> uploads_;
};

}  // namespace me::render
