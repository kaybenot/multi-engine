#pragma once
// The scene as rays see it on graphics cards without ray tracing units (docs/design/surface-cache-gi.md, "Without ray tracing
// units"): a compressed tree per mesh and one over the objects (me/raytracing/WideBvh.h), walked by lib/me_live.slang.
//
// Trees are built by background jobs. A mesh's triangles come back from the graphics card, where the renderer has them: a few
// frames later the mesh is in the scene. The tree over the objects is built again when one of them moved; until it is there
// the last one is used.
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "LiveGround.h"
#include "me/core/JobSystem.h"
#include "me/raytracing/WideBvh.h"
#include "me/rhi/Rhi.h"

namespace me::render {

// Must match LiveTreeInstance in shaders/lib/me_live.slang.
struct LiveTreeInstance {
    float toObject[12] = {}, toWorld[12] = {};  // rows
    uint64_t nodes = 0, triangles = 0;          // addresses
    uint32_t mask = 0, clip = 0;
    uint32_t spare[2] = {};
};
static_assert(sizeof(LiveTreeInstance) == 128);

class LiveTree {
public:
    // A mesh's tree, from the moment it was asked for.
    struct Mesh;
    using MeshRef = std::shared_ptr<Mesh>;
    // An object of the scene. `tag`: whatever its owner wants to know it by.
    struct Item {
        MeshRef mesh;
        float rows[12] = {};
        uint32_t mask = 0;
        bool clip = false;
        uint32_t tag = 0;
        bool operator==(const Item&) const = default;
    };

    void init(rhi::Device& device) { device_ = &device; }
    void shutdown();

    /// Asks for the tree of a mesh on the graphics card (records the copy). Null: no memory.
    MeshRef read(rhi::CommandList& cmd, rhi::Buffer vertices, uint64_t vertexOffset, uint32_t vertexCount, rhi::Buffer indices, uint64_t indexOffset, uint32_t indexCount);
    MeshRef build(std::shared_ptr<const LiveGroundPiece> piece);
    static bool ready(const MeshRef& mesh);
    static uint64_t bytes(const MeshRef& mesh);  // on the graphics card
    /// How many asked for are not ready yet.
    uint32_t waiting() const { return static_cast<uint32_t>(pending_.size()); }
    /// Once a frame, before scene(): trees that are done go to the graphics card.
    void advance(rhi::CommandList& cmd);

    /// What one view shows. Items with a mesh that is ready only.
    struct Scene {
        std::vector<Item> items;      // in the order of the shader's instances
        uint64_t nodes = 0, instances = 0;  // addresses
        Vec3 origin;                  // render space of the frame it is from
        std::shared_ptr<const void> known;  // what the owner gave with these items
        bool valid = false;
    };
    /// The tree over the objects. now: it has to be the one of these items (what an older one shows is gone).
    const Scene& scene(rhi::CommandList& cmd, size_t view, std::vector<Item>&& items, std::shared_ptr<const void> known, Vec3 origin, bool now);
    const Scene* last(size_t view) const { return view < views_.size() ? &views_[view]->shown : nullptr; }

private:
    struct Memory {
        rhi::Buffer card = {}, staging = {};
        uint8_t* mapped = nullptr;
        uint64_t size = 0, used = 0;  // bytes, device frame + 1
    };
    struct TopJob;
    struct View {
        Scene shown;
        std::vector<Item> made;      // what the newest tree is of, in their own order
        Vec3 madeOrigin;
        std::shared_ptr<TopJob> job;
        std::vector<Memory> memory;
        size_t at = 0;               // of memory, what `shown` is in
    };
    bool install(rhi::CommandList& cmd, View& view);
    void destroy(rhi::Buffer& b);

    rhi::Device* device_ = nullptr;
    std::vector<MeshRef> pending_;
    std::vector<std::unique_ptr<View>> views_;
};

}  // namespace me::render
