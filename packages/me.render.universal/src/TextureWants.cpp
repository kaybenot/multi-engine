// Which level of its textures the picture needs (docs/design/texture-streaming.md). Every view looks at a part of its items
// each frame: how far the item is and how its mesh's uvs lie on it tell how far apart two pixels are in the uvs. That is kept
// per material, and becomes a level per texture through what the material does to the uvs (MaterialSystem::scaleTextures).
#include "SceneRendererInternal.h"

#include "me/render/SurfaceUv.h"

namespace me::render {

namespace {
constexpr uint32_t kItemsPerFrame = 2048;  // at least; an eighth of them in big scenes
constexpr float kEpoch = 0.5f;             // s: what was not seen for one to two of these is no longer needed
constexpr float kPlanEvery = 0.1f;         // s
constexpr float kScaleAgain = 1.0f;        // s: a material whose values change all the time is followed this often
constexpr float kNearest = 0.1f;           // m
constexpr double kMemoryUsed = 0.92;       // of what the graphics card has for this process: textures give way above it
}  // namespace

void SceneRenderer::lookAtTextures(const SceneView& view, std::span<const DrawItem> items, const Mat4& viewProj, float pixelsPerMeter, bool cut) {
    if (!streamer_) return;
    ME_PROFILE_SCOPE("Render: texture detail");
    TextureLook& look = textureLook_;
    Target& target = targets_[current_];
    look.time = std::chrono::duration<float>(std::chrono::steady_clock::now().time_since_epoch() % std::chrono::hours(1)).count();
    if (!capture_.active) look.screenHeight = static_cast<float>(std::max(target.height, 1u));
    const bool probe = capture_.active;  // a side of a reflection probe: looks at everything at once, and no view waits for it
    if (probe) cut = false;
    if (cut && current_ == 0) {  // another place: what the one before needed is forgotten
        look.epoch += 2;
        look.epochStart = look.time;
        look.fresh = true;
    }
    if (cut || std::exchange(texturesArrived_, false)) ++look.generation;
    const uint32_t count = static_cast<uint32_t>(items.size());
    if (!probe) {
        target.lookedAt = look.time;
        if (cut || target.lookNext >= count) target.lookNext = 0;
        if (target.lookNext == 0) target.lookBegan = look.generation;
    }
    const uint32_t begin = probe ? 0 : target.lookNext;
    const uint32_t end = probe ? count : std::min(count, begin + std::max(kItemsPerFrame, count / 8));
    const float bias = std::exp2(mipBias_);  // (what the materials' samplers add)
    const Frustum frustum = Frustum::fromViewProj(viewProj, true);
    for (uint32_t i = begin; i < end; ++i) {
        const DrawItem& item = items[i];
        const MaterialHandle handle = itemMaterials_[i];
        if (handle == 0 || handle >= materials_.size() || item.mesh >= meshes_.size() || meshes_[item.mesh].indexCount == 0) continue;
        GpuMaterial& m = materials_[handle];
        if (m.textureIds.empty() && !m.dirty) continue;
        if (m.scalesOf != m.version && !m.scaling && (m.scales.empty() || std::abs(look.time - m.scaledAt) > kScaleAgain)) {
            m.scaling = true;
            look.scaling.push_back(handle);
        }
        const GpuMesh& mesh = meshes_[item.mesh];
        Sphere s;
        Vec3 half;
        if (comesPosed(item)) {
            const bool posed = item.vertices || (item.bones && item.boneCount == mesh.boneCount);
            s = instanceBounds(item.instance, posed ? item.boundsMin : mesh.boundsMin, posed ? item.boundsMax : mesh.boundsMax, &half);
        } else {
            s = {cache_->bounds[i].center, cache_->bounds[i].radius};
            half = cache_->bounds[i].half;
        }
        float meters = bias / pixelsPerMeter;  // between two pixels
        if (!view.orthographic) {
            const Vec3 to = s.center - view.cameraPosition;
            const Vec3 out{std::max(std::abs(to.x) - half.x, 0.0f), std::max(std::abs(to.y) - half.y, 0.0f), std::max(std::abs(to.z) - half.z, 0.0f)};
            meters *= std::max(std::sqrt(lengthSq(out)), kNearest);
        }
        float density = mesh.uvDensity;
        if (item.indexCount > 0)
            for (size_t p = 0; p < mesh.submeshes.size() && p < mesh.partUvDensity.size(); ++p)
                if (mesh.submeshes[p].firstIndex == item.firstIndex) {
                    density = mesh.partUvDensity[p];
                    break;
                }
        const float* scale = item.instance.scale;
        const float largest = std::max({std::abs(scale[0]), std::abs(scale[1]), std::abs(scale[2]), 1e-6f});
        GpuMaterial::Seen& seen = m.seen[look.epoch & 1u];
        if (seen.epoch != look.epoch) {
            seen = GpuMaterial::Seen{};
            seen.epoch = look.epoch;
        }
        const int where = frustum.intersects(s, false) ? 0 : 1;
        if (density > 0.0f) seen.uv[where] = std::min(seen.uv[where], density / largest * meters);
        seen.meters[where] = std::min(seen.meters[where], meters);
    }
    if (!probe) target.lookNext = end;
    if (!probe && end >= count) {
        target.lookNext = 0;
        target.looked = target.lookBegan;
        ++target.looks;
    }

    // what the materials do to the uvs: a few of them per frame
    if (look.scaling.empty()) return;
    ME_PROFILE_SCOPE("Render: texture scales");
    SceneView world = view;  // (SurfaceCamera takes world space)
    world.cameraPosition = view.cameraPosition + view.renderOrigin;
    Mat4 shift = Mat4::identity();
    shift.m[3][0] = -view.renderOrigin.x;
    shift.m[3][2] = -view.renderOrigin.z;
    world.view = view.view * shift;
    const SurfaceCamera camera(world, target.width, target.height);
    const auto start = std::chrono::steady_clock::now();
    do {
        const MaterialHandle handle = look.scaling.back();
        look.scaling.pop_back();
        if (handle >= materials_.size() || !materials_[handle].alive || !materials_[handle].scaling) continue;
        materials_[handle].scaling = false;
        materials_[handle].scaledAt = look.time;
        scaleTextures(handle, camera);
    } while (!look.scaling.empty() && std::chrono::steady_clock::now() - start < std::chrono::microseconds(300));
}

void SceneRenderer::planTextures() {
    if (!streamer_) return;
    TextureLook& look = textureLook_;
    const auto drawnNow = [&](const Target& t) { return t.used && t.lookedAt > 0.0f && std::abs(look.time - t.lookedAt) < 1.0f; };
    uint32_t looked = look.generation;
    bool all = true;  // the views went through all of their items since this epoch began
    for (Target& t : targets_) {
        if (!drawnNow(t)) continue;
        looked = std::min(looked, t.looked);
        all = all && t.looks != t.looksAtEpoch;
    }
    if (look.fresh && looked != look.generation) return;  // nobody knows yet what the new place needs
    const bool news = looked != look.planned && looked == look.generation;
    if (!news && look.time - look.plannedAt < kPlanEvery && look.time >= look.plannedAt) return;
    look.plannedAt = look.time;
    look.fresh = false;

    streamer_->beginWants();
    look.unknown = 0;
    for (const GpuMaterial& m : materials_) {
        if (!m.alive || m.textureIds.empty()) continue;
        const GpuMaterial::Seen &now = m.seen[look.epoch & 1u], &before = m.seen[(look.epoch + 1) & 1u];
        const bool isNow = now.epoch == look.epoch, wasBefore = before.epoch + 1 == look.epoch;
        if (!isNow && !wasBefore) continue;
        if (m.scales.empty()) {
            ++look.unknown;
            continue;
        }
        for (int where = 0; where < 2; ++where) {
            const float uv = std::min(isNow ? now.uv[where] : INFINITY, wasBefore ? before.uv[where] : INFINITY);
            const float meters = std::min(isNow ? now.meters[where] : INFINITY, wasBefore ? before.meters[where] : INFINITY);
            if (!std::isfinite(meters)) continue;
            for (size_t slot = 0; slot < m.textureIds.size() && slot < m.scales.size(); ++slot) {
                const uint64_t id = m.textureIds[slot];
                const TextureFile* file = id ? streamer_->file(id) : nullptr;
                if (!file) continue;
                const GpuMaterial::TextureScale& scale = m.scales[slot];
                float level = 0.0f;
                if (!scale.sharpest) {
                    float step = scale.world * meters;  // between two pixels, in the texture's uvs
                    if (scale.uv > 0.0f && std::isfinite(uv)) step += scale.uv * uv;
                    if (scale.uv == 0.0f && scale.world == 0.0f) step = 1.0f / look.screenHeight;  // moves with neither: the screen, a reflection
                    if (!(step > 0.0f)) continue;  // a mesh without uvs: one color
                    level = std::log2(step * std::sqrt(static_cast<float>(file->width) * static_cast<float>(file->height)));
                }
                streamer_->want(id, level, where == 0);
            }
        }
    }
    const rhi::Device::MemoryInfo memory = ctx_->memoryInfo();
    const int64_t room = memory.budget ? static_cast<int64_t>(static_cast<double>(memory.budget) * kMemoryUsed) - static_cast<int64_t>(memory.used) : INT64_MAX;
    streamer_->plan(textureBytes_, room);
    look.planned = looked;

    if (all && std::abs(look.time - look.epochStart) > kEpoch) {
        ++look.epoch;
        look.epochStart = look.time;
        for (Target& t : targets_) t.looksAtEpoch = t.looks;
    }
}

bool SceneRenderer::texturesSharp() const {
    if (!streamer_) return loadingAssets() == 0;
    const TextureLook& look = textureLook_;
    return !look.fresh && !texturesArrived_ && look.planned == look.generation && look.unknown == 0 && streamer_->stats().waiting == 0;
}

bool SceneRenderer::materialTexturesAtLeast(MaterialHandle handle, uint32_t side) {
    if (handle >= materials_.size() || !materials_[handle].alive) return true;
    prepareMaterial(materials_[handle]);
    bool ready = true;
    if (streamer_)
        for (const uint64_t id : materials_[handle].textureIds)
            if (id) ready &= streamer_->require(id, side);
    return ready;
}

}  // namespace me::render
