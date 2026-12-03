#pragma once
// Clustered forward light assignment (CPU).
//
// The view frustum is split into kX x kY screen tiles and kZ depth slices (exponential, so near
// clusters are thin and far ones thick). Every frame each light's bounding sphere is tested
// against the clusters it may touch (a screen rectangle + slice range first, then sphere vs
// cluster AABB in view space), producing per cluster a range in one flat list of light indices.
// The shader side is meClusterIndex / meAdditionalLights in shaders/lib/me_lighting.slang.
//
// Directional lights have no position: they are "global" lights at the start of the light list
// that every pixel evaluates.
#include <cstdint>
#include <span>
#include <vector>

#include "me/core/Math.h"
#include "me/render/SceneRenderer.h"

namespace me::render {

// One light as the shaders read it (MELight in me_lighting.slang; std430, 96 bytes).
struct GpuLight {
    float positionRange[4];
    float colorType[4];
    float directionCos[4];
    float params[4];
    float right[4];  // w = shadow strength
    float up[4];     // w = first shadow view + 1 (0 = no shadow), set by the shadow planner
};
static_assert(sizeof(GpuLight) == 96);

class ClusteredLights {
public:
    static constexpr uint32_t kX = 16, kY = 9, kZ = 24;
    static constexpr uint32_t kClusters = kX * kY * kZ;

    // Assigns lights to clusters for this view. maxLights: lights beyond it are dropped (the
    // ones farthest from the camera).
    void build(const SceneView& view, std::span<const SceneLight> lights, uint32_t maxLights);

    const std::vector<GpuLight>& lights() const { return lights_; }       // globals first
    std::vector<GpuLight>& lights() { return lights_; }                   // (shadow indices are patched in)
    const std::vector<const SceneLight*>& sources() const { return sources_; }  // the SceneLight of each entry
    const std::vector<uint32_t>& clusters() const { return clusters_; }   // 2 per cluster: first, count
    const std::vector<uint32_t>& indices() const { return indices_; }
    uint32_t globalCount() const { return globalCount_; }
    float depthScale() const { return depthScale_; }
    float depthBias() const { return depthBias_; }

private:
    struct Aabb {
        Vec3 min, max;
    };
    void buildClusterBounds(const SceneView& view);

    std::vector<GpuLight> lights_;
    std::vector<const SceneLight*> sources_;
    std::vector<uint32_t> clusters_;
    std::vector<uint32_t> indices_;
    uint32_t globalCount_ = 0;
    float depthScale_ = 0, depthBias_ = 0;
    // cluster bounds in view space (cached until the projection changes)
    std::vector<Aabb> bounds_;
    Mat4 boundsProjection_;
    float boundsNear_ = -1, boundsFar_ = -1;
    // scratch: (cluster, light) of every hit in the order found, and where each cluster's list is filled next
    std::vector<uint32_t> hits_;
    std::vector<uint32_t> cursor_;
};

}  // namespace me::render
