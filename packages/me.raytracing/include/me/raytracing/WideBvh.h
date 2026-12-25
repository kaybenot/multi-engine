#pragma once
// The scene tree for GPUs without ray tracing hardware (docs/design/ray-tracing.md): a tree with up to eight children per
// node, their boxes in 8 bits per side relative to the node (Ylitie, Karras, Laine: "Efficient Incoherent Ray Traversal on
// GPUs Through Compressed Wide BVHs", HPG 2017). 80 bytes per node; a ray tests eight boxes with five reads.
//
// Built on the CPU from boxes (of triangles, or of a scene's instances), walked in shaders/lib/me_rays.slang.
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "me/core/Types.h"

namespace me::raytracing {

struct Bounds {
    Vec3 min{1e30f, 1e30f, 1e30f}, max{-1e30f, -1e30f, -1e30f};
    void add(Vec3 p);
    void add(const Bounds& b);
    bool empty() const { return min.x > max.x; }
    float area() const;  // half the surface; 0 when empty
};

/// A node as the GPU reads it, 32-bit words:
///   0-2    the corner the children's boxes are counted from
///   3      the box step per axis as a power of two (three signed bytes), then a bit per child that is a node
///   4, 5   the first child node, the first item (children of either kind lie one after the other)
///   6, 7   a byte per child: 0 = none; a node: 001 and 24 + slot; items: as many ones as items (1-3) and the first's offset
///   8-19   eight bytes per side: min x, y, z, max x, y, z
struct WideNode {
    std::array<uint32_t, 20> words{};
};
static_assert(sizeof(WideNode) == 80);

struct WideBvh {
    std::vector<WideNode> nodes;  // [0]: the root (always there)
    std::vector<uint32_t> order;  // the items in the order of the leaves: a leaf's item i is order[first + i]
    uint32_t depth = 0;           // levels of nodes: how deep a walk's stack can get
    Bounds bounds;
};

/// The deepest tree a walk has room for: levels of the scene's tree and of a mesh's together (ME_RAY_STACK in the shader).
inline constexpr uint32_t kMaxDepth = 30;

/// Builds the tree (binned surface area heuristic). Leaves hold up to `maxLeaf` items (1 to 3).
WideBvh buildWideBvh(std::span<const Bounds> items, uint32_t maxLeaf);

}  // namespace me::raytracing
