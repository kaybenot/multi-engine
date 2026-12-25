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
//
// With very many lights the per-cluster tests run on the GPU instead (build(..., gpu = true), shaders/culling.slang
// csLightClusters, docs/design/gpu-culling.md): the CPU still packs, limits and screens the lights (their screen
// rectangle and depth range: cheap per light), and hands the GPU each light's view-space sphere and the range of
// clusters it may touch; one GPU thread per cluster then fills the same two buffers as clusters() / indices().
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
inline constexpr float kGpuLightProbe = 5.0f;  // colorType[3] of a reflection probe (ME_LIGHT_PROBE in me_lighting.slang), after the LightTypes
inline constexpr float kGpuLightDecal = 6.0f;  // of a decal (ME_LIGHT_DECAL)

// A light as the GPU assignment reads it (LightBounds in shaders/lightclusters.slang; 32 bytes).
struct GpuLightBounds {
    float sphere[4];    // view-space center, radius
    uint32_t range[4];  // x0 | x1 << 8, y0 | y1 << 8, z0 | z1 << 8 (inclusive cluster ranges), index into lights()
};
static_assert(sizeof(GpuLightBounds) == 32);

class ClusteredLights {
public:
    static constexpr uint32_t kX = 16, kY = 9, kZ = 24;
    static constexpr uint32_t kClusters = kX * kY * kZ;

    // The most lights one cluster keeps when the GPU assigns them (the CPU keeps every one): a pixel looping over
    // more would be far too slow anyway. The GPU's index buffer has this many slots per cluster, and one more for every
    // probe and decal of the view.
    static constexpr uint32_t kGpuMaxPerCluster = 256;

    // Assigns lights to clusters for this view. maxLights: lights beyond it are dropped (the
    // ones farthest from the camera). gpu: only the lights and their bounds (gpuBounds()); the GPU
    // fills the clusters (clusters() and indices() stay empty).
    // records: reflection probes, then decals, ready for the shaders (types kGpuLightProbe and kGpuLightDecal; positionRange:
    // middle and radius of what they reach). They are found through the clusters like lights: right after the globals in the list, so first in every
    // cluster, in the order given (what covers what: ReflectionProbes.cpp, Decals.cpp). Not counted against maxLights.
    void build(const SceneView& view, std::span<const SceneLight> lights, uint32_t maxLights, bool gpu = false, std::span<const GpuLight> records = {});

    const std::vector<GpuLight>& lights() const { return lights_; }       // globals first
    std::vector<GpuLight>& lights() { return lights_; }                   // (shadow indices are patched in)
    const std::vector<const SceneLight*>& sources() const { return sources_; }  // the SceneLight of each entry (null: a probe, a decal)
    const std::vector<uint32_t>& clusters() const { return clusters_; }   // 2 per cluster: first, count
    const std::vector<uint32_t>& indices() const { return indices_; }
    const std::vector<GpuLightBounds>& gpuBounds() const { return gpuBounds_; }  // build(..., gpu = true)
    bool onGpu() const { return gpu_; }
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
    std::vector<GpuLightBounds> gpuBounds_;
    bool gpu_ = false;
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
