#include <atomic>

#include "SceneRendererInternal.h"

namespace me::render {

// ================================================================================== shadow pass

void SceneRenderer::planShadows(const SceneView& view, size_t opaqueCount, bool cut) {
    ME_PROFILE_SCOPE("Render: shadow planning");
    shadowDraws_.clear();
    shadowCasters_.clear();
    ShadowPlanner& planner = *shadowPlanner_;
    ShadowSettings settings = shadowSettings_;
    const bool on = ensureShadowMaps();
    if (!on) settings.enabled = false;  // the planner then plans nothing

    // what wants shadows: the main light, and the visible local lights that cast them
    const SceneLighting& lighting = view.lighting;
    const bool sun = sunShadowsHere(lighting);
    // the sun direction of the shadows: the real one, or one following it in steps (edges stand still between them)
    const Vec3 realSun = normalize(lighting.sunDirection);
    if (settings.sunDirectionStep <= 0.0f || dot(shadowSun_, shadowSun_) < 0.5f || cut ||
        dot(shadowSun_, realSun) < std::cos(settings.sunDirectionStep * kPi / 180.0f))
        shadowSun_ = realSun;
    // the depth range the camera saw a couple of frames ago (cascades fitted to it); forgotten on cuts
    CascadeFitState& fit = planner.fitState(current_);
    DepthFit measured;
    if (cut || !settings.fitToDepth) {
        fit.reset();
        if (effects_) effects_->resetDepthRange(current_);
    } else if (effects_) {
        measured = effects_->depthRange(current_, build_.frameIndex);
    }
    // (screen-space GI takes the light of sunlit walls behind the camera from the map)
    const float sunAround = ssgi_ && !prepassSpirv_.empty() && !view.orthographic && globalIlluminationOf(view.environment, quality_).screenSpace ? std::min(ScreenSpaceGI::kSunAround, settings.distance) : 0.0f;
    planner.planCascades(view, settings, sun ? shadowSun_ : Vec3{0, 0, 0}, &fit, measured, view.deltaTime, sunAround);
    planner.scheduleCascades(settings.cascadeUpdate, current_, view.renderOrigin, cut);
    ClusteredLights& cl = *clusters_;
    std::vector<ShadowPlanner::Candidate> candidates;
    if (on)
        for (uint32_t i = cl.globalCount(); i < cl.lights().size(); ++i) {
            const SceneLight* l = cl.sources()[i];
            if (l && l->castShadows && l->shadowStrength > 0.0f && l->type != LightType::Directional) candidates.push_back({l, i});
        }
    // Screen-space GI wants to know what stands around the camera, behind it too (csSsgiMemorySee): a cube of depth, taken again when
    // the camera has gone a little way from where it was taken.
    SceneLight eye;
    build_.eyeView = -1;
    if (on && sunAround > 0.0f && !view.orthographic && ssgi_->hasMemory()) {
        Target& target = targets_[current_];
        const Vec3 at = target.eye + (target.eyeOrigin - view.renderOrigin);
        if (cut || !target.hasEye || lengthSq(at - view.cameraPosition) > ScreenSpaceGI::kEyeStep * ScreenSpaceGI::kEyeStep) {
            target.eye = view.cameraPosition;
            target.eyeOrigin = view.renderOrigin;
            target.hasEye = true;
        }
        eye.type = LightType::Point;
        eye.position = target.eye + (target.eyeOrigin - view.renderOrigin);
        eye.range = ScreenSpaceGI::kEyeRange;
        eye.castShadows = true;
        eye.id = UINT64_MAX >> 4;
        candidates.push_back({&eye, 0, true});
        build_.eyePosition = eye.position;
    }
    planner.planLocal(view, settings, candidates);
    for (const ShadowedLight& s : planner.lights()) {
        if (s.eye) {
            build_.eyeView = static_cast<int>(s.firstView);
            continue;
        }
        GpuLight& g = cl.lights()[s.gpuLight];
        g.up[3] = static_cast<float>(s.firstView + 1);
        g.right[3] = s.strength;
    }
    stats_.shadowLights = static_cast<uint32_t>(planner.lights().size()) - (build_.eyeView >= 0 ? 1u : 0u);
    if (planner.cascades().empty() && planner.views().empty()) {
        return;  // (the atlas keeps its tiles: nothing is drawn over them)
    }

    selectShadowCasters(view, settings, shadowMaps_.cascadeResolution, shadowMaps_.format, opaqueCount, stats_, build_.gpuCulling,
                        [&](uint32_t tiles) { return build_.gpuCulling && reserveTileCulling(build_.frameIndex, opaqueCount, tiles); });
}

// ================================================================================== visibility

VisibilitySystem::VisibilitySystem() : shadowPlanner_(std::make_unique<ShadowPlanner>()) {}
VisibilitySystem::~VisibilitySystem() = default;

uint64_t VisibilitySystem::instanceHash(const SceneInstance& instance) {
    // 64 bits at a time: all of the instance but the editor highlight
    constexpr size_t kInstanceBytes = offsetof(SceneInstance, roll) + sizeof(float);
    uint64_t words[(kInstanceBytes + 7) / 8] = {};
    std::memcpy(words, &instance, kInstanceBytes);
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (const uint64_t w : words) h = mixHash(h, w);
    return h;
}

uint64_t VisibilitySystem::shapesHash(const DrawItem& item) {
    uint64_t h = item.shapeCount;
    for (uint32_t s = 0; s < item.shapeCount; ++s) h = mixHash(h, uint64_t{item.shapes[s].shape} << 32 | std::bit_cast<uint32_t>(item.shapes[s].weight));
    return h;
}

void VisibilitySystem::updateBounds(std::span<const DrawItem> items) {
    ME_PROFILE_SCOPE("Render: bounds");
    std::vector<ItemBounds>& bounds = cache_->bounds;
    bounds.resize(items.size());
    std::atomic<bool> posed{false}, values{false};
    JobSystem::instance().parallelFor(items.size(), kLightGrain, [&](size_t begin, size_t end, unsigned) {
        bool anyPosed = false, anyValues = false;
        for (size_t i = begin; i < end; ++i) {
            const DrawItem& item = items[i];
            anyValues |= item.values != nullptr;
            if (comesPosed(item)) {
                anyPosed = true;
                continue;
            }
            const GpuMesh& mesh = meshes_[item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0];
            const SceneInstance& in = item.instance;
            ItemBounds& b = bounds[i];
            constexpr size_t kCompared = offsetof(SceneInstance, roll) + sizeof(float);
            if (b.radius >= 0.0f && std::memcmp(&b.instance, &in, kCompared) == 0 && std::memcmp(&b.instance.wind, &in.wind, sizeof(float)) == 0 &&
                std::memcmp(&b.meshMin, &mesh.boundsMin, sizeof(Vec3)) == 0 && std::memcmp(&b.meshMax, &mesh.boundsMax, sizeof(Vec3)) == 0)
                continue;
            b.instance = in;
            b.meshMin = mesh.boundsMin;
            b.meshMax = mesh.boundsMax;
            const Sphere s = instanceBounds(in, mesh.boundsMin, mesh.boundsMax, &b.half);
            b.center = s.center;
            b.radius = s.radius;
            b.look = instanceHash(in);
        }
        if (anyPosed) posed.store(true, std::memory_order_relaxed);
        if (anyValues) values.store(true, std::memory_order_relaxed);
    });
    cache_->posed = posed.load();
    cache_->values = values.load();
}

void VisibilitySystem::finishDrawnItems() {
    if (!cache_->posed) return;
    JobSystem::instance().parallelFor(drawn_.size(), kLightGrain, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            DrawnItem& d = drawn_[i];
            if (!(d.flags & DrawnItem::Posed)) continue;
            const DrawItem& item = sorted_[i];
            const GpuMesh& mesh = meshes_[item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0];
            const bool posed = skinnedItem(i);  // (its bounds follow its pose)
            const Sphere s = instanceBounds(item.instance, posed ? item.boundsMin : mesh.boundsMin, posed ? item.boundsMax : mesh.boundsMax, &d.half);
            d.center = s.center;
            d.radius = s.radius;
            if (posed && !item.bones && !item.vertices) d.content = mixHash(d.content, shapesHash(item));  // (a face that keeps still keeps its shadow)
            else if (posed) d.flags |= DrawnItem::Changing;
        }
    });
}

void VisibilitySystem::selectShadowCasters(const SceneView& view, const ShadowSettings& settings, uint32_t cascadeResolution, rhi::Format shadowFormat,
                                           size_t opaqueCount, RenderStats& stats, bool cascadesOnGpu,
                                           const std::function<bool(uint32_t)>& tilesOnGpu) {
    ShadowPlanner& planner = *shadowPlanner_;
    // casters: opaque items that cast shadows, as bounding spheres. The tests of an item against the cascades depend on
    // nothing but the item: scenes with many items do them side by side (me/core/JobSystem.h; fixed chunks, and the lists
    // of casters are put together in item order afterwards, so the result does not depend on the threads). Fewer items
    // than a chunk: this thread.
    constexpr size_t kCasterGrain = 2048;
    auto casts = [this](size_t i) { return (drawn_[i].flags & DrawnItem::Caster) != 0; };
    auto sphereOf = [this](size_t i) { return Sphere{drawn_[i].center, drawn_[i].radius}; };

    // Moving casters (skinned poses, entities whose transform changed this frame) big on screen: a cascade kept from
    // an earlier frame (staggered updates) that holds one is drawn again now. (Otherwise the shadow map shows them
    // where they were one or two frames ago: a character running away from the sun was shadowed by its own earlier
    // body, a black shadow on its back. docs/design/shadows-gi.md §3.2.) Far, small ones keep the stagger: their lag
    // is a pixel or two.
    if (!view.orthographic && !planner.cascades().empty()) {
        std::vector<uint32_t> moving;
        for (const uint32_t i : movingItems_)
            if (i < opaqueCount && casts(i)) moving.push_back(i);
        for (size_t i = 0; i < std::min(opaqueCount, skinnedOffset_.size()); ++i)
            if (skinnedItem(i) && casts(i)) moving.push_back(static_cast<uint32_t>(i));
        const float tanHalf = std::tan(view.fovY * 0.5f);
        const Mat4& v = view.view;
        for (size_t c = 0; c < planner.cascades().size(); ++c) {
            if (planner.cascades()[c].render) continue;
            const ShadowCascade& cascade = planner.cascades()[c];
            for (const uint32_t i : moving) {
                const float radius = drawn_[i].radius;
                const Vec3 p = drawn_[i].center;
                const float depth = -(v.m[0][2] * p.x + v.m[1][2] * p.y + v.m[2][2] * p.z + v.m[3][2]);
                if (depth < -radius) continue;  // behind the camera
                if (radius < 0.05f * std::max(depth, 0.1f) * tanHalf) continue;  // under 5% of the screen's height
                if (!cascade.frustum.intersects({p, radius}, true)) continue;
                planner.redrawCascade(c);
                break;
            }
        }
    }

    // cascades: always drawn (they follow the camera); casters behind the near plane count (depth clamp)
    const size_t cascadeCount = std::min<size_t>(planner.cascades().size(), 8);
    uint32_t drawnCascades = 0;
    for (size_t c = 0; c < cascadeCount; ++c)
        if (planner.cascades()[c].render) drawnCascades |= 1u << c;
    if (drawnCascades && !cascadesOnGpu) {  // which of them each caster is in (the GPU finds that itself)
        casterCascades_.resize(opaqueCount);
        const std::vector<ShadowCascade>& cascades = planner.cascades();
        JobSystem::instance().parallelFor(opaqueCount, kCasterGrain, [&, drawnCascades, cascadeCount](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) {
                uint8_t in = 0;
                if (casts(i)) {
                    const Sphere s = sphereOf(i);
                    for (size_t c = 0; c < cascadeCount; ++c)
                        if ((drawnCascades >> c & 1u) && cascades[c].frustum.intersects(s, true)) in |= static_cast<uint8_t>(1u << c);
                }
                casterCascades_[i] = in;
            }
        });
    }
    for (size_t c = 0; c < planner.cascades().size(); ++c) {
        const ShadowCascade& cascade = planner.cascades()[c];
        if (!cascade.render) {  // kept from an earlier frame (staggered updates)
            ++stats.shadowCascadesCached;
            continue;
        }
        ShadowDraw d;
        d.layer = static_cast<int>(c);
        d.size = cascadeResolution;
        d.first = static_cast<uint32_t>(shadowCasters_.size());
        if (cascadesOnGpu && c < cascadeCount) {
            d.cullView = static_cast<int>(c);  // (the renderer's planCulling turns the cascade into its culling view)
        } else if (c < cascadeCount) {
            const uint8_t bit = static_cast<uint8_t>(1u << c);
            for (size_t i = 0; i < opaqueCount; ++i)
                if (casterCascades_[i] & bit) shadowCasters_.push_back(static_cast<uint32_t>(i));
        } else {  // (more cascades than the mask has bits: never with today's settings)
            for (size_t i = 0; i < opaqueCount; ++i)
                if (casts(i) && cascade.frustum.intersects(sphereOf(i), true))
                    shadowCasters_.push_back(static_cast<uint32_t>(i));
        }
        d.count = static_cast<uint32_t>(shadowCasters_.size()) - d.first;
        shadowDraws_.push_back(d);
        ++stats.shadowCascades;
    }

    // atlas tiles: one is kept from earlier frames when it is drawn the same way (its place, the light's matrix, the
    // bias) and no caster that changed since the last frame is, or was, in it. So lights cost nothing per object of the
    // scene, only per object that changes.
    std::vector<ShadowView>& views = shadowPlanner_->views();
    if (views.empty()) {  // (lastCasterStates_ stays: the next tiles are compared with the frame that drew the last ones)
        planner.resolveCache(settings.cacheLocalShadows);
        return;
    }
    const bool keep = settings.cacheLocalShadows;
    if (keep) findCasterChanges(opaqueCount);
    auto touches = [](const ShadowView& sv, const Sphere& s) {
        const Vec3 d = s.center - sv.reach.center;
        const float reach = sv.reach.radius + s.radius;
        return dot(d, d) <= reach * reach && sv.frustum.intersects(s, true);
    };
    JobSystem::instance().parallelFor(views.size(), std::max<size_t>(1, 32768 / (casterChanges_.size() + 1)), [&](size_t begin, size_t end, unsigned) {
        for (size_t v = begin; v < end; ++v) {
            ShadowView& sv = views[v];
            Hasher h;
            h.value(sv.x);
            h.value(sv.y);
            h.value(sv.size);
            h.bytes(&sv.viewProj, sizeof(Mat4));
            h.value(settings.depthBias);
            h.value(shadowFormat);
            sv.hash = keep ? h.h : 0;  // (0: a tile whose casters nobody follows is never kept, not even when tiles are again)
            sv.changed = keep && std::any_of(casterChanges_.begin(), casterChanges_.end(), [&](const CasterChange& c) { return touches(sv, {c.center, c.radius}); });
        }
    });
    planner.resolveCache(settings.cacheLocalShadows);
    uint32_t drawnTiles = 0;
    for (const ShadowView& sv : views) drawnTiles += sv.render ? 1u : 0u;
    const bool onGpu = drawnTiles > 0 && tilesOnGpu && tilesOnGpu(drawnTiles);
    for (size_t v = 0; v < views.size(); ++v) {
        const ShadowView& sv = views[v];
        if (!sv.render) {
            ++stats.shadowViewsCached;
            continue;
        }
        ShadowDraw d;
        d.layer = -1;
        d.view = static_cast<uint32_t>(v);
        d.x = sv.x;
        d.y = sv.y;
        d.size = sv.size;
        d.first = static_cast<uint32_t>(shadowCasters_.size());
        if (onGpu) {
            d.cullView = static_cast<int>(stats.shadowViews);  // (planCulling turns the tile into its culling view)
        } else {
            for (size_t i = 0; i < opaqueCount; ++i)
                if (casts(i) && touches(sv, sphereOf(i))) shadowCasters_.push_back(static_cast<uint32_t>(i));
        }
        d.count = static_cast<uint32_t>(shadowCasters_.size()) - d.first;
        shadowDraws_.push_back(d);
        ++stats.shadowViews;
    }
}

void VisibilitySystem::findCasterChanges(size_t opaqueCount) {
    ME_PROFILE_SCOPE("Render: shadow caster changes");
    casterChanges_.clear();
    const uint64_t frame = ctx_->frameNumber();
    casterStates_.clear();
    casterStates_.reserve(opaqueCount);
    for (size_t i = 0; i < opaqueCount; ++i) {
        const DrawnItem& d = drawn_[i];
        if (!(d.flags & DrawnItem::Caster)) continue;
        const uint64_t content = d.flags & DrawnItem::Changing ? d.content ^ (frame + 1) * 0x94D049BB133111EBull : d.content;
        casterStates_.push_back({content, d.center, d.radius});
    }
    // What only one of the two frames has. The scene's order is stable, so most frames differ in a few places: the same
    // start and end go first, then casters at the same place, and only the rest is compared as sets.
    const std::vector<CasterState>& now = casterStates_;
    const std::vector<CasterState>& last = lastCasterStates_;
    size_t begin = 0, nowEnd = now.size(), lastEnd = last.size();
    while (begin < nowEnd && begin < lastEnd && now[begin].content == last[begin].content) ++begin;
    while (nowEnd > begin && lastEnd > begin && now[nowEnd - 1].content == last[lastEnd - 1].content) --nowEnd, --lastEnd;
    std::vector<CasterState> came, went;
    const bool aligned = nowEnd == lastEnd;
    for (size_t i = begin; i < nowEnd; ++i)
        if (!aligned || now[i].content != last[i].content) came.push_back(now[i]);
    for (size_t i = begin; i < lastEnd; ++i)
        if (!aligned || now[i].content != last[i].content) went.push_back(last[i]);
    auto less = [](const CasterState& a, const CasterState& b) { return a.content < b.content; };
    std::sort(came.begin(), came.end(), less);
    std::sort(went.begin(), went.end(), less);
    size_t a = 0, b = 0;
    while (a < came.size() || b < went.size()) {
        if (a < came.size() && b < went.size() && came[a].content == went[b].content) {
            ++a, ++b;
            continue;
        }
        const bool takeCame = b == went.size() || (a < came.size() && came[a].content < went[b].content);
        const CasterState& c = takeCame ? came[a++] : went[b++];
        casterChanges_.push_back({c.center, c.radius});
    }
    casterStates_.swap(lastCasterStates_);
}

// ================================================================================== shadow pass (recording)

// The cascades and tiles once more: the casters the occlusion test put aside although the light sees them (recordLateShadowCulling,
// recordTileCulling).
void SceneRenderer::recordLateShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, bool cascades, bool tiles) {
    for (const ShadowDraw& d : shadowDraws_) {
        if (d.layer < 0 || d.lateView < 0 || !cascades) continue;
        rhi::RenderingInfo ri;
        ri.width = ri.height = d.size;
        ri.hasDepth = true;
        ri.depth.view = shadowMaps_.cascadeLayers[static_cast<size_t>(d.layer)];
        ri.depth.layout = rhi::Layout::DepthStencilAttachment;
        ri.depth.load = rhi::LoadOp::Load;
        ri.depth.store = rhi::StoreOp::Store;
        ri.depthFormat = shadowMaps_.format;
        cmd.beginLabel("Cascade", static_cast<uint32_t>(d.layer), 0u);
        cmd.beginRendering(ri);
        cmd.setViewport({0.0f, 0.0f, static_cast<float>(d.size), static_cast<float>(d.size), 0.0f, 1.0f});
        cmd.setScissor({0, 0, d.size, d.size});
        drawCulled(cmd, static_cast<uint32_t>(d.lateView), CulledPass::Shadow, 0, build_.opaqueCount, {}, shadowMaps_.format, 1, casterSet, d.frameOffset);
        cmd.endRendering();
        cmd.endLabel();
    }
    if (!tiles) return;
    std::vector<const ShadowDraw*> late;
    for (const ShadowDraw& d : shadowDraws_)
        if (d.layer < 0 && d.lateView >= 0) late.push_back(&d);
    recordAtlasTiles(cmd, late, true, [&](const ShadowDraw& d) {
        drawCulled(cmd, static_cast<uint32_t>(d.lateView), CulledPass::Shadow, 0, build_.opaqueCount, {}, shadowMaps_.format, 1, casterSet, d.frameOffset);
    });
    const uint64_t hidden = build_.tileAsideOffset + (1 + ShadowPlanner::kMaxCascades) * 4;
    readBackHidden(cmd, build_.tileBuffer, std::span<const uint64_t>(&hidden, 1), Target::HiddenCount::kTiles);
}

// Those the GPU culls go in chunks that share the memory for the results: cull some, draw them, cull the next ones.
void SceneRenderer::recordAtlasTiles(rhi::CommandList& cmd, std::span<const ShadowDraw* const> tiles, bool late,
                                     const std::function<void(const ShadowDraw&)>& casters) {
    if (tiles.empty()) return;
    const bool culled = tiles.front()->cullView >= 0;  // (all of them or none)
    const size_t chunk = culled ? std::max(build_.tilesPerChunk, 1u) : tiles.size();
    cmd.beginLabel("Atlas tiles");
    for (size_t first = 0; first < tiles.size(); first += chunk) {
        const size_t end = std::min(first + chunk, tiles.size());
        if (culled) recordTileCulling(cmd, static_cast<uint32_t>(first), static_cast<uint32_t>(end - first), late);
        if (first > 0)  // the same atlas again
            cmd.barrier(rhi::MemoryBarrier{rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests, rhi::access::DepthStencilAttachmentWrite,
                                           rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests,
                                           rhi::access::DepthStencilAttachmentRead | rhi::access::DepthStencilAttachmentWrite});
        rhi::RenderingInfo ri;
        ri.width = ri.height = shadowMaps_.atlasSize;
        ri.hasDepth = true;
        ri.depth.view = shadowMaps_.atlas.view;
        ri.depth.layout = rhi::Layout::DepthStencilAttachment;
        ri.depth.load = rhi::LoadOp::Load;
        ri.depth.store = rhi::StoreOp::Store;
        ri.depthFormat = shadowMaps_.format;
        cmd.beginRendering(ri);
        for (size_t t = first; t < end; ++t) {
            const ShadowDraw& d = *tiles[t];
            rhi::ScopedLabel label(cmd, "Atlas tile", static_cast<uint32_t>(t), 0u);
            cmd.setViewport({static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.size), static_cast<float>(d.size), 0.0f, 1.0f});
            cmd.setScissor({static_cast<int32_t>(d.x), static_cast<int32_t>(d.y), d.size, d.size});
            if (!late) {
                rhi::ClearAttachment clear;
                clear.aspect = rhi::aspect::Depth;
                clear.depth = 1.0f;
                const rhi::ClearRect rect{{static_cast<int32_t>(d.x), static_cast<int32_t>(d.y), d.size, d.size}, 0, 1};
                cmd.clearAttachments(std::span<const rhi::ClearAttachment>(&clear, 1), std::span<const rhi::ClearRect>(&rect, 1));
            }
            casters(d);
        }
        cmd.endRendering();
    }
    cmd.endLabel();
}

void SceneRenderer::recordShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, rhi::Buffer buffer, uint64_t instanceOffset) {
    ME_PROFILE_SCOPE("Render: shadow pass");
    // The render graph moved both maps to DEPTH_STENCIL_ATTACHMENT_OPTIMAL before this pass and
    // makes them readable again after it.

    // The casters of one view, instanced like the camera pass: one draw per (material, mesh) run.
    auto drawCasters = [&](const ShadowDraw& d) {
        if (d.cullView >= 0) {  // culled on the GPU: the cascade's indirect draws
            drawCulled(cmd, static_cast<uint32_t>(d.cullView), CulledPass::Shadow, 0, build_.opaqueCount, {}, shadowMaps_.format, 1, casterSet, d.frameOffset);
            return;
        }
        if (d.count == 0) return;
        cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&buffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
        BoundMaterial bound;
        BoundMesh boundMesh;
        uint32_t k = d.first;
        const uint32_t end = d.first + d.count;
        while (k < end) {
            const DrawItem& head = sorted_[shadowCasters_[k]];
            uint32_t last = k + 1;
            while (!skinnedItem(shadowCasters_[k]) && last < end && sameDraw(shadowCasters_[k], shadowCasters_[last])) ++last;
            const MaterialHandle mat = head.material;
            const GpuMaterial& material = materials_[mat];
            const rhi::Pipeline pipeline = material.textures ? shadowPipelineFor(material.shader, backgroundFor(mat)) : rhi::Pipeline{};
            if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
                bindMaterial(cmd, pipeline, mat, casterSet, d.frameOffset, bound);
                const MeshHandle h = head.mesh < meshes_.size() && meshes_[head.mesh].indexCount ? head.mesh : 0;
                const GpuMesh& mesh = meshes_[h];
                const auto [firstIndex, indexCount] = itemIndices(head);
                const int32_t firstVertex = bindMesh(cmd, shadowCasters_[k], mesh, mat, boundMesh);
                if (cmd.capturing()) tagDraw(cmd, h, mat, k, last, shadowCasters_.data());
                cmd.drawIndexed(indexCount, last - k, mesh.firstIndex + firstIndex, firstVertex, k);
                ++stats_.shadowDrawCalls;
                stats_.shadowTriangles += uint64_t{indexCount / 3} * (last - k);
            }
            k = last;
        }
    };
    auto viewport = [&](uint32_t x, uint32_t y, uint32_t size) {
        rhi::Viewport vp{static_cast<float>(x), static_cast<float>(y), static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f};
        cmd.setViewport(vp);
        cmd.setScissor({static_cast<int32_t>(x), static_cast<int32_t>(y), size, size});
    };
    bool anyCascade = false, anyTile = false;
    for (const ShadowDraw& d : shadowDraws_) (d.layer >= 0 ? anyCascade : anyTile) = true;

    // --- main light cascades: every layer cleared and redrawn
    if (anyCascade) {
        for (const ShadowDraw& d : shadowDraws_) {
            if (d.layer < 0) continue;
            rhi::RenderingInfo ri;
            ri.width = ri.height = d.size;
            ri.hasDepth = true;
            ri.depth.view = shadowMaps_.cascadeLayers[static_cast<size_t>(d.layer)];
            ri.depth.layout = rhi::Layout::DepthStencilAttachment;
            ri.depth.load = rhi::LoadOp::Clear;
            ri.depth.store = rhi::StoreOp::Store;
            ri.depth.clearDepth = 1.0f;
            ri.depthFormat = shadowMaps_.format;
            cmd.beginLabel("Cascade", static_cast<uint32_t>(d.layer), 0u);
            cmd.beginRendering(ri);
            viewport(0, 0, d.size);
            drawCasters(d);
            ExtensionShadowDraw sd;
            sd.cmd = &cmd;
            sd.casterSet = casterSet;
            sd.frameOffset = static_cast<uint32_t>(d.frameOffset);
            sd.materialOffset = static_cast<uint32_t>(materialOffsets_.empty() ? 0 : materialOffsets_[0]);
            sd.cascade = d.layer;
            sd.depthFormat = shadowMaps_.format;
            sd.depthClamp = depthClamp_;
            sd.stats = &stats_;
            for (ExtensionSlot& s : extensions_) s.extension->drawShadowEffects(sd);  // mesh particles: main light only
            for (ExtensionSlot& s : extensions_) {  // terrains: main light only
                if (!s.active) continue;
                rhi::ScopedLabel label(cmd, s.id);
                s.extension->drawShadows(sd);
            }
            cmd.endRendering();
            cmd.endLabel();
        }
    }

    // --- local light atlas: only the tiles that changed; the rest keep what earlier frames drew
    if (anyTile) {
        std::vector<const ShadowDraw*> tiles;
        for (const ShadowDraw& d : shadowDraws_)
            if (d.layer < 0) tiles.push_back(&d);
        recordAtlasTiles(cmd, tiles, false, drawCasters);
    }
}

}  // namespace me::render
