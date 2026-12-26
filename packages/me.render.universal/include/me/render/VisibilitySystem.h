#pragma once
// The fourth layer of the scene renderer (me/render/SceneRenderer.h): what a frame draws where. It keeps the
// frame's draw items in the order they are drawn (opaque by material and mesh, then transparent back to front),
// which of them are skinned or moved since the last frame, and for every shadow view the planner made (the
// cascades drawn this frame, the atlas tiles of local lights) the items that cast into it. The camera itself is
// not culled on the CPU (the GPU clips); the shadow views are, and that is the part that grows with the scene:
// bounds and cascade tests run on the job system for scenes with many items. With GPU culling (src/GpuDriven.cpp)
// the camera, the cascades and the local lights' tiles are culled there, and only what decides whether a kept shadow
// is still right stays here.
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "me/render/MaterialSystem.h"

namespace me::render {

class ShadowPlanner;
struct Sphere;

class VisibilitySystem : public MaterialSystem {
protected:
    VisibilitySystem();
    ~VisibilitySystem();

    // One shadow view drawn this frame: its frame data and its casters (in shadowCasters_).
    struct ShadowDraw {
        size_t frameOffset = 0;   // dynamic offset of its FrameData
        uint32_t first = 0, count = 0;
        uint32_t x = 0, y = 0, size = 0;  // viewport (atlas tile, or the whole cascade)
        int layer = -1;           // cascade layer, -1 = atlas
        uint32_t view = 0;        // atlas: index into the planner's views
        int cullView = -1;        // >= 0: the casters are culled on the GPU, drawn with this view's indirect draws
        int lateView = -1;        // >= 0: a second draw, of what the occlusion test put aside although the light sees it
    };
    // The casters of every shadow view planned for this frame, from the first `opaqueCount` items of sorted_:
    // fills shadowCasters_ and shadowDraws_ (a cascade kept from an earlier frame is drawn again when something
    // big moved in it; an atlas tile whose casters did not change is kept). `stats`: what was drawn and kept.
    // cascadesOnGpu: the cascades' casters are culled on the GPU (docs/design/gpu-culling.md): their draws get no list.
    // tilesOnGpu(n): asked once when n > 0 atlas tiles are drawn: true = the GPU culls their casters too.
    void selectShadowCasters(const SceneView& view, const ShadowSettings& settings, uint32_t cascadeResolution, rhi::Format shadowFormat,
                             size_t opaqueCount, RenderStats& stats, bool cascadesOnGpu = false,
                             const std::function<bool(uint32_t)>& tilesOnGpu = {});
    // What of the shadow casters is not the same as in the last call: the bounds of those that came, went, moved or
    // look different, old and new (casterChanges_), so that a kept atlas tile none of them is in is still right.
    void findCasterChanges(size_t opaqueCount);

    // What a target's last frame worked out about its items, so that the next one does the work only for those that changed
    // (docs/design/still-objects.md). By place in the list handed to render(), which hardly changes from frame to frame.
    // Nothing has to be told when something changes: an entry holds what it was made from, and is made again when that differs.
    struct ItemBounds {
        SceneInstance instance{};          // made from (but for the highlight and pad) ...
        Vec3 meshMin, meshMax;             // ... and the bounds of the mesh
        Vec3 center, half;                 // render space: the bounding sphere, half the box around the item
        float radius = -1.0f;
        uint64_t look = 0;                 // hash of the instance
    };
    struct SortKey {
        uint64_t words[3];
        bool operator==(const SortKey&) const = default;
    };
    struct ItemCache {
        std::vector<ItemBounds> bounds;
        std::vector<SortKey> keys;
        std::vector<uint32_t> order;       // the items as they are drawn: sorted_[k] is item order[k]
        bool posed = false;                // some come with bones, blend shapes or vertices of their own ...
        bool values = false;               // ... or material values
    };
    // Brings cache_->bounds up to date. Posed items get none: theirs change every frame.
    void updateBounds(std::span<const DrawItem> items);
    // What culling and shadows need of a sorted_ item, side by side: DrawItem is big, and they look at all of them.
    struct DrawnItem {
        enum Flags : uint32_t {
            Caster = 1,        // casts shadows
            Unbounded = 2,     // its material moves vertices: may be anywhere
            Changing = 4,      // another picture every frame (wind, moved vertices)
            LikePrevious = 8,  // the item before it has the same mesh, part, copy and batch of materials
            Posed = 16,        // comes with bones, shapes or vertices (bounds: finishDrawnItems)
        };
        Vec3 center, half;     // render space: the bounding sphere, half the box around the item
        float radius = 0.0f;
        uint32_t flags = 0;
        uint64_t content = 0;  // hash of its mesh, material, shader and transform
    };
    std::vector<DrawnItem> drawn_;  // per sorted_ item
    // The bounds of posed items, once it is known which of them are drawn posed (skinnedOffset_).
    void finishDrawnItems();
    static uint64_t mixHash(uint64_t h, uint64_t word) {
        h = (h ^ word) * 0xBF58476D1CE4E5B9ull;
        return h ^ h >> 31;
    }
    static bool comesPosed(const DrawItem& item) { return item.bones || item.vertices || item.shapes; }
    static uint64_t shapesHash(const DrawItem& item);
    static uint64_t instanceHash(const SceneInstance& instance);
    // Items per job of the loops that only look at what is known already: fewer are done before another thread is awake.
    static constexpr size_t kLightGrain = 8192;
    ItemCache* cache_ = nullptr;  // of the target being rendered

    static constexpr uint32_t kNotSkinned = UINT32_MAX;
    bool skinnedItem(size_t item) const { return item < skinnedOffset_.size() && skinnedOffset_[item] != kNotSkinned; }

    std::unique_ptr<ShadowPlanner> shadowPlanner_;
    std::vector<DrawItem> sorted_;
    std::vector<uint32_t> skinnedOffset_;  // per sorted_ item: byte offset of its skinned vertices, or kNotSkinned
    std::vector<uint32_t> movingItems_;   // indices into sorted_
    std::vector<uint32_t> shadowCasters_;        // indices into sorted_, per shadow draw
    // The casters as the last call saw them, in drawing order, and what changed since (findCasterChanges).
    struct CasterState {
        uint64_t content = 0;  // hash of its mesh, material, shader and transform
        Vec3 center;
        float radius = 0.0f;
    };
    std::vector<CasterState> casterStates_, lastCasterStates_;
    struct CasterChange {
        Vec3 center;
        float radius = 0.0f;
    };
    std::vector<CasterChange> casterChanges_;
    std::vector<ShadowDraw> shadowDraws_;
    std::vector<uint8_t> casterCascades_;  // per caster: the cascades drawn this frame that it is in (bit per cascade)
};

}  // namespace me::render
