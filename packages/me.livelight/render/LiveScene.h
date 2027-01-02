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

#include "LiveCarriers.h"
#include "LiveGround.h"
#include "LiveTree.h"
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
    uint32_t flags = 0;
    uint32_t place = 0;  // of an object in a group: its rows in the view's transforms + 1
};
static_assert(sizeof(LiveInstance) == 64);

// Cut with more than any alpha has (a cutoff above 1): no ray stops there, but each would ask the texture of every leaf on its way.
inline bool raysPass(const MaterialLook& look) { return look.clip && look.baseMap && look.cutoff > 1.0f; }

class LiveScene {
public:
    /// ownTree: for graphics cards without ray tracing units (LiveTree.h). Skinned characters are not in it.
    bool init(SceneRenderer& renderer, rhi::Device& device, bool ownTree);
    void shutdown();

    struct Settings {
        float range = 100.0f;                        // m around the camera
        uint32_t characters = 32;                    // the nearest skinned or deformed ones
        uint64_t trianglesPerFrame = 500'000;        // of new meshes
        uint32_t groupTriangles = 500'000;           // the most still objects share one structure with (0: every object has its own)
    };
    void gather(const ExtensionFrame& frame, const Settings& settings, const LiveGround* ground);
    /// Records the builds and the barriers around them. False: there is nothing to trace (no memory).
    bool build(rhi::CommandList& cmd);

    // after build(): this view's
    rhi::AccelerationStructure top() const { return slot_ ? slot_->top : rhi::AccelerationStructure{}; }
    rhi::Buffer instances() const { return slot_ ? slot_->records.buffer : rhi::Buffer{}; }
    // the same without ray tracing units: the addresses in LiveParams::tree, and from render space to the tree's
    /// Where the objects of groups stand (Group): the address of three rows of four floats each. 0: there are no groups.
    uint64_t transforms() const { return slot_ ? slot_->transformsAddress : 0; }
    uint64_t treeNodes() const { return tree_ ? tree_->nodes : 0; }
    uint64_t treeInstances() const { return tree_ ? tree_->instances : 0; }
    Vec3 treeShift() const { return tree_ ? origin_ - tree_->origin : Vec3{}; }
    /// The scene is there, to light with it. Until then rays find the sky where walls are to come, and the light they bring home stays in
    /// the averages of dark rooms for seconds.
    bool complete() const { return complete_; }
    /// Most of what was there in the last frame is gone (another map).
    bool replaced() const { return replaced_; }

    /// What changed its place or its shape since the last frame, what came included: render space.
    struct Moved {
        Vec3 position;
        float radius;
    };
    const std::vector<Moved>& moved() const { return moved_; }
    /// The objects that moved, and those that belong to a carrier: render space, this frame's (what comes before a build()).
    const std::vector<LiveCarriers::Body>& bodies() const { return bodies_; }
    /// Which carrier each object of this view belongs to: after gather(), before build().
    void carry(const LiveCarriers& carriers);

    struct Stats {
        uint32_t instances = 0, meshes = 0, waiting = 0, characters = 0;
        uint32_t groups = 0, grouped = 0;  // groups of still objects in the scene, objects in them
        uint64_t bytes = 0;                // of the meshes' and groups' structures
    };
    const Stats& stats() const { return stats_; }

private:
    std::vector<Moved> moved_;
    std::vector<LiveCarriers::Body> bodies_;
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
        uint64_t used = 0;      // device frame
        uint64_t placed = 0;    // device frame an object of its own had it last: the structure goes some time after that
        uint32_t users = 0;     // objects with it, as groups are planned
        uint64_t checked = 0;   // device frame `vertices`, `indices` and `address` are of
        uint64_t vertices = 0, indices = 0, address = 0;
        uint32_t triangles = 0;
        LiveTree::MeshRef tree;  // in place of the structure
    };
    struct GroundMesh {
        Buffer vertices, indices, staging;
        rhi::AccelerationStructure structure = {};
        std::shared_ptr<const LiveGroundPiece> piece;
        uint64_t used = 0;
        bool built = false;
        LiveTree::MeshRef tree;
    };
    struct Posed {
        rhi::AccelerationStructure structure = {};
        uint32_t vertices = 0, indices = 0;  // the most it holds
    };
    // Still objects in one structure. The parts of a building overlap, and a ray enters each whose box it touches: one tree over the
    // triangles of all of them is walked much faster. An object that moves, changes or goes away leaves at once: its triangles stay
    // in the structure, but rays pass them (kGone), until the group is made anew.
    struct Member {
        uint64_t part = 0;       // partOf()
        MeshKey mesh{};
        uint32_t serial = 0, triangles = 0;
        float rows[12] = {};     // in the group's space
        bool cut = false;        // its geometry asks the shader (alpha clip)
        bool left = false;
        uint64_t seen = 0;       // device frame
    };
    struct Group {
        rhi::AccelerationStructure structure = {};
        uint64_t address = 0;
        std::vector<Member> members;
        Vec3 origin;             // of its space: the render origin it was made at
        uint32_t mask = 0;
        uint64_t used = 0;       // device frame
        uint32_t triangles = 0, gone = 0;  // gone: of members that left
        std::vector<uint32_t> here;        // by member: the item of the view in work + 1 (empty: the group is not in it)
        bool near = false;                 // one of them is near enough for the view
    };
    struct Joined {
        uint32_t group = 0, member = 0;
    };
    // What one view of one frame in flight uses.
    struct Slot {
        rhi::AccelerationStructure top = {};
        uint32_t capacity = 0;
        Buffer places, records;  // AccelerationInstance, LiveInstance
        Buffer transforms;       // of the objects in groups: rows, in render space
        uint64_t transformsAddress = 0;
        std::vector<Posed> posed;
        std::vector<rhi::AccelerationInstance> holds;  // what `top` was built from: the same again needs no build
        uint64_t structures = 0;                       // structures_ of that build
    };
    // What is known of an item of the frame, kept from frame to frame: only what changed is worked out again.
    struct Kept {
        // what it was worked out from
        float position[4] = {}, scale[4] = {};  // with yaw and pitch (SceneInstance)
        float roll = 0;
        uint32_t tint = 0, entity = 0, material = 0;
        MeshKey mesh{};
        // what follows
        float radius = 0;  // around its position
        Vec3 low, high;    // of its mesh, scaled
        float rows[12] = {};
        float color[3] = {};
        Mesh* entry = nullptr;  // of meshes_
        uint64_t since = 0;     // device frame it moved or appeared last
        uint64_t looked = 0;    // groupsMade_ when `joined` was found
        Joined joined;          // group: index in groups_ + 1; 0: on its own
        // this frame
        float distance = 0;
        bool valid = false, posed = false, moves = false, seen = false;
        bool waited = false;  // for its structure, in the last frame
        float was[6] = {};    // where it was in the last frame, in this one's render space, and its yaw, pitch, roll (when it moves)
        uint32_t carrier = 0;  // LiveCarriers::carrierOf
    };
    struct Items {
        std::vector<Kept> now, last;  // last: only filled when items changed their places in the list
        std::vector<uint8_t> near;    // 1: in the scene
        std::unordered_map<uint64_t, uint32_t> byEntity;  // of `last`, made when it is needed
        Vec3 origin;
        uint64_t frame = 0;
        uint32_t carriers = 0;  // LiveCarriers::version() of Kept::carrier
    };
    struct Look {
        uint64_t frame = 0;
        MaterialLook look;
    };
    const MaterialLook& lookOf(MaterialHandle material);
    void known(size_t begin, size_t end, std::span<const DrawItem> items, Items& all, bool inPlace, const ExtensionFrame& frame);
    void destroy(Buffer& b);
    bool scratch(uint64_t bytes);
    bool buildTree(rhi::CommandList& cmd);
    static LiveInstance recordOf(const Kept& k, const MaterialLook& look, uint64_t vertices, uint64_t indices);
    bool there(const Mesh& m) const { return ownTree_ ? LiveTree::ready(m.tree) : static_cast<bool>(m.structure); }
    void nextFrame();

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    std::unordered_map<MeshKey, Mesh, MeshKeyHash> meshes_;
    std::unordered_map<uint64_t, GroundMesh> ground_;
    std::vector<std::unique_ptr<Items>> items_;  // by view of the frame
    Items* view_ = nullptr;                      // the one gather() was called for last
    std::vector<Look> looks_;                    // by material
    std::vector<uint32_t> posed_, waiting_;      // items: characters, and what has no structure yet (near ones first)
    std::vector<std::unique_ptr<Slot>> slots_[rhi::Device::kFramesInFlight];
    size_t nextSlot_ = 0;
    Slot* slot_ = nullptr;
    Buffer scratch_;
    std::vector<rhi::AccelerationInstance> objects_;  // of the view being built
    uint64_t structures_ = 1;                         // counts up when the structure of a mesh is built or destroyed: another may get its address
    uint64_t frame_ = UINT64_MAX;  // device frame
    uint32_t frameIndex_ = 0;
    Settings settings_;
    std::vector<uint32_t> inside_;               // items in the scene, without characters and groups: their order there
    size_t grouped_ = 0;                         // items that stand in a group
    std::vector<std::unique_ptr<Group>> groups_;  // (empty places are used again)
    std::unordered_map<uint64_t, Joined> joined_;  // by partOf(): which group an object is in
    uint64_t groupsMade_ = 1;                    // changes with groups_
    uint64_t plannedAt_ = 0;
    struct Plan {                                // a group to be built: items, by partOf()
        std::vector<uint64_t> parts;
        uint32_t mask = 0;
    };
    std::vector<Plan> plans_;                    // of the view that planned them
    const Items* planned_ = nullptr;
    std::vector<uint32_t> groupsHere_;           // of groups_: with objects of the view in work
    void findGroup(Kept& k);
    bool staysInGroup(Kept& k, const Mesh& m, const DrawItem& item, uint32_t index);
    void leave(Group& g, Member& m);
    void planGroups();
    Group* join(const Plan& plan, std::vector<rhi::AccelerationGeometry>& geometries);
    rhi::AccelerationGeometry geometryOf(const MeshKey& mesh, const SceneRenderer::MeshBuffers& b) const;
    std::vector<uint64_t> groundHere_;  // keys of ground_
    Vec3 origin_;
    uint64_t trianglesLeft_ = 0;
    void seeWhetherComplete(size_t objects);
    bool replaced_ = false;
    // without ray tracing units
    bool ownTree_ = false, complete_ = false;
    uint32_t incomplete_ = 0;  // frames in which nothing came
    uint32_t waitingBefore_ = 0;
    uint32_t sinceComplete_ = 0, unchanged_ = 0;  // frames
    size_t objectsThen_ = 0, objectsBefore_ = 0;
    LiveTree trees_;
    const LiveTree::Scene* tree_ = nullptr;  // this view's
    bool uploadGround(rhi::CommandList& cmd, GroundMesh& g);
    struct Shown {                           // an object of a view's tree, by LiveTree::Item::tag
        LiveInstance record;
        MaterialHandle material = 0;
        MeshKey mesh{};                      // (indexCount 0: ground)
        uint32_t serial = 0;
        bool ownValues = false;              // its look is not only the material's
        float color[3] = {1, 1, 1};
    };
    struct ShownList {                       // LiveTree::Scene::known
        std::vector<Shown> objects;
        std::vector<Shown> meshes;           // one of every mesh: is what the tree says of it still so?
        std::vector<uint64_t> ground;
    };
    bool stillThere(const ShownList& shown) const;
    Stats stats_;
};

}  // namespace me::render
