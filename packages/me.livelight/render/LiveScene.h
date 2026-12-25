#pragma once
// The scene of a view as rays see it: the objects around the camera with their triangles, places and what their materials look
// like, for ray queries (docs/design/live-light.md, "The scene").
//
//   gather()  while the frame's passes are recorded: which objects count, what is still to be built
//   build()   in the first pass that traces: the structures of new meshes (a part per frame), of characters in their pose, and
//             the top level structure of this view
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "LiveGround.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/rhi/Rhi.h"

namespace me::render {

// Must match LiveInstance in shaders/livelight.slang.
struct LiveInstance {
    uint64_t vertices = 0, indices = 0;  // addresses
    float baseColor[3] = {1, 1, 1};
    uint32_t baseMap = 0;
    float emission[3] = {0, 0, 0};
    uint32_t emissionMap = 0;
    float cutoff = 0.5f, smoothness = 0.0f;
    uint32_t flags = 0, spare = 0;
};
static_assert(sizeof(LiveInstance) == 64);

class LiveScene {
public:
    bool init(SceneRenderer& renderer, rhi::Device& device);
    void shutdown();

    struct Settings {
        float range = 100.0f;                        // m around the camera
        uint32_t characters = 32;                    // the nearest skinned or deformed ones
        uint64_t trianglesPerFrame = 500'000;        // of new meshes
    };
    void gather(const ExtensionFrame& frame, const Settings& settings, const LiveGround* ground);
    /// Records the builds and the barriers around them. False: there is nothing to trace (no memory).
    bool build(rhi::CommandList& cmd);

    // after build(): this view's
    rhi::AccelerationStructure top() const { return slot_ ? slot_->top : rhi::AccelerationStructure{}; }
    rhi::Buffer instances() const { return slot_ ? slot_->records.buffer : rhi::Buffer{}; }
    /// Most of what was there in the last frame is gone (another map).
    bool replaced() const { return replaced_; }

    struct Stats {
        uint32_t instances = 0, meshes = 0, waiting = 0, characters = 0;
        uint64_t bytes = 0;  // of the meshes' structures
    };
    const Stats& stats() const { return stats_; }

private:
    struct Buffer {
        rhi::Buffer buffer = {};
        uint8_t* mapped = nullptr;
        uint64_t size = 0;
    };
    bool reserve(Buffer& b, uint64_t bytes, rhi::BufferUsage usage, rhi::Memory memory, const char* name);
    struct MeshKey {
        uint32_t mesh, firstIndex, indexCount;
        bool operator==(const MeshKey&) const = default;
    };
    struct MeshKeyHash {
        size_t operator()(const MeshKey& k) const { return (size_t{k.mesh} * 0x9E3779B97F4A7C15ull) ^ (size_t{k.firstIndex} << 20) ^ k.indexCount; }
    };
    struct Mesh {
        rhi::AccelerationStructure structure = {};
        uint32_t serial = 0;
        uint64_t used = 0;  // device frame
    };
    struct GroundMesh {
        Buffer vertices, indices, staging;
        rhi::AccelerationStructure structure = {};
        std::shared_ptr<const LiveGroundPiece> piece;
        uint64_t used = 0;
        bool built = false;
    };
    struct Posed {
        rhi::AccelerationStructure structure = {};
        uint32_t vertices = 0, indices = 0;  // the most it holds
    };
    // What one view of one frame in flight uses.
    struct Slot {
        rhi::AccelerationStructure top = {};
        uint32_t capacity = 0;
        Buffer places, records;  // AccelerationInstance, LiveInstance
        std::vector<Posed> posed;
    };
    struct Object {
        size_t item = 0;       // of frameItems()
        MeshKey mesh{};
        float distance2 = 0.0f;
        bool posed = false, moves = false;
    };
    struct Motion {
        float at[9] = {};
        uint64_t frame = 0;
        bool moved = false;
    };
    void destroy(Buffer& b);
    bool scratch(uint64_t bytes);
    void nextFrame();

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    std::unordered_map<MeshKey, Mesh, MeshKeyHash> meshes_;
    std::unordered_map<uint64_t, GroundMesh> ground_;
    std::unordered_map<uint64_t, Motion> motion_;  // by entity and part
    std::vector<std::unique_ptr<Slot>> slots_[rhi::Device::kFramesInFlight];
    size_t nextSlot_ = 0;
    Slot* slot_ = nullptr;
    Buffer scratch_;
    uint64_t frame_ = UINT64_MAX;  // device frame
    uint32_t frameIndex_ = 0;
    Settings settings_;
    std::vector<Object> objects_;
    std::vector<uint64_t> groundHere_;  // keys of ground_
    Vec3 origin_;
    uint64_t trianglesLeft_ = 0;
    bool replaced_ = false;
    Stats stats_;
};

}  // namespace me::render
