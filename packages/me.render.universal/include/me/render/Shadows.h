#pragma once
// Shadow planning (CPU): what the shadow pass renders this frame and where. No Vulkan here; the
// renderer (SceneRenderer.cpp) records the passes, the shaders sample the result
// (shaders/lib/me_shadows.slang, me_lighting.slang).
//
//   Main light   cascaded shadow maps (CSM): the view frustum up to the shadow distance is cut
//                into 1..4 slices, each covered by one layer of a depth texture array. Every
//                cascade is a bounding sphere of its slice (its size does not change when the
//                camera turns) whose center snaps to whole texels, so shadow edges do not shimmer
//                while the camera moves. Casters behind the light's near plane are kept by depth
//                clamp ("pancaking"), so the depth range only has to cover the slice itself.
//   Local lights one depth atlas. A spot light gets one square tile, point and area lights get
//                six (the faces of a cube around the light). Tile sizes follow how big the light
//                is on screen; tiles are allocated as power-of-two blocks (buddy allocator).
//   Cache        a local light's tiles are rendered again only when what they show changed: the
//                renderer finds the casters that came, went or changed since the last frame
//                (VisibilitySystem) and the tiles they are in. Static lamps in a static street
//                cost nothing.
#include <algorithm>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/render/SceneRenderer.h"

namespace me::render {

struct Sphere {
    Vec3 center;
    float radius = 0.0f;
};

// The six planes of a view-projection (Vulkan clip space: depth 0..1), normals pointing inwards.
struct Frustum {
    enum Plane { Left, Right, Bottom, Top, Near, Far };
    float planes[6][4] = {};
    static Frustum fromViewProj(const Mat4& m, bool reversed = false);  // reversed: depth 1 near, 0 far (cameras)
    // skipNear: casters between the light and its near plane still cast (depth clamp).
    bool intersects(const Sphere& s, bool skipNear) const;
    bool intersectsBox(Vec3 boxMin, Vec3 boxMax, bool skipNear) const;
};

// A view matrix looking along `direction` from `eye`, with any stable up vector.
Mat4 lookAlong(Vec3 eye, Vec3 direction);

// World-space bounding sphere of a mesh's local bounds under an instance transform.
// halfExtent (optional): half the size of the world-space axis-aligned box around the same center.
Sphere instanceBounds(const SceneInstance& instance, Vec3 boundsMin, Vec3 boundsMax, Vec3* halfExtent = nullptr);

struct ShadowCascade {
    Mat4 view, projection, viewProj;
    Vec3 eye;              // where the light "camera" is (the caster pass reads it)
    Vec3 direction;        // where the light travels (unit)
    float splitFar = 0;    // camera view depth where this cascade ends
    float texelWorld = 0;  // world size of one texel
    float depthRange = 0;  // world depth covered by depth 0..1
    Frustum frustum;
    // false: the layer keeps what an earlier frame drew, and the matrices above are that frame's
    // (CascadeUpdate::Staggered); splitFar is always this frame's
    bool render = true;
};

// The depth range a view really sees (camera view depth in m, the background excluded) and how its
// pixels spread over it, measured on the GPU and read back a couple of frames later
// (ScreenEffects::recordDepthRange, shaders/shadowfx.slang: csDepthRange).
struct DepthFit {
    static constexpr uint32_t kBins = 64;
    float nearZ = 0.0f, farZ = 0.0f;
    // pixels per bin of log eye depth from binNear to binFar (the shadow distance when measured)
    uint32_t bins[kBins] = {};
    float binNear = 0.0f, binFar = 0.0f;
    bool valid = false;
};

// What keeps the cascades of one render target steady while they follow the measured depth range:
// the smoothed range and pixel distribution, and each cascade's radius step (hysteresis). Reset on
// camera cuts.
struct CascadeFitState {
    float nearZ = 0.0f, farZ = 0.0f;  // 0 = nothing measured yet
    float bins[DepthFit::kBins] = {};  // share of the pixels per bin (smoothed over frames)
    float binNear = 0.0f, binFar = 0.0f;
    int radiusStep[4] = {INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN};
    void reset() { *this = CascadeFitState{}; }
};

// One square tile of the local light atlas: a spot light, or one cube face of a point / area light.
struct ShadowView {
    uint32_t gpuLight = 0;        // index into the renderer's light list
    uint32_t face = 0;            // 0..5: +X -X +Y -Y +Z -Z (cube); 0 for spot lights
    uint64_t key = 0;             // stable across frames: light id and face
    Mat4 view, projection, viewProj;
    Vec3 position;                // the light
    float texelPerMeter = 0;      // world size of a texel 1 m from the light
    uint32_t x = 0, y = 0, size = 0;  // the tile in atlas texels
    Frustum frustum;
    Sphere reach;                 // the light's range: casters outside cannot shadow anything it lights
    uint64_t hash = 0;            // how the tile is drawn (renderer): equal hash and not changed = the cached tile is valid
    bool changed = false;         // a caster in it is not what it was in the last frame (renderer)
    bool render = true;           // false: the tile from an earlier frame is still right
    bool hasPyramid = false;      // the occlusion pyramid has the tile as it was drawn before, with this matrix
    Mat4 pyramidViewProj;
};

// A local light that got shadows this frame.
struct ShadowedLight {
    uint32_t gpuLight = 0;
    uint32_t firstView = 0;
    uint32_t viewCount = 0;
    float strength = 1.0f;
    bool eye = false;  // (Candidate::eye)
};

class ShadowPlanner {
public:
    static constexpr uint32_t kMaxCascades = 4;

    struct Candidate {
        const SceneLight* light = nullptr;
        uint32_t gpuLight = 0;    // its index in the GPU light list (clustered lights)
        bool eye = false;         // no light: the six sides of what stands around a place (screen-space GI), before every light's tiles
    };
    static constexpr uint32_t kEyeTile = 256;  // texels a side (at most; a small atlas has less)

    // Main light: cascades covering the view up to the shadow distance (none when disabled). With
    // settings.fitToDepth and a fit state, they cover only the measured depth range (smoothed into
    // `fit`; `measured` may be invalid: then the last smoothed range, or the full range).
    // `around`: the last cascade also holds everything this far (m) from the camera, behind it as well (0: only the view):
    // screen-space GI looks there for walls in the sun.
    void planCascades(const SceneView& view, const ShadowSettings& settings, Vec3 towardsLight, CascadeFitState* fit = nullptr,
                      const DepthFit& measured = {}, float deltaTime = 0.0f, float around = 0.0f);
    // Which cascades are drawn this frame (CascadeUpdate): marks the others render = false and gives
    // them the matrices they were drawn with. Every cascade is drawn when the maps belong to another
    // target, the render origin moved, the view was cut, or invalidateCascades() was called.
    void scheduleCascades(CascadeUpdate policy, uint32_t target, Vec3 renderOrigin, bool cut);
    void invalidateCascades() { drawnValid_ = false; }
    // Draws a cascade scheduleCascades kept from an earlier frame again this frame, with the matrix it was drawn with
    // (what shadow lookups use: the kept picture stays consistent): a moving caster big on screen is in it.
    void redrawCascade(size_t i) {
        if (i < cascades_.size()) cascades_[i].render = true;
    }
    // The fitted depth range of a render target (kept between its frames), and forgetting a target.
    CascadeFitState& fitState(uint32_t target) { return fits_[target]; }
    void dropTarget(uint32_t target) { fits_.erase(target); }
    // Local lights that want shadows: picks the most visible ones and gives them atlas tiles.
    // kernel: PCF kernel in texels (tiles get a margin so filtering stays inside).
    static float nearPlaneOf(float range) { return std::clamp(range * 0.01f, 0.02f, 0.5f); }
    void planLocal(const SceneView& view, const ShadowSettings& settings, std::span<const Candidate> candidates);
    // After every view's hash and `changed` are set: marks views whose tile can be kept and remembers the rest.
    void resolveCache(bool enabled);
    // The occlusion pyramid of the atlas (ScreenEffects) got a tile as it was drawn now, or lost all of them.
    void pyramidDrawn(const ShadowView& v);
    void forgetPyramids();
    void clearCache() {
        cache_.clear();
        drawnValid_ = false;
    }

    const std::vector<ShadowCascade>& cascades() const { return cascades_; }
    std::vector<ShadowView>& views() { return views_; }
    const std::vector<ShadowView>& views() const { return views_; }
    const std::vector<ShadowedLight>& lights() const { return lights_; }

private:
    struct Block {
        uint32_t x, y, size;
    };
    bool allocate(uint32_t size, Block& out);

    std::vector<ShadowCascade> cascades_;
    // the cascades as last drawn into the shared maps (Staggered), and by which target
    ShadowCascade drawn_[kMaxCascades];
    bool drawnValid_ = false;
    uint32_t drawnCount_ = 0;
    uint32_t drawnTarget_ = UINT32_MAX;
    Vec3 drawnOrigin_;
    uint32_t nextFar_ = 0;  // round robin over cascades 1..N-1
    std::vector<ShadowView> views_;
    std::unordered_map<uint32_t, CascadeFitState> fits_;  // per render target
    std::vector<ShadowedLight> lights_;
    std::vector<Block> free_;
    struct CacheEntry {
        uint32_t x, y, size;
        uint64_t hash;
        bool hasPyramid = false;
        Mat4 pyramidViewProj;
    };
    std::unordered_map<uint64_t, CacheEntry> cache_;
};

}  // namespace me::render
