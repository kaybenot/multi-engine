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
#include <vector>

#include "me/render/MaterialSystem.h"

namespace me::render {

class ShadowPlanner;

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
        int lateView = -1;        // >= 0: a second draw, of what the occlusion test put aside by mistake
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
    std::vector<float> casterRadius_;            // per sorted_ item: bounding sphere (radius < 0 = not a caster)
    std::vector<uint8_t> casterCascades_;  // per caster: the cascades drawn this frame that it is in (bit per cascade)
    std::vector<Vec3> casterCenter_;
    std::vector<uint8_t> casterMoving_;          // scratch: per sorted_ item, 1 = its transform changed this frame
};

}  // namespace me::render
