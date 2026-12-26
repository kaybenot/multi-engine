#pragma once
// Weights of blend shapes (me/assets/Mesh.h, BlendShape): who says how far a face smiles. docs/design/blend-shapes.md
//
// From the bottom up, each over what is beneath it:
//   1. the weight in the model file (BlendShape::weight, nearly always 0)
//   2. the entity's BlendShapes component: set in the inspector or by the server, saved in scenes, replicated
//   3. the clips that play on it (package me.animation: tracks on MultiEngine.BlendShapes), as much as they are blended in
//   4. what the client's code sets (C# BlendShapeWeights: lip-sync, blinking), any number of shapes, never sent
// 3 and 4 are in BlendShapeWeights below, without a component and without a limit.
//
// The renderer asks activeShapes() for models whose mesh has shapes, and works out only those that are not 0.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"

namespace me {
class World;
struct MeshData;

// The entity's own weights by name (the hash of a shape's name, 0 = a free slot). A name the mesh does not have is ignored.
struct BlendShapes {
    static constexpr uint32_t kSlots = 128;
    uint32_t names[kSlots] = {};
    float weights[kSlots] = {};

    const float* find(uint32_t name) const;
    bool set(uint32_t name, float weight);  // false: every slot is taken
    void clear(uint32_t name);
};
static_assert(sizeof(BlendShapes) == 1024);
inline constexpr const char* kBlendShapesName = "MultiEngine.BlendShapes";

/// FNV-1a, 32 bits (as the names of clips and parameters: me::anim::nameHash).
uint32_t blendShapeHash(std::string_view name);

// A shape that counts this frame.
struct ActiveBlendShape {
    uint32_t shape = 0;  // which of the mesh's shapes
    float weight = 0.0f;
};

// The shapes of a mesh, without what they do.
struct BlendShapeSet {
    std::vector<std::string> names;
    std::vector<float> defaults;
    std::unordered_map<uint32_t, uint32_t> byHash;
    explicit BlendShapeSet(const MeshData& mesh);
    int find(uint32_t hash) const;  // -1: none
};

// The sets of the meshes the renderers have loaded, by the mesh's asset id: for game code, the inspector and the animation
// editors. Any thread.
std::shared_ptr<const BlendShapeSet> blendShapesOf(uint64_t mesh);
void publishBlendShapes(uint64_t mesh, std::shared_ptr<const BlendShapeSet> shapes);  // null: it has none (any more)

// Layers 3 and 4, for the entities of the worlds shown on this computer. Any thread.
class BlendShapeWeights {
public:
    static BlendShapeWeights& instance();

    // ---- code
    void set(const World* world, EntityId entity, uint32_t shape, float weight);
    void clear(const World* world, EntityId entity, uint32_t shape);
    void clearAll(const World* world, EntityId entity);
    bool get(const World* world, EntityId entity, uint32_t shape, float& weight) const;

    // ---- clips: `share` of the weight comes from the clip, the rest from beneath; 0 takes it out
    void setClip(const World* world, EntityId entity, uint32_t shape, float weight, float share);
    bool getClip(const World* world, EntityId entity, uint32_t shape, float& weight) const;

    /// The shapes that are not 0 for an entity that shows a mesh with these ones. `own` may be null.
    void active(const World* world, EntityId entity, const BlendShapeSet& set, const BlendShapes* own, std::vector<ActiveBlendShape>& out) const;
    /// The weight of one shape as it is drawn (0 when the set does not have it).
    float weightOf(const World* world, EntityId entity, const BlendShapeSet& set, const BlendShapes* own, uint32_t shape) const;

    void forget(const World* world);
    void prune(const World& world);  // the entities that are gone

private:
    struct Entry {
        struct Weight {
            uint32_t shape = 0;
            float weight = 0.0f;
            float share = 1.0f;
        };
        std::vector<Weight> clip, code;
    };
    const Entry* find(const World* world, EntityId entity) const;
    static void remove(std::vector<Entry::Weight>& list, uint32_t shape);
    static void put(std::vector<Entry::Weight>& list, uint32_t shape, float weight, float share);
    void drop(const World* world, EntityId entity, bool code, uint32_t shape, bool all);

    mutable std::mutex mutex_;
    std::unordered_map<const World*, std::unordered_map<EntityId, Entry>> worlds_;
};

}  // namespace me
