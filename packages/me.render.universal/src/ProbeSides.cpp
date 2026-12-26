// What makes drawing a side of a reflection probe cheap (docs/design/reflection-probes.md): it gets only the items it can
// show, and shadow maps of its own, so that the view it is drawn for keeps the shadows it has.
#include <bit>
#include <limits>

#include "SceneRendererInternal.h"

namespace me::render {

SceneRenderer::ProbeSides& SceneRenderer::probeSides() {
    if (!reflections_->sides) reflections_->sides = std::make_shared<ProbeSides>();
    return *static_cast<ProbeSides*>(reflections_->sides.get());
}

void SceneRenderer::swapProbeShadows(ProbeSides& own) {
    std::swap(shadowMaps_, own.maps);
    std::swap(shadowPlanner_, own.planner);
    std::swap(shadowSettings_, own.settings);
    std::swap(shadowSun_, own.sun);
}

bool SceneRenderer::beginProbeShadows(uint32_t sideSize) {
    ProbeSides& own = probeSides();
    if (own.failed) return false;
    own.used = ctx_->frameNumber();
    own.settings = shadowSettings_;
    // as fine as the picture needs: a cascade four times its size, a lamp's tile (an eighth of the atlas) as large as it
    const uint32_t size = std::bit_ceil(std::max(sideSize, 64u));
    own.settings.cascadeResolution = std::min(own.settings.cascadeResolution, size * 4);
    own.settings.atlasSize = std::min(own.settings.atlasSize, size * 8);
    own.settings.cacheLocalShadows = false;  // (no two sides after each other see the same)
    own.maps.dummyArray = shadowMaps_.dummyArray;  // (the views': only bound)
    own.maps.dummy = shadowMaps_.dummy;
    if (own.maps.format == rhi::Format::Undefined) own.maps.format = shadowMaps_.format;  // (the pipelines there are fit)
    swapProbeShadows(own);
    return true;
}

void SceneRenderer::endProbeShadows() {
    ProbeSides& own = probeSides();
    swapProbeShadows(own);
    if (shadowSettings_.enabled && !own.settings.enabled) own.failed = true;
}

void SceneRenderer::destroyProbeShadows() {
    if (!reflections_ || !reflections_->sides) return;
    ProbeSides& own = probeSides();
    swapProbeShadows(own);
    destroyShadowMaps();
    swapProbeShadows(own);
    reflections_->sides.reset();
}

void SceneRenderer::dropIdleProbeShadows() {
    constexpr uint64_t kKeptFrames = 600;  // (32 MB with the usual settings; live probes draw every frame)
    if (reflections_->sides && ctx_->frameNumber() > probeSides().used + kKeptFrames) destroyProbeShadows();
}

void SceneRenderer::swapProbeItems() {
    ProbeSides& own = probeSides();
    std::swap(sorted_, own.sorted);
    std::swap(drawn_, own.drawn);
}

void SceneRenderer::clearShadowCaches() {
    shadowPlanner_->clearCache();
    if (reflections_ && reflections_->sides) probeSides().planner->clearCache();
}

void SceneRenderer::findSideItems(const SceneView& side, std::span<const DrawItem> items, uint32_t sideSize, bool still, bool all, std::vector<uint32_t>& out) {
    ME_PROFILE_SCOPE("Render: items of a probe's side");
    out.clear();
    const Frustum seen = Frustum::fromViewProj(side.projection * side.view, true);
    // Shadows reach the picture from outside: along the sun into the part of it that has sun shadows, and around lamps
    // whose light is in it.
    const SceneLighting& lighting = side.lighting;
    const bool shadows = shadowsConfigured_ && shadowSettings_.enabled;
    const bool sun = shadows && lighting.sunShadows();
    const Vec3 falls = normalize(lighting.sunDirection) * -1.0f;
    const float shadowFar = std::clamp(shadowSettings_.distance, side.nearPlane * 2.0f, side.farPlane);
    const Frustum sunlit = Frustum::fromViewProj(perspective(side.fovY, 1.0f, side.nearPlane, shadowFar) * side.view, true);
    std::vector<Sphere> lamps;
    if (shadows)
        for (const SceneLight& l : lighting.lights)
            if (l.castShadows && l.shadowStrength > 0.0f && l.type != LightType::Directional && l.range > 0.0f && seen.intersects({l.position, l.range * 1.01f}, false))
                lamps.push_back({l.position, l.range * 1.01f});
    // A live picture leaves out what is smaller than a pixel of it, and shadows of things too small to show in it.
    const Vec3 eye = side.cameraPosition;
    const float pixels = still ? 0.0f : 0.5f * static_cast<float>(sideSize);  // of 1 m, 1 m away
    auto small = [&](float radius, const Vec3& to, float atLeast) {
        if (pixels <= 0.0f) return false;
        const float distance = std::sqrt(lengthSq(to)) - radius;
        return distance > 0.0f && 2.0f * radius * pixels < atLeast * distance;
    };
    auto shades = [&](const Sphere& s) {
        if (sun) {
            // from where to where along the sun the sphere is inside of every plane
            float from = 0.0f, to = std::numeric_limits<float>::infinity();
            for (const auto& p : sunlit.planes) {
                const float inside = p[0] * s.center.x + p[1] * s.center.y + p[2] * s.center.z + p[3] + s.radius;
                const float along = p[0] * falls.x + p[1] * falls.y + p[2] * falls.z;
                if (along > 1e-6f) from = std::max(from, -inside / along);
                else if (along < -1e-6f) to = std::min(to, -inside / along);
                else if (inside < 0.0f) to = -1.0f;
            }
            if (from <= to) {
                const Vec3 to_eye = eye - s.center;
                const float nearest = std::clamp(dot(to_eye, falls), from, to);
                if (!small(s.radius, to_eye - falls * nearest, 2.0f)) return true;
            }
        }
        for (const Sphere& l : lamps) {
            const Vec3 d = s.center - l.center;
            const float reach = l.radius + s.radius;
            if (dot(d, d) <= reach * reach) return true;
        }
        return false;
    };
    std::vector<uint8_t> wanted(items.size(), 0);
    JobSystem::instance().parallelFor(items.size(), 2048, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            const DrawItem& item = items[i];
            if (still && (item.bones || item.vertices)) continue;
            if (all) {
                wanted[i] = 1;
                continue;
            }
            Sphere s;
            if (comesPosed(item)) {
                // (posed or as stored, renderView() decides: both have to fit)
                const Sphere posed = instanceBounds(item.instance, item.boundsMin, item.boundsMax);
                const GpuMesh& mesh = meshes_[item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0];
                const Sphere stored = instanceBounds(item.instance, mesh.boundsMin, mesh.boundsMax);
                s = {posed.center, std::max(posed.radius, std::sqrt(lengthSq(stored.center - posed.center)) + stored.radius)};
            } else {
                s = {cache_->bounds[i].center, cache_->bounds[i].radius};
            }
            // a material that moves vertices: the item may be anywhere
            const bool anywhere = item.material < materials_.size() && materials_[item.material].alive &&
                                  shaders_[materials_[item.material].shader].meta->state.vertexOffset;
            wanted[i] = anywhere || (seen.intersects(s, false) && !small(s.radius, s.center - eye, 1.0f)) || (item.castShadows && shades(s));
        }
    });
    for (uint32_t i = 0; i < items.size(); ++i)
        if (wanted[i]) out.push_back(i);
}

}  // namespace me::render
