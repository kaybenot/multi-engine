#include <atomic>
#include <bit>
#include <numeric>
#include <unordered_map>

#include "SceneRendererInternal.h"

namespace me::render {

namespace {

// The least smooth surfaces that show reflections found on the screen or with rays (they fade in from there on).
float reflectionsMinSmoothness(const EnvironmentSettings& env, const ExtensionTracing& traced) {
    return std::clamp(traced.reflections ? traced.minSmoothness : env.ssr.minSmoothness, 0.0f, 0.99f);
}

}  // namespace

// ================================================================================== asset loader

AssetLoader defaultAssetLoader(const AssetDatabase& assets) {
    const AssetDatabase* db = &assets;
    AssetLoader loader;
    loader.project = db;
    // While the project is the active asset database its files are the AssetManager's: read once and shared.
    // A renderer asks when it makes a material, shader or effect (again after the editor imported the file),
    // so the file is looked at then (loadFresh: only while a project is worked on).
    loader.material = [db](uint64_t id, MaterialFile& out) {
        const AssetInfo* info = db->find(id);
        if (!info) return false;
        if (info->type == AssetType::ShaderGraph) {
            out = MaterialFile{};
            out.shader = id;
            return true;
        }
        if (info->type != AssetType::Material) return false;
        if (db != activeAssets()) return readMaterialFile(info->path, out);
        registerRenderingAssetLoaders();
        const std::shared_ptr<const MaterialFile> file = AssetManager::instance().loadFresh<MaterialFile>(id).get();
        if (file) out = *file;
        return file != nullptr;
    };
    loader.shader = [db](uint64_t id, CompiledShader& out) {
        if (db != activeAssets()) return readCompiledShader(db->importedPath(id, ".shader"), out);
        registerRenderingAssetLoaders();
        const std::shared_ptr<const CompiledShader> shader = AssetManager::instance().loadFresh<CompiledShader>(id).get();
        if (shader) out = *shader;
        return shader != nullptr;
    };
    loader.texture = [db](uint64_t id, TextureData& out) { return readTextureForDevice(db->importedPath(id, ".tex"), out); };
    loader.effect = [db](uint64_t id, vfx::CompiledEffect& out) {
        if (db != activeAssets()) return vfx::readCompiledEffect(db->importedPath(id, ".vfxc"), out);
        registerRenderingAssetLoaders();
        const std::shared_ptr<const vfx::CompiledEffect> effect = AssetManager::instance().loadFresh<vfx::CompiledEffect>(id).get();
        if (effect) out = *effect;
        return effect != nullptr;
    };
    return loader;
}

// ================================================================================== render

void SceneRenderer::useMaterial(MaterialHandle m) {
    // what draws with it here says nothing about its size on the screen: all of its textures
    if (streamer_ && m < materials_.size() && materials_[m].alive)
        for (const uint64_t id : materials_[m].textureIds)
            if (id) streamer_->require(id, UINT32_MAX);
    markMaterialUsed(m);
}

void SceneRenderer::markMaterialUsed(MaterialHandle m) {
    if (m >= materials_.size() || !materials_[m].alive) return;
    if (materialOffsets_.size() < materials_.size()) materialOffsets_.resize(materials_.size(), SIZE_MAX);
    if (materialOffsets_[m] != SIZE_MAX) return;
    materialOffsets_[m] = 0;  // the real offset once the blocks are uploaded
    build_.used.push_back(m);
}

// Which copy of its mesh every item is drawn with (docs/design/mesh-lod.md): the simplest one whose error, seen from where
// the item is nearest to the camera, is smaller than QualityLevel::lodPixelError. `pixelsPerMeter`: how many pixels a meter
// has 1 m away (at any distance for an orthographic view).
void SceneRenderer::chooseLods(std::span<const DrawItem> items, const SceneView& view, float pixelsPerMeter) {
    ME_PROFILE_SCOPE("Render: model detail");
    const float allowed = quality_.lodPixelError;
    itemLods_.assign(items.size(), 0);
    if (!(allowed > 0.0f)) return;
    JobSystem::instance().parallelFor(items.size(), kLightGrain, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            const DrawItem& item = items[i];
            if (item.mesh >= meshes_.size() || meshes_[item.mesh].lods.empty()) continue;
            const GpuMesh& mesh = meshes_[item.mesh];
            const bool posed = (item.bones && item.boneCount && item.boneCount == mesh.boneCount) || (item.shapes && mesh.shapes);
            const Sphere s = comesPosed(item) ? instanceBounds(item.instance, posed ? item.boundsMin : mesh.boundsMin, posed ? item.boundsMax : mesh.boundsMax)
                                              : Sphere{cache_->bounds[i].center, cache_->bounds[i].radius};
            const float* scale = item.instance.scale;
            float pixels = pixelsPerMeter * std::max({std::abs(scale[0]), std::abs(scale[1]), std::abs(scale[2])});  // of 1 m of the mesh
            if (!view.orthographic) {
                const float distance = std::sqrt(lengthSq(s.center - view.cameraPosition)) - s.radius;
                if (distance <= 0.0f) continue;
                pixels /= distance;
            }
            for (const GpuMesh::Lod& lod : mesh.lods) {  // (errors grow from copy to copy)
                if (lod.error * pixels > allowed) break;
                if (lod.ownVertices && item.vertices) break;  // (whoever moves the vertices has only the full mesh's)
                ++itemLods_[i];
            }
        }
    });
}

// The order of the draws: opaque items by (queue, shader, materials that share draws, mesh, part), then transparent ones by
// queue, the farthest first. Keys and places are sorted, not the items: they are big, and there can be tens of thousands.
SceneRenderer::SortedCounts SceneRenderer::sortItems(std::span<const DrawItem> items, const Vec3& eye, bool deferred) {
    ME_PROFILE_SCOPE("Render: sort");
    const uint32_t count = static_cast<uint32_t>(items.size());
    std::vector<SortKey>& keys = cache_->keys;
    std::vector<uint32_t>& order = cache_->order;
    const uint32_t known = static_cast<uint32_t>(keys.size());  // (items with a key of the last frame, and a place in `order`)
    keys.resize(count);
    keyChanged_.assign(count, 0);
    std::atomic<uint32_t> opaqueCount{0}, gbufferCount{0}, gbufferTypes{0};
    JobSystem::instance().parallelFor(count, kLightGrain, [&](size_t begin, size_t end, unsigned) {
        uint32_t opaque = 0, deferredHere = 0, types = 0;
        for (size_t i = begin; i < end; ++i) {
            const DrawItem& item = items[i];
            const ShaderHandle shader = materials_[itemMaterials_[i]].shader;
            const GpuShader& gpuShader = shaders_[shader];
            const ShaderRenderState& state = gpuShader.meta->state;
            SortKey k;
            const uint64_t queue = static_cast<uint32_t>(state.queue) ^ 0x80000000u;  // (negative ones first)
            if (state.transparent) {
                const float dx = item.instance.position[0] - eye.x, dy = item.instance.position[1] - eye.y, dz = item.instance.position[2] - eye.z;
                k.words[0] = UINT64_MAX;
                k.words[1] = queue << 32 | uint64_t{~std::bit_cast<uint32_t>(dx * dx + dy * dy + dz * dz)};
                k.words[2] = 0;
            } else {
                // (a shader whose G-buffer pipeline failed is lit forward from the next frame on)
                const bool gbuffer = deferred && !gpuShader.gbufferFailed && gbufferEligible(*gpuShader.meta);
                // meshes in the same shared buffers next to each other: one multi-draw covers them (skinned ones last)
                uint32_t page = kNoArenaPage >> 1;
                if (item.mesh < meshes_.size()) page = std::min(meshes_[item.mesh].arenaPage, page) | (meshes_[item.mesh].skinSet || item.vertices ? 0x80000000u : 0u);
                k.words[0] = uint64_t{!gbuffer} << 63 | queue << 31 | shader;
                k.words[1] = uint64_t{batchMaterial_[itemMaterials_[i]]} << 32 | page;
                k.words[2] = uint64_t{item.mesh} << 32 | itemIndices(item, itemLods_[i]).first;  // (the part, and which copy of it)
                ++opaque;
                deferredHere += gbuffer;
                if (gbuffer) types |= 1u << static_cast<uint32_t>(state.surface);
            }
            if (i < known && k == keys[i]) continue;
            keys[i] = k;
            keyChanged_[i] = 1;
        }
        opaqueCount.fetch_add(opaque, std::memory_order_relaxed);
        gbufferCount.fetch_add(deferredHere, std::memory_order_relaxed);
        gbufferTypes.fetch_or(types, std::memory_order_relaxed);
    });
    const SortedCounts counts{opaqueCount.load(), gbufferCount.load(), gbufferTypes.load()};
    changedKeys_.clear();
    for (uint32_t i = 0; i < count; ++i)
        if (keyChanged_[i]) changedKeys_.push_back(i);
    // (items with the same key stay in the order they came in)
    auto before = [&keys](uint32_t a, uint32_t b) {
        const SortKey &x = keys[a], &y = keys[b];
        for (int w = 0; w < 3; ++w)
            if (x.words[w] != y.words[w]) return x.words[w] < y.words[w];
        return a < b;
    };
    // The items whose key is the last frame's are still in order among themselves: only the others are sorted, and merged in.
    if (!changedKeys_.empty() || known != count) {
        std::sort(changedKeys_.begin(), changedKeys_.end(), before);
        mergedOrder_.clear();
        mergedOrder_.reserve(count);
        auto next = changedKeys_.begin();
        for (const uint32_t i : order) {
            if (i >= count || keyChanged_[i]) continue;
            while (next != changedKeys_.end() && before(*next, i)) mergedOrder_.push_back(*next++);
            mergedOrder_.push_back(i);
        }
        mergedOrder_.insert(mergedOrder_.end(), next, changedKeys_.end());
        order.swap(mergedOrder_);
    }
    sorted_.resize(count);
    drawn_.resize(count);
    // (the items and their bounds are read in another order than they lie in memory: mostly waiting for it, which threads share)
    constexpr size_t kCopyGrain = 2048;
    JobSystem::instance().parallelFor(count, kCopyGrain, [&](size_t begin, size_t end, unsigned) {
        for (size_t k = begin; k < end; ++k) {
            const uint32_t i = order[k];
            DrawItem& item = sorted_[k];
            item = items[i];
            item.material = itemMaterials_[i];
            item.lod = itemLods_[i];
            const ItemBounds& bounds = cache_->bounds[i];
            const ShaderHandle shader = materials_[item.material].shader;
            const bool unbounded = shaders_[shader].meta->state.vertexOffset, posed = comesPosed(item);
            DrawnItem& d = drawn_[k];
            d.center = bounds.center;
            d.half = bounds.half;
            d.radius = bounds.radius;
            d.flags = 0;
            if (item.castShadows && meshes_[item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0].indexCount) d.flags |= DrawnItem::Caster;
            if (unbounded) d.flags |= DrawnItem::Unbounded;
            if (unbounded || item.instance.wind > 0.0f) d.flags |= DrawnItem::Changing;
            if (posed) d.flags |= DrawnItem::Posed;
            if (k > 0) {
                const uint32_t previous = order[k - 1];  // (sorted_[k - 1] may be another thread's)
                const DrawItem& last = items[previous];
                if (last.mesh == item.mesh && batchMaterial_[itemMaterials_[previous]] == batchMaterial_[item.material] && last.firstIndex == item.firstIndex &&
                    last.indexCount == item.indexCount && itemLods_[previous] == item.lod)
                    d.flags |= DrawnItem::LikePrevious;
            }
            const uint64_t look = posed ? instanceHash(item.instance) : bounds.look;
            // (its first index: the part, and which copy of it)
            d.content = mixHash(mixHash(look, uint64_t{meshSerial(item.mesh)} << 32 | item.material), uint64_t{shader} << 32 | itemIndices(item).first);
        }
    });
    return counts;
}

// (what the frame data below tells the shaders to look for, and no less: a lean pipeline cannot draw what it says is not there)
uint32_t SceneRenderer::viewFeatures(const SceneView& view) const {
    uint32_t features = 0;
    if (probes_ && probes_->frameData()[8] > 0.5f) features |= kFeatureProbes;  // MEFrame.probes[2].x
    if (std::ranges::any_of(sorted_, [](const DrawItem& d) { return static_cast<bool>(d.light); })) features |= kFeatureLightRecords;
    float reflections[4] = {};
    if (reflections_) reflections_->frameData(1.0f, reflections);
    if (reflections[0] > 0.5f) features |= kFeatureReflectionProbes;
    if (decals_) {
        if (!decals_->materials().empty()) features |= kFeatureDecals;
        if (decals_->pattern(view.lighting.sunCookie).layer >= 0 || std::ranges::any_of(scaledLights_, [](const SceneLight& l) { return l.patternLayer >= 0; }))
            features |= kFeatureLightPatterns;
    }
    return features;
}

void SceneRenderer::findMovingItems(Target& target, std::span<const DrawItem> items, bool temporal, bool cameraCut, std::vector<SceneInstance>& previous) {
    ME_PROFILE_SCOPE("Render: moving objects");
    movingItems_.clear();
    std::vector<LastTransform>& last = target.lastTransforms;
    if (!temporal || cameraCut) {
        last.clear();
        target.lastShaped.clear();
    }
    if (!temporal) return;
    auto same = [](const SceneInstance& a, const SceneInstance& b) {
        return std::memcmp(a.position, b.position, sizeof(a.position)) == 0 && a.yaw == b.yaw && a.pitch == b.pitch && a.roll == b.roll &&
               std::memcmp(a.scale, b.scale, sizeof(a.scale)) == 0;
    };
    // its blend shapes are not last frame's (or its bones may have moved with them)
    auto reshaped = [&](const DrawItem& item) {
        if (!item.shapes && target.lastShaped.empty()) return false;
        const auto it = target.lastShaped.find(shapedKey(item));
        if (it == target.lastShaped.end()) return item.shapes != nullptr;
        return !item.shapes || item.bones || it->second.weights != shapesHash(item);
    };
    // The items come in nearly the same order every frame, whatever order they are drawn in. As long as each is where it
    // was, only the transforms of those that moved are written. From the first that is not, the rest of the list is made
    // again, and an item that does not follow the last match is searched for by its key.
    std::vector<std::pair<uint32_t, SceneInstance>> moved;  // place in `items`, where it was
    std::vector<LastTransform>& rest = transforms_;
    rest.clear();
    bool aligned = true;
    size_t at = 0, next = 0;  // the item's place in `last`; in `rest`, where its last transform is expected
    std::unordered_map<uint64_t, uint32_t> places;
    for (uint32_t i = 0; i < items.size(); ++i) {
        const DrawItem& item = items[i];
        if (item.entity == 0) continue;
        const uint64_t key = (uint64_t{item.entity} << 32) | (item.mesh * 0x9E3779B1u ^ item.firstIndex);  // (32 bits: the entity's stay its own)
        if (aligned && (at >= last.size() || last[at].key != key)) {
            aligned = false;
            rest.assign(last.begin() + static_cast<std::ptrdiff_t>(at), last.end());
            last.resize(at);
        }
        if (aligned) {
            SceneInstance& was = last[at++].instance;
            if (same(was, item.instance) && !reshaped(item)) continue;
            moved.push_back({i, was});
            was = item.instance;
            continue;
        }
        last.push_back({key, item.instance});
        if (rest.empty()) continue;
        if (next >= rest.size() || rest[next].key != key) {
            if (places.empty()) {
                places.reserve(rest.size());
                for (uint32_t k = 0; k < rest.size(); ++k) places[rest[k].key] = k;
            }
            const auto it = places.find(key);
            if (it == places.end()) continue;
            next = it->second;
        }
        const SceneInstance& was = rest[next++].instance;
        if (!same(was, item.instance) || reshaped(item)) moved.push_back({i, was});
    }
    if (aligned) last.resize(at);
    if (moved.empty()) return;
    // in drawing order
    std::vector<uint32_t> movedAt(items.size(), UINT32_MAX);
    for (uint32_t m = 0; m < moved.size(); ++m) movedAt[moved[m].first] = m;
    for (uint32_t k = 0; k < sorted_.size(); ++k)
        if (const uint32_t m = movedAt[cache_->order[k]]; m != UINT32_MAX) {
            movingItems_.push_back(k);
            previous.push_back(moved[m].second);
        }
}

// Where the vertices of the moving items with blend shapes were in the last frame, and this frame's for the next one.
CameraShutter SceneRenderer::openShutter(Target& target, const SceneView& view, const Mat4& viewProj, const Mat4& prevViewProj, const Mat4& invViewProj,
                                         bool cameraCut) {
    const MotionBlurSettings& mb = view.environment.motionBlur;
    const float dt = view.deltaTime, intensity = std::clamp(mb.intensity, 0.0f, 1.0f);
    std::vector<Target::PastView>& past = target.pastViews;
    if (cameraCut || !(dt > 0.0f)) past.clear();
    CameraShutter s;
    s.invViewProj = invViewProj;
    s.viewProj = viewProj;
    s.prevViewProj = s.pastViewProj = prevViewProj;
    s.ofFrame = s.ofPast = intensity;
    if (!(dt > 0.0f)) return s;  // (a view without a clock)
    const float open = mb.frameRate > 0.0f ? intensity / mb.frameRate : intensity * dt;
    s.ofFrame = s.ofPast = open / dt;
    // The camera's way over the time the shutter is open, not one frame's made longer: the frames that began while it
    // was, and the one before those.
    for (Target::PastView& v : past) v.age += dt;
    if (past.empty()) past.push_back({prevViewProj, dt});
    size_t opened = past.size() - 1;
    while (opened > 0 && past[opened].age < open * 0.999f) --opened;
    past.erase(past.begin(), past.begin() + static_cast<std::ptrdiff_t>(opened));
    s.pastViewProj = past.front().viewProj;
    s.ofPast = open / past.front().age;
    past.push_back({viewProj, 0.0f});
    return s;
}

void SceneRenderer::planShapeMotion(Target& target, uint32_t frameIndex, bool temporal) {
    movingShapes_.clear();
    if (!temporal || (!cache_->posed && target.lastShaped.empty())) return;
    const uint64_t frame = ctx_->frameNumber();
    for (uint32_t k = 0; k < movingItems_.size(); ++k) {
        const uint32_t i = movingItems_[k];
        const DrawItem& item = sorted_[i];
        if (item.mesh >= meshes_.size() || !meshes_[item.mesh].indexCount) continue;
        const auto it = target.lastShaped.find(shapedKey(item));
        const bool shaped = item.shapes && skinnedItem(i), before = it != target.lastShaped.end();
        if (!shaped && !before) continue;
        const GpuMesh& mesh = meshes_[item.mesh];
        MovingShape m;
        m.moving = k;
        const uint64_t stored = uint64_t{mesh.firstVertex} * sizeof(MeshVertex);
        m.current = skinnedItem(i) ? rings_[frameIndex].skinned.buffer : meshVertices(mesh);
        m.currentOffset = skinnedItem(i) ? skinnedOffset_[i] : stored;
        m.previous = m.current;
        m.previousOffset = m.currentOffset;
        // (what a frame slot wrote stays until the slot's turn comes again; later writes wait for this frame's reads: recordSkinning)
        if (before && frame - it->second.frame < rhi::Device::kFramesInFlight) {
            m.previous = it->second.buffer;
            m.previousOffset = it->second.offset;
        } else if (!before && !item.bones) {  // it was drawn as it is stored
            m.previous = meshVertices(mesh);
            m.previousOffset = stored;
        }
        movingShapes_.push_back(m);
    }
    target.lastShaped.clear();
    if (!cache_->posed) return;
    for (size_t i = 0; i < sorted_.size(); ++i)
        if (const DrawItem& item = sorted_[i]; item.shapes && item.entity && skinnedItem(i))
            target.lastShaped[shapedKey(item)] = {rings_[frameIndex].skinned.buffer, skinnedOffset_[i], frame, shapesHash(item)};
}

const ActiveBlendShape* SceneRenderer::setBlendShapes(DrawItem& item, std::span<const ActiveBlendShape> shapes) {
    const MeshShapes* known = meshShapes(item.mesh);
    item.shapes = nullptr;
    item.shapeCount = 0;
    if (!known || shapes.empty() || item.vertices || !ctx_) return nullptr;
    // kept until the frames that may draw them are over
    const uint64_t frame = ctx_->frameNumber();
    constexpr size_t kMost = 1u << 16;  // (a window that shows nothing: no frame ends)
    while (!keptShapes_.empty() && (keptShapes_.front().first + 2 < frame || keptShapes_.size() > kMost)) keptShapes_.pop_front();
    std::vector<ActiveBlendShape>& kept = keptShapes_.emplace_back(frame, std::vector<ActiveBlendShape>{}).second;
    if (!item.bones) meshBounds(item.mesh, item.boundsMin, item.boundsMax);
    for (const ActiveBlendShape& s : shapes) {
        if (s.shape >= known->reach.size() || s.weight == 0.0f) continue;
        kept.push_back(s);
        const MeshShapes::Reach& r = known->reach[s.shape];
        // (bones turn it: any way)
        const float any = std::fabs(s.weight) * r.length;
        const Vec3 a = r.min * s.weight, b = r.max * s.weight;
        item.boundsMin = item.boundsMin + (item.bones ? Vec3{-any, -any, -any} : Vec3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)});
        item.boundsMax = item.boundsMax + (item.bones ? Vec3{any, any, any} : Vec3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)});
    }
    if (kept.empty()) {
        keptShapes_.pop_back();
        return nullptr;
    }
    item.shapes = kept.data();
    item.shapeCount = static_cast<uint32_t>(kept.size());
    return item.shapes;
}

void SceneRenderer::planMaterialBatches(std::span<const MaterialHandle> used) {
    batchMaterial_.resize(materials_.size());
    for (MaterialHandle m = 0; m < batchMaterial_.size(); ++m) batchMaterial_[m] = kUnplanned;
    std::unordered_map<uint64_t, MaterialHandle> first;
    std::vector<std::pair<MaterialHandle, uint64_t>> shared;
    for (const MaterialHandle m : used) {
        if (batchMaterial_[m] != kUnplanned) continue;
        batchMaterial_[m] = m;
        prepareMaterial(materials_[m]);  // (its textures decide what it can be drawn with)
        const uint64_t key = batchMaterials_ ? batchKey(m) : 0;
        if (!key) continue;
        const auto [it, fresh] = first.try_emplace(key, m);
        if (!fresh) it->second = std::min(it->second, m);
        shared.push_back({m, key});
    }
    for (const auto& [m, key] : shared) batchMaterial_[m] = first.at(key);
}

void SceneRenderer::bindMaterial(rhi::CommandList& cmd, rhi::Pipeline pipeline, MaterialHandle material, rhi::ResourceSet frameSet, size_t frameOffset,
                                 BoundMaterial& bound, bool ownBlock) const {
    if (pipeline != bound.pipeline) cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
    bound.pipeline = pipeline;
    const GpuMaterial& m = materials_[material];
    const CompiledShader& shader = *shaders_[m.shader].meta;
    const size_t block = ownBlock || !shader.state.instancedMaterials ? materialOffsets_[material] : build_.sharedMaterialOffset;
    if (block != bound.block || m.textures != bound.textures) {
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(frameOffset), static_cast<uint32_t>(block)};
        const rhi::ResourceSet sets[2] = {frameSet, m.textures};
        cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, sets, dynamicOffsets);
        bound.block = block;
        bound.textures = m.textures;
    }
    if (shader.textureTable && !bound.table) {
        const rhi::ResourceSet table = textureTable_->set();
        cmd.bindSets(rhi::BindPoint::Graphics, layout_, 3, std::span<const rhi::ResourceSet>(&table, 1));
        bound.table = true;
    }
    if (shader.state.surface == SurfaceType::Glass && !bound.behind && build_.behindSet) {
        cmd.bindSets(rhi::BindPoint::Graphics, layout_, 2, std::span<const rhi::ResourceSet>(&build_.behindSet, 1));
        bound.behind = true;
    }
}

rhi::PipelineLayout SceneRenderer::particlePipelineLayout() const {
    for (const ExtensionSlot& s : extensions_)
        if (const rhi::PipelineLayout layout = s.extension->particlePipelineLayout()) return layout;
    return {};
}

MaterialHandle MaterialSystem::builtinEffect(BuiltinEffect effect) const {
    const size_t i = static_cast<size_t>(effect);
    return i < std::size(builtinMaterials_) ? builtinMaterials_[i] : 0;
}

// Camera-relative rendering: everything the GPU gets is relative to a render origin near the camera
// (world - origin), so vertex positions keep their precision far from the world's center. The origin
// moves in steps of kRenderOriginStep (on the XZ plane; heights stay): a step resets the temporal
// history like a camera cut, so it should be rare, and its size keeps the editor grid's lines in place.
// Visual effects keep their particles in world space (they live across steps); their shaders and the
// noise of terrain, water, clouds and fog add the origin back where world positions matter.
void SceneRenderer::reportPerformance() const {
    using perf::Kind;
    using perf::Unit;
    static const perf::MetricId instances = perf::metric("Instances", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId occluded = perf::metric("Occluded instances", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId occludedParts = perf::metric("Occluded terrain patches", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId occludedCasters = perf::metric("Occluded shadow casters", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowDraws = perf::metric("Shadow draw calls", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowTiles = perf::metric("Shadow tiles rendered", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowGpu = perf::metric("Shadows GPU", Unit::Milliseconds, Kind::Value, "Rendering");
    static const perf::MetricId barriers = perf::metric("Barriers", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId transient = perf::metric("Transient textures", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId pool = perf::metric("Render graph pool", Unit::Bytes, Kind::Value, "Memory");
    perf::set(perf::Stat::DrawCalls, stats_.drawCalls);
    perf::set(perf::Stat::Triangles, static_cast<double>(stats_.triangles));
    perf::set(instances, stats_.instances);
    perf::set(occluded, stats_.occluded);
    perf::set(occludedParts, stats_.occludedParts);
    perf::set(occludedCasters, stats_.occludedCasters);
    perf::set(shadowDraws, stats_.shadowDrawCalls);
    perf::set(shadowTiles, stats_.shadowViews);
    perf::set(shadowGpu, std::max(stats_.shadowGpuMs, 0.0f));
    // the GPU time of the frame: every execution of the graph, from its first pass to its last
    double gpuMs = 0;
    uint32_t passes = 0;
    for (const RGExecutionInfo& e : graph_.lastFrame()) {
        uint64_t first = UINT64_MAX, last = 0;
        for (const RGPassInfo& p : e.passes) {
            if (p.culled) continue;
            ++passes;
            if (p.gpuEndNs > p.gpuBeginNs) {
                first = std::min(first, p.gpuBeginNs);
                last = std::max(last, p.gpuEndNs);
            }
        }
        if (last > first) gpuMs += static_cast<double>(last - first) * 1e-6;
    }
    perf::set(perf::Stat::GpuFrame, gpuMs);
    perf::set(perf::Stat::RenderPasses, passes);
    const RGStats& g = graph_.stats();
    perf::set(barriers, g.barriers);
    perf::set(transient, g.textures);
    perf::set(pool, static_cast<double>(g.pooledBytes));
    static const perf::MetricId meshMemory = perf::metric("Meshes on the GPU", Unit::Bytes, Kind::Value, "Memory");
    perf::set(meshMemory, static_cast<double>(meshBytes_));
    static const perf::MetricId textureMemory = perf::metric("Textures on the GPU", Unit::Bytes, Kind::Value, "Memory");
    static const perf::MetricId texturesWaiting = perf::metric("Textures getting sharper", Unit::Count, Kind::Value, "Assets");
    const TextureStreamingStats textures = textureStreamingStats();
    static const perf::MetricId textureNeed = perf::metric("Textures needed", Unit::Bytes, Kind::Value, "Memory");
    perf::set(textureMemory, static_cast<double>(textures.bytes));
    perf::set(textureNeed, static_cast<double>(streamer_ ? textures.wanted : textures.bytes));  // (without the limit)
    perf::set(texturesWaiting, textures.waiting);
    static const perf::MetricId skinned = perf::metric("Animation: skinned meshes", Unit::Count, Kind::Value, "Animation");
    static const perf::MetricId skinnedVertices = perf::metric("Animation: skinned vertices", Unit::Count, Kind::Value, "Animation");
    perf::set(skinned, stats_.skinnedMeshes);
    perf::set(skinnedVertices, static_cast<double>(stats_.skinnedVertices));
}

float SceneRenderer::focusDistance() const { return effects_ ? effects_->focusDistance(current_) : 0.0f; }

void SceneRenderer::render(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& world, std::span<const DrawItem> worldItems) {
    freeUnusedMeshes(worldItems);
    applyAsyncLoads(cmd);
    // items whose mesh is still being read, or that have none, are left out; a mesh that could not be loaded is
    // drawn with the error material; a visual effect that did not compile shows as the error mesh where it plays
    bool brokenEffects = false;
    EffectPlayer* effects = effectPlayer();  // (the extensions follow the registry: a package came or went)
    if (effects)
        for (const SceneEffect& se : world.lighting.effects)
            if (se.asset && effects->failed(se.asset)) brokenEffects = true;
    if (brokenEffects ||
        std::any_of(worldItems.begin(), worldItems.end(), [this](const DrawItem& i) { return i.mesh == kMeshLoading || i.mesh == kMeshNone || i.mesh == errorMesh_; })) {
        drawable_.clear();
        for (const DrawItem& i : worldItems) {
            if (i.mesh == kMeshLoading || i.mesh == kMeshNone) continue;
            drawable_.push_back(i);
            if (i.mesh == errorMesh_) drawable_.back().material = errorMaterial_;
        }
        if (brokenEffects)
            for (const SceneEffect& se : world.lighting.effects) {
                if (!se.asset || !effects->failed(se.asset)) continue;
                DrawItem d;
                d.mesh = errorMesh_;
                d.material = errorMaterial_;
                d.castShadows = false;
                d.entity = se.entity;
                SceneInstance& in = d.instance;
                in.position[0] = se.position.x;
                in.position[1] = se.position.y;
                in.position[2] = se.position.z;
                d.positionRest = se.position.rest;
                in.yaw = se.yaw;
                in.pitch = se.pitch;
                in.roll = se.roll;
                for (int k = 0; k < 3; ++k) in.scale[k] = 0.5f;
                in.tint = 0xFFFFFFFFu;
                drawable_.push_back(d);
            }
        worldItems = drawable_;
    }
    Target& target = targets_[current_];
    const Vec3 origin = renderOriginOf(world.cameraPosition);
    if (origin.x != target.origin.x || origin.z != target.origin.z) {
        target.lastTransforms.clear();  // in the old render space (the camera cut drops the rest)
        target.origin = origin;
    }
    if (origin.x == 0.0f && origin.z == 0.0f) {  // near the world's center: render space is world space
        updateReflectionProbes(cmd, frameIndex, world, worldItems);
        renderView(cmd, frameIndex, world, worldItems);
        return;
    }
    SceneView view = world;
    view.renderOrigin = origin;
    view.cameraPosition = world.cameraPosition - origin;
    Mat4 shift = Mat4::identity();  // render space -> world space
    shift.m[3][0] = origin.x;
    shift.m[3][2] = origin.z;
    view.view = world.view * shift;
    // The view matrix came in floats of world space, which lose centimeters far away. When it is the camera's rotation at
    // cameraPosition (it always is, but for matrices made by hand), its last column is made again from the exact place.
    {
        Mat4& m = view.view;
        const Vec3 eye = view.cameraPosition, at = world.cameraPosition;
        const float slack = 1e-3f + 1e-6f * (std::abs(at.x) + std::abs(at.y) + std::abs(at.z));
        float column[3];
        bool camera = true;
        for (int row = 0; row < 3; ++row) {
            column[row] = -(m.m[0][row] * eye.x + m.m[1][row] * eye.y + m.m[2][row] * eye.z);
            camera = camera && std::abs(column[row] - m.m[3][row]) <= slack;
        }
        if (camera)
            for (int row = 0; row < 3; ++row) m.m[3][row] = column[row];
    }
    for (SceneLight& l : view.lighting.lights) l.position = l.position - origin;
    view.lighting.sunPosition = view.lighting.sunPosition - origin;
    for (SceneFogVolume& f : view.lighting.fogVolumes) f.position = f.position - origin;
    for (SceneReflectionProbe& p : view.lighting.reflectionProbes) p.position = p.position - origin;
    for (SceneDecal& d : view.lighting.decals) d.position = d.position - origin;
    // (view.lighting.effects and the extensions' data stay in world space: ExtensionFrame::origin)
    std::vector<DrawItem>& items = rebased_;
    items.assign(worldItems.begin(), worldItems.end());
    for (DrawItem& item : items) {
        const Vec3& rest = item.positionRest;
        item.instance.position[0] = item.instance.position[0] - origin.x + rest.x;
        item.instance.position[1] += rest.y;
        item.instance.position[2] = item.instance.position[2] - origin.z + rest.z;
    }
    updateReflectionProbes(cmd, frameIndex, view, items);
    renderView(cmd, frameIndex, view, items);
}

uint32_t SceneRenderer::Target::nextView() {
    static std::atomic<uint32_t> next{1};
    return next.fetch_add(1);
}

// ---- reflection probes: the sides of their cubes whose turn it is, before the view that shows them

void SceneRenderer::updateReflectionProbes(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items) {
    if (!reflections_) return;
    reflections_->boundsOf = nullptr;
    reflections_->beginView(cmd, view, quality_);
    drawProbeSides(cmd, frameIndex, view, items, loadingAssets() > 0 || (streamer_ && !texturesSharp()));
    dropIdleProbeShadows();
}

void SceneRenderer::drawProbeSides(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items, bool loading) {
    std::optional<ReflectionProbes::Side> side = reflections_->nextSide(cmd, loading);
    if (!side) return;
    ME_PROFILE_SCOPE("Render: reflection probes");
    const TargetHandle target = current_;
    if (probeTarget_ == 0) probeTarget_ = createTarget();
    // what a picture must not change for the view it is drawn for
    beginRingFrame(frameIndex);
    const bool timed = std::exchange(rings_[frameIndex].timed, true);  // (the frame's GPU time is the view's)
    const RenderStats stats = stats_;
    const QualityLevel quality = quality_;
    const float exposure = preExposure_;
    const ShadowDebugView debug = std::exchange(shadowDebug_, ShadowDebugView::None);
    const std::string label(graph_.label());
    graph_.setLabel("Reflection probes");

    capture_.active = true;
    capture_.view = target;
    capture_.clouds = cloudsDrawn_;
    capture_.ownSky = sky_ && !sky_->bindings(target).skyLighting;
    capture_.preExposure = post_ ? post_->preExposure(target, view.environment, frameIndex) : 1.0f / kPi;
    quality_.antiAliasing = AntiAliasing::None;
    quality_.renderScale = 1.0f;
    quality_.ambientOcclusion = quality_.screenSpaceReflections = quality_.motionBlur = quality_.depthOfField = false;
    quality_.contactShadowSteps = 0;
    quality_.ssgiQuality = 0;
    quality_.liveLightQuality = quality_.surfaceCacheQuality = 0;
    quality_.skyUpdateFrames = 1;

    SceneView sideView = view;
    sideView.orthographic = false;
    sideView.fovY = 1.57079633f;
    sideView.nearPlane = std::min(view.nearPlane, 0.05f);
    sideView.projection = perspective(sideView.fovY, 1.0f, sideView.nearPlane, sideView.farPlane);
    sideView.drawGrid = false;
    sideView.cut = true;
    sideView.deltaTime = 0.0f;
    cache_ = &targets_[target].items;
    updateBounds(items);
    if (!reflections_->baking()) reflections_->boundsOf = items.data();  // (the view's own frame needs them next)
    std::vector<uint32_t>& places = probeSides().places;
    std::vector<DrawItem>& drawn = probeSides().items;
    swapProbeItems();
    for (; side; side = reflections_->nextSide(cmd, loading)) {
        sideView.lighting.effects = side->still ? std::vector<SceneEffect>{} : view.lighting.effects;
        sideView.cameraPosition = side->position;
        sideView.view = lookAt(side->position, side->position + side->forward, side->up);
        cache_ = &targets_[target].items;
        // (a picture that stays asks for the textures of everything around it with its first side)
        findSideItems(sideView, items, side->size, side->still, side->still && side->first && streamer_, places);
        drawn.clear();
        drawn.reserve(places.size());
        std::vector<ItemBounds>& known = targets_[probeTarget_].items.bounds;  // (updateBounds() takes what still holds)
        known.resize(places.size());
        for (const uint32_t i : places) {
            known[drawn.size()] = cache_->bounds[i];
            drawn.push_back(items[i]);
            drawn.back().instance.highlight = 0.0f;  // (the editor's selection)
        }
        current_ = probeTarget_;
        ensureTarget(side->size, side->size);
        const bool ownShadows = beginProbeShadows(side->size);
        renderView(cmd, frameIndex, sideView, drawn);
        if (ownShadows) endProbeShadows();
    }
    swapProbeItems();

    capture_ = ProbeCapture{};
    current_ = target;
    quality_ = quality;
    preExposure_ = exposure;
    shadowDebug_ = debug;
    stats_ = stats;
    rings_[frameIndex].timed = timed;
    graph_.setLabel(label);
}

bool SceneRenderer::bakeReflectionProbe(const SceneView& world, std::span<const DrawItem> worldItems, const SceneReflectionProbe& probe, uint32_t resolution,
                                        ReflectionProbeAsset& out) {
    if (!ctx_ || !reflections_ || !reflections_->ready()) return false;
    const Vec3 origin = renderOriginOf(probe.position);
    SceneView view = world;
    view.renderOrigin = origin;
    view.cameraPosition = world.cameraPosition - origin;
    for (SceneLight& l : view.lighting.lights) l.position = l.position - origin;
    view.lighting.sunPosition = view.lighting.sunPosition - origin;
    for (SceneReflectionProbe& p : view.lighting.reflectionProbes) p.position = p.position - origin;
    for (SceneDecal& d : view.lighting.decals) d.position = d.position - origin;
    SceneReflectionProbe local = probe;
    local.position = probe.position - origin;
    std::vector<DrawItem> items;
    items.reserve(worldItems.size());
    for (const DrawItem& i : worldItems) {
        if (i.mesh == kMeshLoading || i.mesh == kMeshNone || i.mesh == errorMesh_) continue;
        DrawItem& item = items.emplace_back(i);
        item.instance.position[0] = i.instance.position[0] - origin.x + i.positionRest.x;
        item.instance.position[1] += i.positionRest.y;
        item.instance.position[2] = i.instance.position[2] - origin.z + i.positionRest.z;
    }
    ctx_->waitIdle();  // (this frame slot's memory is used again)
    ctx_->immediate([&](rhi::CommandList& cmd) {
        reflections_->beginView(cmd, view, quality_);
        reflections_->beginBake(local, origin, resolution);
        drawProbeSides(cmd, 0, view, items, false);
    });
    return reflections_->readBack(out);
}

void SceneRenderer::refreshReflectionProbes() {
    if (reflections_) reflections_->refresh();
}

SceneRenderer::ReflectionProbeStats SceneRenderer::reflectionProbeStats() const {
    if (!reflections_) return {};
    const ReflectionProbes::Stats s = reflections_->stats();
    return {s.shown, s.waiting, s.slots, s.captures};
}

void SceneRenderer::renderView(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items) {
    ME_PROFILE_SCOPE("Render: scene");
    Target& target = targets_[current_];
    if (!target.color.image) return;
    // render resolution (render scale) and the output's
    const uint32_t outWidth = target.width, outHeight = target.height;
    // (supersampling stops at the largest texture a GPU can be expected to have)
    const float kMaxRenderSize = ctx_->caps().backend == rhi::Backend::WebGPU ? 8192.0f : 16384.0f;
    const float renderScale =
        std::clamp(quality_.renderScale, 0.1f, std::max(1.0f, kMaxRenderSize / static_cast<float>(std::max({outWidth, outHeight, 1u}))));
    const uint32_t width_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outWidth) * renderScale)));
    const uint32_t height_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outHeight) * renderScale)));
    if (target.depthWidth != width_ || target.depthHeight != height_ || !target.depth.image) {
        destroyImageLater(target.depth);
        // SAMPLED: renderer features read it (Scene Depth in full-screen passes); TRANSFER_SRC: frame generators and depthImage() copy it
        if (!createImage(target.depth, "Target Depth", kDepthFormat, rhi::texture_usage::DepthStencilAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc,
                         rhi::aspect::Depth, width_, height_))
            return;
        target.depthWidth = width_;
        target.depthHeight = height_;
    }
    // temporal anti-aliasing: a sub-pixel jitter every frame, last frame's camera for motion vectors
    const bool temporal = quality_.antiAliasing == AntiAliasing::TAA && post_ != nullptr;
    // an upscaler of a graphics card vendor does it in place of the engine's (Upscaler.h)
    TemporalFrame temporalFrame;
    temporalFrame.frame = ctx_->frameNumber();
    temporalFrame.view = target.view;
    temporalFrame.frameIndex = frameIndex;
    temporalFrame.renderWidth = width_;
    temporalFrame.renderHeight = height_;
    temporalFrame.outputWidth = outWidth;
    temporalFrame.outputHeight = outHeight;
    temporalFrame.sharpness = quality_.upscaleSharpness;
    temporalFrame.deltaTime = view.deltaTime;
    temporalFrame.nearClip = view.nearPlane;
    temporalFrame.farClip = view.farPlane;
    Upscaler* upscaler = temporal && !view.orthographic && !quality_.upscaler.empty() ? Upscalers::instance().find(quality_.upscaler) : nullptr;
    if (upscaler) {
        std::string error;
        if (!upscaler->prepare(*ctx_, temporalFrame, &error)) {
            if (target.failedUpscaler != upscaler->id())
                logWarn("{} cannot scale {}x{} up to {}x{}, temporal anti-aliasing does: {}", upscaler->name(), width_, height_, outWidth, outHeight, error);
            target.failedUpscaler = upscaler->id();
            upscaler = nullptr;
        } else {
            target.failedUpscaler.clear();
        }
    }
    const std::string_view upscalerId = upscaler ? upscaler->id() : "";
    const bool upscalerChanged = target.upscaler != upscalerId;
    if (upscalerChanged) {
        dropUpscaler(target);
        target.upscaler = upscalerId;
    }
    lastUpscaler_ = upscalerId;
    // frame generation needs the motion of everything, with any anti-aliasing
    const bool generate = generateFrames_ && !capture_.active && post_ && !view.orthographic && FrameGeneration::instance().frames() > 0;
    const bool wantMotionBlur = effects_ && post_ && !capture_.active && quality_.motionBlur && view.environment.motionBlur.intensity > 0.0f;
    const bool objectMotion = temporal || generate || wantMotionBlur;
    // What moved is wanted without those too: light worked out over many frames (screen space, surface cache, rays, reflections) follows
    // it by its motion, and a shadow cascade kept from an earlier frame is drawn anew where it holds it.
    const GlobalIlluminationChoice bounced = globalIlluminationOf(view.environment, quality_);
    const bool wantMoved = objectMotion || bounced.screenSpace || bounced.surfaceCache || bounced.rayTraced ||
                           (effects_ && effects_->wantsSSR(view.environment, quality_)) ||
                           (shadowSettings_.cascadeUpdate == CascadeUpdate::Staggered && sunShadowsHere(view.lighting));
    if (!wantMotionBlur) target.pastViews.clear();
    float jitterX = 0.0f, jitterY = 0.0f;
    uint32_t phase = 0;
    if (temporal) {
        const uint32_t phases = upscaler ? std::max(upscaler->jitterPhases(static_cast<float>(outWidth) / static_cast<float>(width_)), 1u) : PostProcess::kTemporalPhases;
        phase = target.frame++ % phases;
        const uint32_t i = phase + 1;
        temporalFrame.jitterX = halton(i, 2) - 0.5f;
        temporalFrame.jitterY = halton(i, 3) - 0.5f;
        jitterX = (halton(i, 2) - 0.5f) * 2.0f / static_cast<float>(width_);
        jitterY = (halton(i, 3) - 0.5f) * 2.0f / static_cast<float>(height_);
    }
    const Mat4 cameraProjection = view.depthProjection();  // reversed depth: 1 near, 0 far
    const Mat4 viewProjNoJitter = cameraProjection * view.view;
    const Mat4 projection = temporal ? jittered(cameraProjection, jitterX, jitterY) : cameraProjection;
    // a cut: the caller says so, the camera jumped, or this target was not drawn for a while (a view that was
    // hidden, e.g. the editor's Game view behind another tab): last frame's histories (anti-aliasing, motion,
    // screen-space GI) are too old to reproject
    const bool cameraCut = view.cut || !target.hasPrev || target.prevAA != quality_.antiAliasing || upscalerChanged ||
                           lengthSq(view.cameraPosition - target.prevCamera) > 50.0f * 50.0f || std::abs(view.time - target.prevTime) > 0.5f;
    const Mat4 prevViewProj = target.hasPrev && !cameraCut ? target.prevViewProj : viewProjNoJitter;

    beginRingFrame(frameIndex);
    FrameRing& ring = rings_[frameIndex];
    // GPU time of the whole frame: the first render() of a frame (later ones are thumbnails etc.).
    // Read when this frame slot comes around again (its fence was waited before recording began).
    const uint32_t q = frameIndex * kTimestampsPerFrame;
    const bool timed = timestamps_ && !ring.timed;
    if (timed && timestampsWritten_[frameIndex]) {
        uint64_t t[kTimestampsPerFrame] = {};
        if (ctx_->timestamps(timestamps_, q, kTimestampsPerFrame, t) && t[2] >= t[0])
            stats_.gpuMs = static_cast<float>(static_cast<double>(t[2] - t[0]) * timestampPeriodNs_ / 1e6);
    }
    stats_.drawCalls = 0;
    stats_.instances = 0;
    stats_.triangles = 0;
    stats_.occluded = stats_.occludedParts = stats_.occludedCasters = 0;
    if (Target::HiddenCount& hidden = target.hidden[frameIndex]; hidden.mapped && hidden.frame != UINT64_MAX && hidden.frame != ctx_->frameNumber()) {
        ctx_->invalidate(hidden.buffer, 0, UINT64_MAX);
        using HiddenCount = Target::HiddenCount;
        uint32_t counts[HiddenCount::kSlots];
        std::memcpy(counts, hidden.mapped, sizeof(counts));
        for (uint32_t slot = 0; slot < HiddenCount::kSlots; ++slot)
            if (hidden.written >> slot & 1u) (slot < HiddenCount::kCascades ? stats_.occluded : slot < HiddenCount::kParts ? stats_.occludedCasters : stats_.occludedParts) += counts[slot];
        hidden.frame = UINT64_MAX;  // (read once: a later frame without occlusion culling reports none)
    }
    stats_.shadowCascades = stats_.shadowCascadesCached = stats_.shadowViews = stats_.shadowViewsCached = stats_.shadowLights = stats_.shadowDrawCalls = 0;
    stats_.shadowTriangles = 0;
    stats_.skinnedMeshes = 0;
    stats_.skinnedVertices = 0;
    stats_.shapedMeshes = stats_.activeShapes = 0;
    if (timed) {
        ring.timed = true;
        cmd.resetQueries(timestamps_, q, kTimestampsPerFrame);
        // (AllCommands: when the frames before are done, not when this one reaches the front of the GPU's queue)
        cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, q);
    }

    // --- sort: opaque by (queue, shader, materials that share draws, mesh) for instancing, then transparent back to front
    auto validMaterial = [&](MaterialHandle m) {
        if (m >= materials_.size() || !materials_[m].alive) return MaterialHandle{0};
        const GpuShader& sh = shaders_[materials_[m].shader];
        // full-screen materials (renderer features) cannot draw meshes: the default instead
        return sh.alive && sh.pipeline && !sh.meta->state.fullScreen && sh.meta->state.vertexSource == 0 ? m : MaterialHandle{0};
    };
    {
        ME_PROFILE_SCOPE("Render: materials");
        itemMaterials_.resize(items.size());
        dropUnusedTextured();
        for (size_t i = 0; i < items.size(); ++i) {
            itemMaterials_[i] = validMaterial(items[i].material);
            if (items[i].values) itemMaterials_[i] = texturedMaterial(itemMaterials_[i], *items[i].values);
        }
        planMaterialBatches(itemMaterials_);
    }
    cache_ = &target.items;
    if (capture_.active || !reflections_ || std::exchange(reflections_->boundsOf, nullptr) != items.data()) updateBounds(items);
    const float pixelsPerMeter = std::abs(cameraProjection.m[1][1]) * 0.5f * static_cast<float>(height_);  // 1 m away
    chooseLods(items, view, pixelsPerMeter);
    lookAtTextures(view, items, viewProjNoJitter, pixelsPerMeter, cameraCut);
    // a lighting path (Render path in Project Settings > Rendering, LightingPath.h): the opaque items it can draw go
    // first, in their order; the rest of the opaque items keep theirs after them and are drawn forward
    syncLightingPath();
    bool deferredView = false;
    if (lightingPath_) {
        LightingPathView lv;
        lv.samples = msaaSamples();
        lv.orthographic = view.orthographic;
        lv.color = kHdrFormat;
        lv.quality = &quality_;
        deferredView = lightingPath_->acceptsView(lv);
    }
    const SortedCounts sortedCounts = sortItems(items, view.cameraPosition, deferredView);
    const size_t gbufferCount = sortedCounts.gbuffer, opaqueCount = sortedCounts.opaque;
    lightingPathItems_ = gbufferCount;

    build_ = FrameBuild{};
    build_.gbufferCount = gbufferCount;
    build_.gbufferTypes = sortedCounts.gbufferTypes;
    build_.view = &view;
    build_.frameIndex = frameIndex;
    build_.opaqueCount = opaqueCount;
    build_.lightRecords = std::any_of(sorted_.begin(), sorted_.begin() + static_cast<std::ptrdiff_t>(opaqueCount), [this](const DrawItem& d) {
        return d.light || (d.waitsForBake && shadowDebug_ == ShadowDebugView::LightSources);
    });
    build_.renderWidth = width_;
    build_.renderHeight = height_;
    // --- moving items (motion vectors): entities whose transform changed since this target's last frame
    std::vector<SceneInstance> prevInstances;
    findMovingItems(target, items, wantMoved, cameraCut, prevInstances);
    materialOffsets_.assign(materials_.size(), SIZE_MAX);
    surfaceJobs_.clear();
    for (const MaterialHandle m : itemMaterials_) markMaterialUsed(m);
    planPosed(frameIndex);  // which items are skinned or come deformed, where their vertices go
    finishDrawnItems();
    planShapeMotion(target, frameIndex, wantMoved);
    planMotionDraws();
    // --- renderer extensions (terrains, water, effects, ...): what they need of this view
    ExtensionFrame extensionFrame;
    extensionFrame.graph = &graph_;
    extensionFrame.frameIndex = frameIndex;
    extensionFrame.target = current_;
    extensionFrame.view = &view;
    extensionFrame.origin = view.renderOrigin;
    extensionFrame.camera = view.cameraPosition;
    extensionFrame.viewProj = viewProjNoJitter;
    // the same detail on screen at any resolution and field of view (1080 lines at 60 degrees = 1)
    extensionFrame.lodScale = view.orthographic ? 1.0f : static_cast<float>(height_) / (2.0f * std::tan(view.fovY * 0.5f)) / 935.3f;
    extensionFrame.width = width_;
    extensionFrame.height = height_;
    extensionFrame.time = view.time;
    extensionFrame.farPlane = view.farPlane;
    extensionFrame.quality = &quality_;
    extensionFrame.ambientOcclusion = effects_ && effects_->wantsAO(view.environment, quality_) && !view.orthographic;
    // (all there are, not only those in view: what is behind a curtain has to be known when it comes into view)
    extensionFrame.leaves = std::ranges::any_of(materials_, [&](const GpuMaterial& m) {
        return m.alive && m.shader < shaders_.size() && shaders_[m.shader].meta && shaders_[m.shader].meta->state.surface == SurfaceType::Leaves;
    });
    extensionFrame.reflections = quality_.screenSpaceReflections && quality_.ssrQuality > 0 && view.environment.ssr.enabled && view.environment.ssr.intensity > 0.0f;
    extensionFrame.frameSet = &build_.frameSet;
    extensionFrame.frameOffset = &build_.frameOffset;
    auto extensionData = [&](const ExtensionSlot& s) {  // what collect() stored for it
        auto data = view.lighting.extensions.find(s.id);
        extensionFrame.data = data != view.lighting.extensions.end() ? data->second.get() : nullptr;
    };
    // effects: their instances, this frame's spawns, the materials they draw with
    for (ExtensionSlot& s : extensions_) {
        extensionData(s);
        s.extension->beginView(extensionFrame);
    }

    // light found with rays (an extension's): the bakes and Baked lights are then those of what is not opaque
    if (!capture_.active && !view.orthographic && ssgi_ && effects_ && !prepassSpirv_.empty()) {
        for (ExtensionSlot& s : extensions_) {
            extensionData(s);
            build_.traced = s.extension->tracesLight(extensionFrame);
            if (!build_.traced.any()) continue;
            build_.tracer = s.extension.get();
            break;
        }
    }
    if (build_.traced.light) build_.lightRecords = false;

    // --- exposure: lights are drawn pre-exposed (in half floats 100000 lux would not fit)
    preExposure_ = capture_.active ? capture_.preExposure : post_ ? post_->preExposure(current_, view.environment, frameIndex) : 1.0f / kPi;
    if (decals_)  // what lights cast: before they are packed, which says where each one's pattern is
        decals_->beginPatterns(cmd, frameIndex, view.lighting, quality_, [&](uint64_t asset) {
            Decals::Picture p;
            uint32_t w = 0, h = 0;
            p.view = textureAtLeast(asset, quality_.decalResolution, &p.width, &p.height);
            p.serial = p.view ? textureSerial(asset) : 0;
            p.loading = !p.view && textureLoading(asset);
            p.lightProfile = lightProfile(asset);
            p.changing = renderTextureSize(asset, w, h);
            return p;
        });
    scaledLights_.assign(view.lighting.lights.begin(), view.lighting.lights.end());
    for (SceneLight& l : scaledLights_) {
        const bool inBake = view.lighting.baked && l.mode == LightMode::Baked;  // (what a loaded bake holds is not drawn again)
        const bool drawn = !inBake || build_.traced.light;
        l.intensity = drawn ? shaderIntensity(l, preExposure_) : 0.0f;
        l.castShadows &= drawn;
        l.inBase = inBake;
        const Decals::Pattern pattern = decals_ ? decals_->pattern(l.cookie) : Decals::Pattern{};
        l.patternLayer = pattern.layer;
        l.patternRound = pattern.profile;
    }

    if (probes_) {
        const std::optional<DistantLight> day = view.lighting.probes.empty() && !dayWanted_ ? std::nullopt : lightOfDay(frameIndex, view);
        if (day) day_ = day;
        probes_->prepare(cmd, current_, view.lighting.probes, view.renderOrigin, view.cameraPosition, view.farPlane, day ? &*day : nullptr);
    }

    // --- lights -> clusters (the render path), the reflection probes and the decals with them
    updateDecals(cmd, frameIndex, view, viewProjNoJitter, height_);
    clusterRecords_.clear();
    if (reflections_) clusterRecords_ = reflections_->records();
    if (decals_) clusterRecords_.insert(clusterRecords_.end(), decals_->records().begin(), decals_->records().end());
    lean_.beginView(*ctx_, viewFeatures(view));
    build_.lightsPerCluster = ClusteredLights::kGpuMaxPerCluster + static_cast<uint32_t>(alignUp(clusterRecords_.size(), 64));
    switch (renderPath_) {
        case RenderPath::ClusteredForward:
        default: clusters_->build(view, scaledLights_, maxLights_, gpuLightsWanted(view), clusterRecords_); break;
    }
    ClusteredLights& cl = *clusters_;
    const bool clustered = cl.lights().size() > cl.globalCount();
    // --- GPU-driven work (src/GpuDriven.cpp): the clusters' lights (when the GPU tests them), the camera's and the
    // cascades' culling with indirect draws; where the device buffer cannot be had, both go back to the CPU
    build_.gpuLights = cl.onGpu() && clustered;
    build_.gpuCulling = gpuCullingWanted(opaqueCount);
    if (build_.gpuCulling) {
        planBatches(opaqueCount);
        build_.compactDraws = static_cast<bool>(compactPipeline_);
        build_.casterOcclusion = sunShadowsHere(view.lighting) && casterOcclusionWanted(opaqueCount, casterOcclusion_) &&
                                 effects_->prepareShadowPyramid(shadowSettings_.cascadeResolution, std::clamp<uint32_t>(shadowSettings_.cascadeCount, 1, ShadowPlanner::kMaxCascades), view.renderOrigin);
    }
    // hidden objects and terrain patches (as many as the last frame had): the camera draws in two steps (a lighting path has
    // to know how)
    const uint32_t parts = std::exchange(target.extensionParts, 0u);
    extensionCulls_.clear();
    if ((build_.gpuCulling && occlusionWanted(opaqueCount)) || partsOcclusionWanted(parts)) {
        build_.occlusion = (gbufferCount == 0 || lightingPath_->splitsGBuffer()) && effects_->prepareOcclusionPyramid(current_, width_, height_);
        build_.cameraViews = build_.occlusion ? 2 : 1;
        build_.lastPyramid = build_.occlusion && !cameraCut && effects_->occlusionPyramid(current_).valid;
        build_.occluderViewProj = projection * view.view;
    }
    if ((build_.gpuLights || build_.gpuCulling) && !reserveGpuDriven(frameIndex, opaqueCount)) {
        build_.gpuLights = build_.gpuCulling = build_.occlusion = build_.lastPyramid = build_.compactDraws = build_.casterOcclusion = false;
        build_.cameraViews = 1;
    }
    if (build_.casterOcclusion)
        for (const bool valid : effects_->shadowPyramid().valid) build_.lastShadowPyramid |= valid;
    if (cl.onGpu() && !build_.gpuLights) clusters_->build(view, scaledLights_, maxLights_, false, clusterRecords_);
    if (build_.gpuLights) {
        // the pass's constants: the projection the clusters were cut with, the depth range, the lights
        const float n = std::max(view.nearPlane, 1e-4f), f = std::max(view.farPlane, n * 1.001f);
        const Mat4 invProj = inverse(cameraProjection);
        float push[24] = {};
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) push[c * 4 + r] = invProj.m[c][r];
        push[16] = n;
        push[17] = f;
        std::memcpy(lightPush_, push, sizeof(push));
        lightPush_[20] = static_cast<uint32_t>(cl.gpuBounds().size());
        lightPush_[21] = build_.lightsPerCluster;
    }
    lastLightsOnGpu_ = build_.gpuLights;
    lastCulledOnGpu_ = build_.gpuCulling;
    lastOcclusion_ = build_.occlusion;
    lastCasterOcclusion_ = build_.casterOcclusion;

    // --- shadows: cascades and atlas tiles to render, their casters (patches the lights' shadow indices)
    planShadows(view, opaqueCount, cameraCut);
    lastTileOcclusion_ = build_.tileOcclusion;
    if (build_.gpuCulling || build_.occlusion) planCulling(view, viewProjNoJitter, opaqueCount);
    const ShadowPlanner& planner = *shadowPlanner_;
    const bool shadowMapsBound = shadowMaps_.cascades.image && shadowMaps_.atlas.image;
    build_.shadowMapsBound = shadowMapsBound;

    // --- the render graph: the pipeline's passes and the features' passes around them
    if (!features_.empty() && featureRegistryVersion_ != RendererFeatureRegistry::instance().version())
        setFeatures(std::vector<RendererFeatureEntry>(featureEntries_));  // a feature type was (re)registered
    graph_.begin(frameIndex);
    {
        RGImportedTexture color;
        color.image = target.color.image;
        color.view = target.color.view;
        color.layout = rhi::Layout::ShaderReadOnly;  // where every frame leaves it (the UI samples it)
        color.stages = rhi::stage::FragmentShader | rhi::stage::AllTransfer;
        color.access = 0;
        color.finalLayout = rhi::Layout::ShaderReadOnly;
        color.finalStages = rhi::stage::FragmentShader;
        color.finalAccess = rhi::access::ShaderSampledRead;
        build_.output = graph_.importTexture("Camera Output", {outWidth, outHeight, target.hdrPicture ? kHdrOutputFormat : kColorFormat}, color);
        build_.color = graph_.createTexture("Camera Color", {width_, height_, kHdrFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor,
                                                                  upscaler ? rhi::texture_usage::TransferSrc : 0u});  // HDR, linear, pre-exposed
        RGImportedTexture depth;
        depth.image = target.depth.image;
        depth.view = target.depth.view;
        depth.layout = rhi::Layout::Undefined;  // cleared every frame
        depth.stages = rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests | rhi::stage::FragmentShader;
        build_.depth = graph_.importTexture("Camera Depth", {width_, height_, kDepthFormat, 1, 1, 1, rhi::VisualizeHint::DepthReversed}, depth);
        graph_.setTexture("CameraColor", build_.color);
        graph_.setTexture("CameraDepth", build_.depth);
        if (shadowMapsBound) {
            // kept between frames (the atlas caches tiles), always left readable
            RGImportedTexture sm;
            sm.layout = rhi::Layout::ShaderReadOnly;
            sm.stages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
            sm.finalLayout = rhi::Layout::ShaderReadOnly;
            sm.finalStages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
            sm.image = shadowMaps_.cascades.image;
            sm.view = shadowMaps_.cascades.view;
            sm.layerViews = shadowMaps_.cascadeLayers;
            build_.cascades = graph_.importTexture("Shadow Cascades", {shadowMaps_.cascadeResolution, shadowMaps_.cascadeResolution,
                                                                       shadowMaps_.format, shadowMaps_.cascadeCount, 1, 1, rhi::VisualizeHint::Depth}, sm);
            sm.image = shadowMaps_.atlas.image;
            sm.view = shadowMaps_.atlas.view;
            sm.layerViews.clear();
            build_.atlas = graph_.importTexture("Shadow Atlas", {shadowMaps_.atlasSize, shadowMaps_.atlasSize, shadowMaps_.format, 1, 1, 1, rhi::VisualizeHint::TileAtlas}, sm);
            graph_.setTexture("ShadowCascades", build_.cascades);
            graph_.setTexture("ShadowAtlas", build_.atlas);
        }
    }
    // the background: shown as given (post-processing scales the image by exposure / pre-exposure,
    // which is 1 once automatic exposure has settled)
    const std::array<float, 4> clearColor{srgbToLinear(view.clearColor[0]), srgbToLinear(view.clearColor[1]), srgbToLinear(view.clearColor[2]),
                                          view.clearColor[3]};
    auto cameraColorLoad = [&] {
        const RGLoad l = build_.colorStarted ? RGLoad::Load : RGLoad::Clear;
        build_.colorStarted = true;
        return l;
    };
    auto cameraDepthLoad = [&] {
        const RGLoad l = build_.depthStarted ? RGLoad::Load : RGLoad::Clear;
        build_.depthStarted = true;
        return l;
    };
    auto readShadows = [this](RGBuilder& b) {
        if (build_.cascades) b.read(build_.cascades);
        if (build_.atlas) b.read(build_.atlas);
    };

    // --- renderer extensions (terrains, water, ...): uploads, culling of the camera and the cascades
    if (shadowMapsBound) extensionFrame.cascades = &planner.cascades();
    extensionFrame.culling = &extensionCuller_;
    bool anyExtension = false;
    // The frame's phases as groups of passes (the Frame Debugger's tree, the profiler's GPU track,
    // labels in graphics debuggers). Renderer features get a group of their own (runFeatures).
    graph_.beginGroup("Prepare");
    for (ExtensionSlot& s : extensions_) {
        auto data = view.lighting.extensions.find(s.id);
        extensionFrame.data = data != view.lighting.extensions.end() ? data->second.get() : nullptr;
        s.active = s.extension->prepare(extensionFrame);
        anyExtension |= s.active;
    }
    if (anyExtension) useMaterial(0);  // its block fills the material binding of extensions' set 0 (terrains)
    const bool terrainVisible = anyExtension;  // something to draw in the camera's opaque / prepass passes
    if (!deformJobs_.empty()) {
        graph_.addPass("Deformed Meshes", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // (the same vertex buffer)
            return [this](RGContext& c) { recordDeformed(c.cmd); };
        });
    }
    if (!skinJobs_.empty()) {
        graph_.addPass("Skinning", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes vertex buffers the graph does not track
            return [this](RGContext& c) { recordSkinning(c.cmd); };
        });
    }
    if (build_.gpuLights) {
        graph_.addPass("Light Clusters", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes the clusters every lit pass reads through the frame set (not tracked by the graph)
            return [this](RGContext& c) { recordLightClusters(c.cmd); };
        });
    }
    if (build_.gpuCulling || !extensionCulls_.empty()) {
        graph_.addPass("GPU Culling", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes the indirect draws and instances of the camera's and the cascades' passes
            if (build_.lastPyramid) b.read(effects_->occlusionPyramidTexture(graph_, current_));
            if (build_.lastShadowPyramid) b.read(effects_->shadowPyramidTexture(graph_));
            return [this](RGContext& c) {
                recordCulling(c.cmd);
                recordExtensionCulling(c.cmd, false);
            };
        });
    }
    for (ExtensionSlot& s : extensions_) {  // particles: once per frame, before anything draws them
        extensionData(s);
        s.extension->recordSimulation(extensionFrame);
    }
    graph_.endGroup();  // Prepare
    runFeatures(InjectionPoint::BeforeRendering);
    runFeatures(InjectionPoint::BeforeShadows);
    if (!shadowDraws_.empty() && shadowMapsBound) {
        RGGroup group(graph_, "Shadows");
        bool anyCascade = false, anyTile = false;
        for (const ShadowDraw& d : shadowDraws_) (d.layer >= 0 ? anyCascade : anyTile) = true;
        graph_.addPass("Shadows", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.costPerLabel();  // the sun's cascades, the tiles of lamps
            if (anyCascade) {
                // a cascade kept from an earlier frame must survive the pass: read-write keeps the layers' content
                bool kept = false;
                for (const ShadowCascade& c : planner.cascades()) kept |= !c.render;
                if (kept) b.readWrite(build_.cascades, RGUsage::DepthAttachment);
                else b.write(build_.cascades, RGUsage::DepthAttachment);
            }
            if (anyTile) b.readWrite(build_.atlas, RGUsage::DepthAttachment);  // cached tiles are kept
            if (build_.lateTiles > 0) b.read(effects_->atlasPyramidTexture(graph_));  // (tiles are culled between their draws)
            return [this](RGContext& c) { recordShadows(c.cmd, build_.casterSet, build_.ringBuffer, build_.casterInstanceOffset); };
        });
        // casters behind others were left out: what of them the light sees after all
        std::vector<ScreenEffects::ShadowLayer> layers;
        for (const ShadowDraw& d : shadowDraws_)
            if (d.layer >= 0 && d.lateView >= 0)
                layers.push_back({static_cast<uint32_t>(d.layer), shadowMaps_.cascadeLayers[static_cast<size_t>(d.layer)], planner.cascades()[static_cast<size_t>(d.layer)].viewProj});
        bool lateCascades = false, lateTiles = false;
        if (!layers.empty() && !(lateCascades = effects_->recordShadowPyramid(graph_, frameIndex, build_.cascades, layers))) dropOcclusionTest(build_.cameraViews, build_.lateCascades());
        if (build_.tileOcclusion && anyTile) {  // (also tiles it does not know yet: for the next time they are drawn)
            std::vector<ScreenEffects::AtlasTile> tiles;
            for (const ShadowDraw& d : shadowDraws_)
                if (d.layer < 0) tiles.push_back({d.x, d.y, d.size});
            const bool filled = effects_->recordAtlasPyramid(graph_, frameIndex, build_.atlas, shadowMaps_.atlas.view, tiles);
            for (const ShadowDraw& d : shadowDraws_)
                if (d.layer < 0 && filled) shadowPlanner_->pyramidDrawn(planner.views()[d.view]);
            lateTiles = filled && build_.lateTiles > 0;
            if (!filled) dropOcclusionTest(cullViewCount_, cullViewCount_ + build_.tiles);
        }
        if (lateCascades) {
            graph_.addPass("Shadow Caster Culling", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(effects_->shadowPyramidTexture(graph_));
                b.sideEffects();  // writes the cascades' indirect draws and instances
                return [this](RGContext& c) { recordLateShadowCulling(c.cmd); };
            });
        }
        if (lateCascades || lateTiles) {
            graph_.addPass("Shadows (Disoccluded)", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
                b.costPerLabel();
                if (lateCascades) b.readWrite(build_.cascades, RGUsage::DepthAttachment);
                if (lateTiles) {
                    b.readWrite(build_.atlas, RGUsage::DepthAttachment);
                    b.read(effects_->atlasPyramidTexture(graph_));
                }
                return [this, lateCascades, lateTiles](RGContext& c) { recordLateShadows(c.cmd, build_.casterSet, lateCascades, lateTiles); };
            });
        }
    }
    runFeatures(InjectionPoint::AfterShadows);
    graph_.beginGroup("Environment");
    // --- the sky: LUTs, its cubemap and harmonics (ambient + reflections), the aerial perspective
    // (a side of a reflection probe is lit by the sky of the view it is drawn for; the sky itself is not in its picture)
    const bool skyRecorded = sky_ && (!capture_.active || capture_.ownSky) && view.environment.sky.type != static_cast<int32_t>(SkyType::None) && [&] {
        Sky::Inputs si;
        si.graph = &graph_;
        si.target = current_;
        si.frameIndex = frameIndex;
        si.env = &view.environment;
        si.quality = &quality_;
        si.invViewProj = inverse(projection * view.view);
        si.cameraPosition = view.cameraPosition;
        si.sunDirection = view.lighting.sunDirection;
        si.sunIlluminance = view.lighting.sunIntensity;
        for (int i = 0; i < 3; ++i) si.sunColor[i] = view.lighting.sunColor[i];
        si.preExposure = preExposure_;
        if (view.environment.sky.type == static_cast<int32_t>(SkyType::Cubemap) && view.environment.cubemapSky.texture)
            si.panorama = textureView(view.environment.cubemapSky.texture, &si.panoramaWidth);
        return sky_->record(si);
    }();
    auto readSky = [this, skyRecorded](RGBuilder& b) {
        if (!skyRecorded) return;
        if (const RGTexture t = sky_->cubeTexture()) b.read(t);
        if (const RGTexture t = sky_->aerialTexture()) b.read(t);
        if (const RGBuffer h = sky_->harmonicsBuffer()) b.read(h);
    };
    // --- clouds: their shadow map on the ground, the volumetric clouds at a reduced resolution
    const bool cloudsRecorded = clouds_ && !capture_.active && [&] {
        Clouds::Inputs ci;
        ci.graph = &graph_;
        ci.target = current_;
        ci.frameIndex = frameIndex;
        ci.env = &view.environment;
        ci.quality = &quality_;
        ci.width = width_;
        ci.height = height_;
        ci.cameraPosition = view.cameraPosition;
        ci.renderOrigin = view.renderOrigin;
        ci.viewProj = viewProjNoJitter;
        ci.preExposure = preExposure_;
        ci.time = view.time;
        ci.reset = cameraCut;
        if (view.environment.clouds.weatherMap) ci.weatherMap = textureView(view.environment.clouds.weatherMap);
        if (view.environment.cloudLayer.texture) ci.layerTexture = textureView(view.environment.cloudLayer.texture);
        ci.frameSet = &build_.frameSet;
        ci.frameOffset = &build_.frameOffset;
        ci.reads = readSky;
        if (skyRecorded && view.environment.sky.ambientFromSky) ci.skyHarmonics = sky_->harmonicsBuffer();
        ci.cubeScale = Sky::kCubeScale;
        return clouds_->record(ci);
    }();
    if (!capture_.active) cloudsDrawn_ = cloudsRecorded;
    // everything materials read through the frame set besides the shadow maps
    auto readEnvironment = [this, readSky, cloudsRecorded](RGBuilder& b) {
        readSky(b);
        if (cloudsRecorded && clouds_->shadowTexture()) b.read(clouds_->shadowTexture());
    };
    // --- extensions' compute passes of this frame (the waves; drawn after the opaque objects and the sky)
    extensionFrame.reads = [readShadows, readEnvironment](RGBuilder& b) {
        readShadows(b);
        readEnvironment(b);
    };
    bool underwater = false;
    for (ExtensionSlot& s : extensions_) {
        if (!s.active) continue;
        auto data = view.lighting.extensions.find(s.id);
        extensionFrame.data = data != view.lighting.extensions.end() ? data->second.get() : nullptr;
        s.active = s.extension->record(extensionFrame);
        underwater |= s.active && s.extension->cameraInside();
    }
    graph_.endGroup();  // Environment
    // --- depth + normals prepass (when screen-space ambient occlusion or reflections are on)
    ScreenEffects::Camera fxCamera;
    fxCamera.viewProj = projection * view.view;
    fxCamera.invViewProj = inverse(fxCamera.viewProj);
    fxCamera.prevViewProj = prevViewProj;
    fxCamera.view = view.view;
    fxCamera.position = view.cameraPosition;
    fxCamera.focalPixels = std::abs(projection.m[1][1]) * static_cast<float>(height_) * 0.5f;  // (Vulkan: y flipped)
    fxCamera.nearPlane = view.nearPlane;
    fxCamera.farPlane = view.farPlane;
    if (effects_) effects_->beginView();
    // features drawing before the opaque objects run first (the prepass then keeps what they drew)
    runFeatures(InjectionPoint::BeforeOpaque);
    graph_.beginGroup("Depth and Screen Effects");
    // particle lights into this view's clusters (every lit material reads them), sorted particles
    for (ExtensionSlot& s : extensions_) {
        extensionData(s);
        s.extension->recordViewCompute(extensionFrame);
    }
    // MSAA: the opaque objects into multisampled targets, resolved before the sky (unless features
    // already drew into the camera targets: then this frame goes without)
    const uint32_t samples = msaaSamples();
    const bool anyOpaque = opaqueCount > 0 || terrainVisible;
    const bool msaa = samples > 1 && anyOpaque && !build_.colorStarted && !build_.depthStarted && effects_ && effects_->msaaReady();
    RGTexture msColor, msDepth;
    bool msColorStarted = false, msDepthStarted = false;
    if (msaa) {
        msColor = graph_.createTexture("Camera Color (MSAA)", {width_, height_, kHdrFormat, 1, 1, samples, rhi::VisualizeHint::HdrColor});
        msDepth = graph_.createTexture("Camera Depth (MSAA)", {width_, height_, kDepthFormat, 1, 1, samples, rhi::VisualizeHint::DepthReversed});
    }
    // Occlusion culling, after the first pass that draws the camera's depth (the prepass, a lighting path's G-buffer or the
    // opaque pass): the pyramid of what it drew, then the items last frame's pyramid hid are tested again. True: the
    // caller draws the late view (1) of the same items; from then on the camera's view (0) has everything visible.
    bool disoccluded = false, lateDraws = false;
    auto recordOcclusion = [&](RGTexture depth) {
        if (!build_.occlusion || disoccluded) return false;
        disoccluded = true;
        RGGroup group(graph_, "Occlusion Culling");
        if (!effects_->recordOcclusionPyramid(graph_, current_, frameIndex, depth, build_.occluderViewProj)) {
            build_.lastPyramid = false;  // no second test this frame: no first one either
            dropOcclusionTest(0, 1);
            return false;
        }
        graph_.addPass("Occlusion Culling", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(effects_->occlusionPyramidTexture(graph_, current_));
            b.sideEffects();  // writes the camera's indirect draws and instances
            return [this](RGContext& c) {
                recordLateCulling(c.cmd);
                recordExtensionCulling(c.cmd, true);
            };
        });
        lateDraws = true;
        return true;
    };
    // the lighting path's items (LightingPath.h): its G-buffer has their depth and normals, so they are not in the prepass;
    // the prepass and the opaque pass draw the others, [forwardBegin, opaqueCount)
    const bool deferred = lightingPath_ && build_.gbufferCount > 0;
    const size_t forwardBegin = deferred ? build_.gbufferCount : 0;
    LightingPathFrame lf;
    if (deferred) {
        lf.graph = &graph_;
        lf.frameIndex = frameIndex;
        lf.target = current_;
        lf.width = width_;
        lf.height = height_;
        lf.samples = msaa ? samples : 1;
        lf.color = msaa ? msColor : build_.color;
        lf.depth = msaa ? msDepth : build_.depth;
        lf.normals = graph_.createTexture(msaa ? "G-Buffer Normal (MSAA)" : "G-Buffer Normal",
                                          {width_, height_, lightingPath_->gbufferFormats()[kGBufferNormals], 1, 1, lf.samples, rhi::VisualizeHint::NormalsWorld});
        lf.clearColor = clearColor;
        lf.items = static_cast<uint32_t>(build_.gbufferCount);
        lf.surfaceTypes = build_.gbufferTypes;
        lf.frameSet = &build_.frameSet;
        lf.frameOffset = &build_.frameOffset;
        lf.drawGBuffer = [this](RGContext& c) { drawGBuffer(c); };
        if (build_.occlusion) {
            lf.recordOcclusion = [&recordOcclusion, &lf] { return recordOcclusion(lf.depth); };
            lf.drawDisoccluded = [this](RGContext& c) { drawGBuffer(c, 1); };
        }
        lf.stats = &stats_;
    }
    bool gbufferDrawn = false;
    // the objects' light records on the screen (me_baselight.slang), once the depth is complete: for the lighting path (all
    // samples), screen-space GI and the debug view (one per pixel)
    RGTexture surfaceLights, oneSurfaceLight;
    auto drawnLights = [&] {
        if (!surfaceLights && build_.lightRecords) surfaceLights = recordSurfaceLights(msaa ? msDepth : build_.depth, msaa ? samples : 1);
        return surfaceLights;
    };
    auto resolvedLights = [&] {
        if (!oneSurfaceLight && drawnLights())
            oneSurfaceLight = msaa ? effects_->recordMsaaLightsResolve(graph_, frameIndex, surfaceLights) : surfaceLights;
        return oneSurfaceLight;
    };
    auto recordGBuffer = [&] {
        gbufferDrawn = true;
        const bool started = msaa ? msDepthStarted : build_.depthStarted;
        lf.depthLoad = started ? RGLoad::Load : RGLoad::Clear;
        (msaa ? msDepthStarted : build_.depthStarted) = true;
        lightingPath_->recordGBuffer(lf);
    };
    const bool wantAO = effects_ && effects_->wantsAO(view.environment, quality_) && !view.orthographic;
    const bool wantSSR = effects_ && effects_->wantsSSR(view.environment, quality_) && !view.orthographic;
    // screen-space global illumination (docs/design/ssgi.md): replaces GTAO, needs the prepass
    const ExtensionTracing& traced = build_.traced;
    const bool wantTraced = build_.tracer && anyOpaque;
    const bool wantSSGI = ssgi_ && effects_ && (globalIlluminationOf(view.environment, quality_).screenSpace || traced.light) && !view.orthographic &&
                          !prepassSpirv_.empty() && anyOpaque;
    ScreenSpaceGI::Inputs ssgiOff;  // off for this view: placeholders in the frame set, the history forgotten
    ssgiOff.graph = &graph_;
    ssgiOff.target = current_;
    ssgiOff.env = &view.environment;
    if (ssgi_) {
        ssgi_->beginView();
        if (!wantSSGI) ssgi_->record(ssgiOff);
    }
    // motion vectors: the camera's (from the depth), then objects that moved since the last frame (TAA, motion
    // blur; with SSGI right after the prepass, otherwise after the opaque objects)
    auto recordMotionVectors = [&]() {
        RGGroup group(graph_, "Motion Vectors");
        PostProcess::TemporalInputs t;
        t.graph = &graph_;
        t.target = current_;
        t.frameIndex = frameIndex;
        t.depth = build_.depth;
        t.invViewProj = inverse(projection * view.view);
        t.viewProj = viewProjNoJitter;
        t.prevViewProj = prevViewProj;
        build_.motion = post_ ? post_->recordCameraMotion(t) : RGTexture{};
        graph_.setTexture("MotionVectors", build_.motion);
        if (build_.motion && !movingItems_.empty() && motionPipeline_[0]) {
            graph_.addPass("Object Motion", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.motion, RGLoad::Load);
                b.setDepth(build_.depth, RGLoad::Load, kFarDepth, false);
                return [this](RGContext& c) { drawObjectMotion(c); };
            });
        }
    };
    // contact shadows of the main light: from the prepass depth (which they turn on)
    const ContactShadowSettings& contact = shadowSettings_.contact;
    const bool wantContact = effects_ && contact.enabled && quality_.contactShadowSteps > 0 && !planner.cascades().empty() && !view.orthographic;
    auto recordContact = [&](RGTexture depth, RGTexture normals) {
        if (!effects_) return;
        effects_->recordContactShadows(graph_, current_, frameIndex, contact, wantContact && depth ? quality_.contactShadowSteps : 0, fxCamera,
                                       inverse(projection), view.lighting.sunDirection, depth, normals, temporal);
    };
    // Light probes: asked once for the screen, not by every pixel and layer of the surfaces (not beside screen-space GI, whose
    // passes ask them already and whose light has the place in the frame set)
    ProbeScreen& probeScreen = probes_->screen();
    probeScreen.beginView();
    const bool wantProbes = probeScreen.ready() && !wantSSGI && probes_->frameData()[8] > 0.5f;
    lastDepthPrepass_ = false;
    if ((wantAO || wantSSR || wantContact || wantSSGI || wantTraced || wantProbes) && !prepassSpirv_.empty() && anyOpaque) {
        // one sample per pixel for the effects: the target drawn into, with MSAA sample 0 of it
        const RGTexture depthTarget = msaa ? msDepth : build_.depth;
        const RGTexture normals =
            deferred && !msaa ? lf.normals
                              : graph_.createTexture("Normals", {width_, height_, ScreenEffects::kNormalFormat, 1, 1, 1, rhi::VisualizeHint::NormalsWorld});
        const RGTexture normalsTarget =
            deferred ? lf.normals
            : msaa   ? graph_.createTexture("Normals (MSAA)", {width_, height_, ScreenEffects::kNormalFormat, 1, 1, samples, rhi::VisualizeHint::NormalsWorld})
                     : normals;
        if (forwardBegin < opaqueCount || terrainVisible) {
            // (before the G-buffer: where a forward surface is in front, the G-buffer stays empty)
            const RGLoad depthLoad = msaa ? RGLoad::Clear : cameraDepthLoad();
            graph_.addPass("Depth Prepass", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, normalsTarget, RGLoad::Clear, {0, 0, 0, 0});
                b.setDepth(depthTarget, depthLoad, kFarDepth, true);
                return [this, forwardBegin, opaqueCount, terrainVisible](RGContext& c) {
                    drawPrepass(c, forwardBegin, opaqueCount);
                    if (terrainVisible) drawExtensionsPrepass(c);
                };
            });
            if (msaa) msDepthStarted = true;
            lf.normalsLoad = RGLoad::Load;
        }
        if (deferred) recordGBuffer();  // (with the occlusion culling between its passes)
        else recordOcclusion(depthTarget);
        const bool lateTerrain = lateDraws && terrainVisible && !extensionCulls_.empty();
        if ((lateDraws && forwardBegin < opaqueCount) || lateTerrain) {
            graph_.addPass("Depth Prepass (Disoccluded)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, normalsTarget, RGLoad::Load);
                b.setDepth(depthTarget, RGLoad::Load, kFarDepth, true);
                return [this, forwardBegin, opaqueCount, lateTerrain](RGContext& c) {
                    drawPrepass(c, forwardBegin, opaqueCount, 1);
                    if (lateTerrain) drawExtensionsDisoccluded(c, true);
                };
            });
        }
        if (msaa) {
            effects_->recordMsaaPrepassResolve(graph_, frameIndex, msDepth, normalsTarget, build_.depth, normals);
            build_.depthStarted = true;
        }
        graph_.setTexture("CameraNormals", normals);
        // the depth pyramid shared by SSR and SSGI (docs/design/ssgi.md §3.1; SSR: for the color history's mips)
        const RGTexture pyramid =
            wantSSGI || wantSSR || wantTraced ? effects_->recordDepthPyramid(graph_, current_, frameIndex, build_.depth, inverse(projection)) : RGTexture{};
        // SSGI accumulates over frames before the opaque objects: the motion vectors (camera, then moving
        // objects) right after the prepass, which has every opaque surface then; TAA uses the same ones. Reflections read last
        // frame's picture where the thing they show was then.
        if (pyramid) recordMotionVectors();
        ExtensionTraceInputs rays;  // what an extension that finds light with rays gets
        if (pyramid && wantTraced) {
            for (ExtensionSlot& s : extensions_)
                if (s.extension.get() == build_.tracer) extensionData(s);
            rays.frame = &extensionFrame;
            rays.depthPyramid = pyramid;
            rays.normals = normals;
            rays.motion = build_.motion;
            const float before = effects_->colorHistoryExposure(current_);
            if (!cameraCut && before > 0.0f && effects_->colorHistoryHasMips(current_)) rays.colorHistory = effects_->colorHistory(graph_, current_);
            if (rays.colorHistory) rays.historyExposure = preExposure_ / before;
            rays.colorHistoryMips = effects_->colorHistoryMips(current_);
            rays.preExposure = preExposure_;
            rays.invProj = inverse(projection);
            rays.cut = cameraCut;
        }
        if (pyramid && wantSSGI) {
            ScreenSpaceGI::Inputs si;
            si.graph = &graph_;
            si.target = current_;
            si.frameIndex = frameIndex;
            si.env = &view.environment;
            si.quality = quality_.ssgiQuality;
            si.pyramid = pyramid;
            si.normals = normals;
            si.motion = build_.motion;
            si.surfaceLights = resolvedLights();
            si.noSurfaceLights = noSurfaceLights(1);
            si.invProj = inverse(projection);
            si.preExposure = preExposure_;
            si.pyramidMips = effects_->depthPyramidMips(current_);
            si.reset = cameraCut;
            si.origin = view.renderOrigin;
            si.camera = view.cameraPosition;
            si.lighting = &view.lighting;
            si.debug = shadowDebug_ == ShadowDebugView::SsgiAccumulated ? 1u : shadowDebug_ == ShadowDebugView::SsgiRaw ? 2u : 0u;
            si.frameSet = &build_.frameSet;
            si.frameOffset = &build_.frameOffset;
            si.reads = readEnvironment;
            if (rays.frame && traced.light) {
                si.traced = &traced;
                si.trace = [&](RGTexture a, RGTexture b) { return build_.tracer->recordTracedLight(rays, a, b); };
            }
            if (rays.frame && traced.memory) {
                si.findHome = [&](uint32_t was) { return build_.tracer->tracedHome(rays, was); };
                si.traceMemory = [&](RGTexture probes, RGTexture distances, bool all) { return build_.tracer->recordTracedMemory(rays, probes, distances, all); };
            }
            si.memoryReady = traced.memoryReady;
            ssgi_->record(si);
        }
        if (wantProbes) probeScreen.record({&graph_, current_, frameIndex, build_.depth, normals, &build_.frameSet, &build_.frameOffset, readEnvironment});
        // without AO / SSR the prepass is there for contact shadows alone: the calls below then only
        // reset what those effects left from earlier frames (their passes need the flags)
        // (SSGI on: its visibility bitmask gives the ambient occlusion, GTAO does not run. A surface cache and live light know
        // the light of the room, not what a crease smaller than their patches and filters takes of it: GTAO beside them)
        const bool gtao = wantAO && (!wantSSGI || traced.light);
        effects_->recordOcclusion(graph_, current_, frameIndex, view.environment, fxCamera, gtao ? build_.depth : RGTexture{},
                                  gtao ? normals : RGTexture{}, temporal, traced.light ? traced.detail : 0.0f, traced.light ? traced.detailByDepth : 0.0f, deferred);
        const bool traceReflections = rays.frame && traced.reflections, reflecting = wantSSR || traceReflections;
        std::function<bool(RGTexture, RGTexture)> addTraced;
        if (traceReflections) addTraced = [&](RGTexture screen, RGTexture out) { return build_.tracer->recordTracedReflections(rays, screen, out); };
        // How smooth a surface is decides what it reflects. The G-buffer says it; for what is drawn without one, the last frame's picture does
        build_.keepSmoothness = reflecting && (!deferred || forwardBegin < opaqueCount || terrainVisible);
        // (traced reflections are at half the resolution. Both kinds at different ones: then every pixel's)
        const uint32_t texel = !wantSSR ? 2 : ScreenEffects::reflectionDivisor(quality_.ssrQuality), knownTexel = !traceReflections || texel == 2 ? texel : 1;
        const RGTexture known = build_.keepSmoothness
                                    ? effects_->knownNormals(graph_, current_, frameIndex, fxCamera, build_.depth, normals, build_.motion, cameraCut, knownTexel)
                                    : RGTexture{};
        effects_->recordReflections(graph_, current_, frameIndex, view.environment, fxCamera, reflecting ? build_.depth : RGTexture{},
                                    reflecting ? (known ? known : normals) : RGTexture{}, preExposure_, addTraced, wantSSR, reflectionsMinSmoothness(view.environment, traced), temporal,
                                    deferred || known, build_.motion, cameraCut, quality_.ssrQuality, deferred);
        if (rays.frame && traced.sunShadows && sunShadowsHere(view.lighting))
            effects_->recordTracedShadows(graph_, current_, width_, height_, [&](RGTexture out) { return build_.tracer->recordTracedShadows(rays, out); });
        if (!effects_->shadowsTraced()) recordContact(build_.depth, normals);
    } else {
        // no effect reads the depth: first the depth alone all the same, where lighting what ends up hidden would cost more
        lastDepthPrepass_ = forwardBegin < opaqueCount && depthPrepassWanted(view);
        if (lastDepthPrepass_) {
            const RGTexture depthTarget = msaa ? msDepth : build_.depth;
            const RGLoad depthLoad = msaa ? RGLoad::Clear : cameraDepthLoad();
            graph_.addPass("Depth Prepass", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setDepth(depthTarget, depthLoad, kFarDepth, true);
                return [this, forwardBegin, opaqueCount](RGContext& c) { drawPrepass(c, forwardBegin, opaqueCount, 0, false); };
            });
            if (msaa) msDepthStarted = true;
            // (a terrain is only in the opaque pass: that pass then has to come before the test of what is hidden)
            if (!deferred && !terrainVisible) recordOcclusion(depthTarget);
            if (lateDraws) {
                graph_.addPass("Depth Prepass (Disoccluded)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                    b.setDepth(depthTarget, RGLoad::Load, kFarDepth, true);
                    return [this, forwardBegin, opaqueCount](RGContext& c) { drawPrepass(c, forwardBegin, opaqueCount, 1, false); };
                });
            }
        }
        if (effects_) {
            effects_->recordOcclusion(graph_, current_, frameIndex, view.environment, fxCamera, {}, {});
            effects_->recordReflections(graph_, current_, frameIndex, view.environment, fxCamera, {}, {}, preExposure_);
            recordContact({}, {});
        }
    }
    auto readScreenEffects = [this](RGBuilder& b) {
        if (!effects_) return;
        if (const RGTexture t = effects_->occlusionTexture()) b.read(t);
        if (const RGTexture t = effects_->reflectionsTexture()) b.read(t);
        if (const RGTexture t = effects_->reflectionHistoryTexture()) b.read(t);
        if (const RGTexture t = effects_->contactShadowTexture()) b.read(t);
        if (const RGTexture t = probes_->screen().texture()) b.read(t);
        if (ssgi_ && ssgi_->lightTexture()) {
            b.read(ssgi_->lightTexture());
            b.read(ssgi_->chromaTexture());
            b.read(ssgi_->normalTexture());
            if (ssgi_->ledgeTexture()) b.read(ssgi_->ledgeTexture());
            if (ssgi_->memoryTexture()) {
                b.read(ssgi_->memoryTexture());
                b.read(ssgi_->memoryDistances());
            }
        }
    };
    graph_.endGroup();  // Depth and Screen Effects
    graph_.beginGroup("Opaque");
    // the lighting path's items: drawn now unless the screen effects needed them before, and lit; the forward opaque pass
    // then draws the others over them
    if (deferred) {
        if (!gbufferDrawn) recordGBuffer();
        lf.colorLoad = msaa ? RGLoad::Clear : cameraColorLoad();
        msColorStarted = msaa;
        lf.reads = [readShadows, readEnvironment, readScreenEffects](RGBuilder& b) {
            readShadows(b);
            readEnvironment(b);
            readScreenEffects(b);
        };
        lf.surfaceLights = drawnLights();
        if (!lf.surfaceLights) lf.noSurfaceLights = noSurfaceLights(lf.samples);
        lightingPath_->recordLighting(lf);
    }
    // (without a prepass or a lighting path's G-buffer before it, occlusion culling splits this pass)
    {
        const RGTexture colorTarget = msaa ? msColor : build_.color, depthTarget = msaa ? msDepth : build_.depth;
        const RGLoad colorLoad = msaa ? (msColorStarted ? RGLoad::Load : RGLoad::Clear) : cameraColorLoad();
        const RGLoad depthLoad = msaa ? (msDepthStarted ? RGLoad::Load : RGLoad::Clear) : cameraDepthLoad();
        const bool split = build_.occlusion && !disoccluded;
        auto reads = [&](RGBuilder& b) {
            readShadows(b);
            readEnvironment(b);
            readScreenEffects(b);
        };
        graph_.addPass(msaa ? "Opaque (MSAA)" : "Opaque", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, colorTarget, colorLoad, clearColor);
            b.setDepth(depthTarget, depthLoad, kFarDepth, true);
            reads(b);
            return [this, forwardBegin, opaqueCount, terrainVisible, split](RGContext& c) {
                drawRange(c, forwardBegin, opaqueCount, false);
                if (terrainVisible) drawExtensionsOpaque(c);
                if (!split) drawExtensionEffects(c);
            };
        });
        if (split) {
            const bool late = recordOcclusion(depthTarget);
            graph_.addPass(msaa ? "Opaque (Disoccluded, MSAA)" : "Opaque (Disoccluded)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, colorTarget, RGLoad::Load);
                b.setDepth(depthTarget, RGLoad::Load, kFarDepth, true);
                reads(b);
                return [this, forwardBegin, opaqueCount, late](RGContext& c) {
                    if (late) drawRange(c, forwardBegin, opaqueCount, false, 1);
                    if (late && !extensionCulls_.empty()) drawExtensionsDisoccluded(c, false);
                    drawExtensionEffects(c);
                };
            });
        }
    }
    if (objectMotion && !build_.motion && !msaa) recordMotionVectors();  // (with samples per pixel: once they are resolved)
    // the sky where nothing was drawn, then the air in front of what was
    if (msaa) {
        // the sky + clouds behind every pixel any sample sees them through, then the samples averaged over it
        const RGTexture background = graph_.createTexture("Background", {width_, height_, kHdrFormat});
        effects_->recordMsaaFarDepth(graph_, frameIndex, msDepth, background, build_.depth, clearColor);
        if (skyRecorded) {
            sky_->recordBackground(graph_, frameIndex, background, build_.depth);
            if (cloudsRecorded) clouds_->recordApply(graph_, frameIndex, background, build_.depth);
        }
        effects_->recordMsaaResolve(graph_, frameIndex, msColor, msDepth, background, build_.color, build_.depth);
        build_.colorStarted = build_.depthStarted = true;
    } else if (skyRecorded) {
        sky_->recordBackground(graph_, frameIndex, build_.color, build_.depth);
        if (cloudsRecorded) clouds_->recordApply(graph_, frameIndex, build_.color, build_.depth);
    }
    // this frame's opaque scene + sky for the next frame's SSR: before the water, the air, the fog and the
    // transparent surfaces (their color does not belong to the surfaces in the depth buffer)
    RGTexture opaquePicture;
    if ((wantSSR || wantSSGI || wantTraced) && build_.colorStarted)
        opaquePicture = effects_->recordColorHistory(graph_, current_, frameIndex, build_.color, preExposure_);  // (with mips: SSGI, SSR on rough surfaces)
    if (build_.keepSmoothness && build_.colorStarted) effects_->recordSmoothness(graph_, current_, frameIndex, build_.color);
    for (ExtensionSlot& s : extensions_)
        if (s.active) s.extension->recordAfterSky(graph_, build_.color, build_.depth);
    graph_.endGroup();  // Opaque
    graph_.beginGroup("Atmosphere");
    // The light a live GI method found, in the air in front of the camera (docs/design/ssgi.md, section 24): for the fog and for what is
    // transparent. Made once, when the first of them asks.
    bool giVolumeRecorded = false;
    auto recordGiVolume = [&] {
        if (giVolumeRecorded || !opaquePicture || !wantSSGI) return;
        giVolumeRecorded = true;
        ScreenSpaceGI::VolumeInputs vi;
        vi.graph = &graph_;
        vi.target = current_;
        vi.frameIndex = frameIndex;
        vi.picture = opaquePicture;
        vi.pictureMips = effects_->colorHistoryMips(current_);
        vi.invProj = inverse(projection);
        vi.frameSet = &build_.frameSet;
        vi.frameOffset = &build_.frameOffset;
        vi.reads = readEnvironment;
        ssgi_->recordVolume(vi);
    };
    auto readGiVolume = [this](RGBuilder& b) {
        if (ssgi_ && ssgi_->volumeTexture()) b.read(ssgi_->volumeTexture());
    };
    if (fog_ && !capture_.active && view.environment.fog.enabled) recordGiVolume();
    // --- fog: its frame data, the volumetric froxels (lit by the shadow maps, the lights and what is around: the sky,
    // light probes, or the GI's light in the air, which is why it comes after the opaque objects)
    const bool fogRecorded = fog_ && !capture_.active && [&] {
        Fog::Inputs fi;
        fi.graph = &graph_;
        fi.target = current_;
        fi.frameIndex = frameIndex;
        fi.env = &view.environment;
        fi.quality = &quality_;
        fi.width = width_;
        fi.height = height_;
        fi.cameraPosition = view.cameraPosition;
        const Mat4 invView = inverse(view.view);
        fi.cameraForward = normalize(Vec3{-invView.m[2][0], -invView.m[2][1], -invView.m[2][2]});
        fi.orthographic = view.orthographic;
        fi.viewProj = viewProjNoJitter;
        fi.preExposure = preExposure_;
        fi.sunLight = view.lighting.sunIntensity;
        fi.sunFogIntensity = view.lighting.sunFogIntensity;
        fi.lights = cl.sources();
        fi.time = view.time;
        fi.reset = cameraCut;
        if (build_.depthStarted) fi.depth = build_.depth;
        fi.volumes = &view.lighting.fogVolumes;
        fi.frameSet = &build_.frameSet;
        fi.frameOffset = &build_.frameOffset;
        fi.reads = [readShadows, readEnvironment, readGiVolume](RGBuilder& b) {
            readShadows(b);
            readEnvironment(b);
            readGiVolume(b);
        };
        return fog_->record(fi);
    }();
    // the air in front of everything (not under water: the water is in front instead)
    if (skyRecorded && !underwater) sky_->recordAerialPerspective(graph_, frameIndex, build_.color, build_.depth);
    if (fogRecorded && !underwater) fog_->recordApply(graph_, frameIndex, build_.color, build_.depth, &build_.frameSet, &build_.frameOffset, readGiVolume);
    if (underwater)
        for (ExtensionSlot& s : extensions_)
            if (s.active && s.extension->cameraInside()) s.extension->recordCameraInside(graph_, build_.color, build_.depth);
    // the depth range this frame sees (opaque objects, terrains, water): next frames fit the cascades to it
    if (effects_ && !capture_.active && shadowSettings_.fitToDepth && !planner.cascades().empty() && !view.orthographic && build_.depthStarted)
        effects_->recordDepthRange(graph_, current_, frameIndex, build_.depth, inverse(projection), view.nearPlane,
                                   std::min(view.farPlane, shadowSettings_.distance));
    graph_.endGroup();  // Atmosphere
    // the shadows' debug views (editor): tints the picture after the opaque objects
    if (shadowDebug_ != ShadowDebugView::None && shadowDebug_ != ShadowDebugView::LightSources && shadowDebugMaterial_ && build_.colorStarted && build_.depthStarted) {
        RGGroup group(graph_, "Debug Views");
        const std::array<float, 4> mode{static_cast<float>(shadowDebug_), 0, 0, 0};
        std::array<float, 4> drawn{};
        for (size_t c = 0; c < planner.cascades().size() && c < 4; ++c) drawn[c] = planner.cascades()[c].render ? 1.0f : 0.0f;
        if (mode != shadowDebugValues_[0] || drawn != shadowDebugValues_[1]) {
            MaterialFile values = materials_[shadowDebugMaterial_].values;
            values.values["_Mode"] = mode;
            values.values["_Drawn"] = drawn;
            updateMaterial(shadowDebugMaterial_, values);
            shadowDebugValues_[0] = mode;
            shadowDebugValues_[1] = drawn;
        }
        RenderContext ctx;
        ctx.graph_ = &graph_;
        ctx.renderer_ = this;
        ctx.view_ = &view;
        ctx.width_ = width_;
        ctx.height_ = height_;
        ctx.frameIndex_ = frameIndex;
        ctx.fullScreen("Shadow Debug", shadowDebugMaterial_, build_.color, build_.color);
    }
    if (shadowDebug_ == ShadowDebugView::LightSources && build_.colorStarted && build_.depthStarted) {
        RGGroup group(graph_, "Debug Views");
        recordLightSourcesView(frameIndex, resolvedLights());
    }
    runFeatures(InjectionPoint::AfterOpaque);
    if (view.drawGrid) {
        RGGroup group(graph_, "Editor");
        graph_.addPass("Grid", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, build_.color, cameraColorLoad(), clearColor);
            b.setDepth(build_.depth, cameraDepthLoad(), kFarDepth, true);
            return [this](RGContext& c) { drawGrid(c); };
        });
    }
    runFeatures(InjectionPoint::BeforeTransparent);
    graph_.beginGroup("Transparent");
    // effects: the scene behind them (soft particles, distortion; depth collisions next frame), then their
    // draws of this pass
    for (ExtensionSlot& s : extensions_) {
        extensionData(s);
        s.extension->recordBeforeTransparent(extensionFrame, build_.colorStarted ? build_.color : RGTexture{},
                                             build_.depthStarted ? build_.depth : RGTexture{});
    }
    collectExtensionTransparent();
    if (opaqueCount < sorted_.size() || !extensionTransparent_.empty()) {
        orderTransparent();
        recordGiVolume();  // (what is transparent has no light of the GI on it)
        // glass shows what is behind it: the pass is split where the picture so far is copied for it (material-types.md)
        // (not in a probe's small pictures: there it shows the surroundings alone)
        const std::vector<size_t> copies = capture_.active || !effects_ ? std::vector<size_t>{} : glassCopies(quality_.refractionLayers, Frustum::fromViewProj(viewProjNoJitter, true));
        RGTexture behind;
        auto addTransparent = [&](size_t begin, size_t end) {
            graph_.addPass("Transparent", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.color, cameraColorLoad(), clearColor);
                b.setDepth(build_.depth, cameraDepthLoad(), kFarDepth, true);
                readShadows(b);
                readEnvironment(b);
                readGiVolume(b);
                if (behind) b.read(behind);
                if (fogRecorded && fog_->volumeTexture()) b.read(fog_->volumeTexture());
                for (ExtensionSlot& s : extensions_) s.extension->readTransparent(b);
                return [this, begin, end, behind](RGContext& c) {
                    if (behind)
                        if (const rhi::ResourceSet set = behindSet(c.frameIndex, c.view(behind))) build_.behindSet = set;
                    drawTransparent(c, begin, end);
                };
            });
        };
        size_t next = 0;
        for (const size_t at : copies) {
            if (at > next || !build_.colorStarted || !build_.depthStarted) addTransparent(next, at);  // (an empty scene: cleared first)
            const RGTexture copy = effects_->recordSceneBehind(graph_, current_, frameIndex, build_.color, build_.depth, inverse(projection), behind);
            if (copy) behind = copy;
            next = at;
        }
        if (next < transparentOrder_.size()) addTransparent(next, transparentOrder_.size());
    }
    graph_.endGroup();  // Transparent
    runFeatures(InjectionPoint::AfterTransparent);
    runFeatures(InjectionPoint::BeforePostProcessing);
    // --- post-processing: HDR camera color -> the output (or, when features run after it, a
    // linear image they work on, encoded into the output at the end)
    if (capture_.active) {  // a side of a reflection probe: the light itself goes into its cube
        if (!build_.colorStarted || !build_.depthStarted)
            graph_.addPass("Clear", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.color, cameraColorLoad(), clearColor);
                b.setDepth(build_.depth, cameraDepthLoad(), kFarDepth, true);
                return {};
            });
        reflections_->recordSide(graph_, frameIndex, build_.color, build_.depth, preExposure_);
    } else {
        RGGroup group(graph_, "Post-processing");
        bool featuresAfter = false;
        for (const ActiveFeature& f : features_)
            if (f.entry.enabled && !f.failed && f.feature && (f.point == InjectionPoint::AfterPostProcessing || f.point == InjectionPoint::AfterRendering))
                featuresAfter = true;
        if (!build_.colorStarted) {  // nothing was drawn at all: the background
            graph_.addPass("Clear", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.color, cameraColorLoad(), clearColor);
                return {};
            });
        }
        // light shafts (before temporal anti-aliasing, which then smooths their edges at things in front) and lens flares (after
        // everything that blurs the picture: they are made in the lens, not in the scene)
        LensLight::Frame lens;
        const bool lensLight = lensLight_ && post_ && quality_.postProcessing && !view.orthographic && !underwater &&
                               (view.environment.lightShafts.intensity > 0.0f || view.environment.lensFlare.intensity > 0.0f);
        if (lensLight) {
            lens.graph = &graph_;
            lens.frameIndex = frameIndex;
            lens.env = &view.environment;
            lens.lighting = &view.lighting;
            lens.cameraPosition = view.cameraPosition;
            lens.viewProj = fxCamera.viewProj;
            lens.viewProjNoJitter = viewProjNoJitter;
            lens.focal = std::abs(projection.m[1][1]) * 0.5f;
            lens.preExposure = preExposure_;
            if (view.environment.sky.type == static_cast<int32_t>(SkyType::Physical)) {
                float air[3];
                Sky::sunTransmittance(view.environment.physicalSky, view.cameraPosition.y, normalize(view.lighting.sunDirection), view.environment.physicalSky.sunDiskSize, air);
                lens.sunTransmittance = {air[0], air[1], air[2]};
            }
            lens.depth = build_.depth;
            if (cloudsRecorded) lens.clouds = clouds_->cloudsTexture();
            lens.texture = [this](uint64_t asset, uint32_t* width, uint32_t* height) { return textureView(asset, width, height); };
            // (volumetric fog draws real ones: never both)
            if (!(fogRecorded && fog_->volumeTexture())) lensLight_->recordShafts(lens, build_.color);
        }
        if ((wantMotionBlur || generate) && !build_.motion) recordMotionVectors();
        // temporal anti-aliasing: this frame + the history -> the output's size (upscaling below a render scale of 1)
        const RGTexture frameDepth = build_.depth, frameMotion = build_.motion;
        temporalFrame.preExposure = preExposure_;
        temporalFrame.reset = cameraCut;
        temporalFrame.verticalFov = 2.0f * std::atan(1.0f / std::max(std::abs(cameraProjection.m[1][1]), 1e-6f));
        temporalFrame.aspect = std::abs(cameraProjection.m[1][1] / cameraProjection.m[0][0]);
        temporalFrame.cameraPosition = view.cameraPosition;
        temporalFrame.cameraRight = {view.view.m[0][0], view.view.m[1][0], view.view.m[2][0]};
        temporalFrame.cameraUp = {view.view.m[0][1], view.view.m[1][1], view.view.m[2][1]};
        temporalFrame.cameraForward = {-view.view.m[0][2], -view.view.m[1][2], -view.view.m[2][2]};
        temporalFrame.worldToView = view.view;
        temporalFrame.projection = cameraProjection;
        temporalFrame.previousViewProjection = prevViewProj;
        RGTexture glow;  // what the resolve takes from thin bright things, for bloom
        if (upscaler && build_.motion) {
            const RGTexture color = build_.color;
            graph_.addPass("Upscale", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(color);
                b.read(frameDepth);
                b.read(frameMotion);
                const RGTexture upscaled = b.create("Upscaled", {outWidth, outHeight, kHdrFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor,
                                                                  rhi::texture_usage::TransferSrc | rhi::texture_usage::TransferDst});
                b.write(upscaled, RGUsage::StorageWrite);
                build_.color = upscaled;
                return [this, upscaler, temporalFrame, color, frameDepth, frameMotion, upscaled](RGContext& c) mutable {
                    temporalFrame.color = {c.image(color), c.view(color)};
                    temporalFrame.depth = {c.image(frameDepth), c.view(frameDepth)};
                    temporalFrame.motion = {c.image(frameMotion), c.view(frameMotion)};
                    temporalFrame.output = {c.image(upscaled), c.view(upscaled)};
                    upscaler->record(*ctx_, c.cmd, temporalFrame);
                };
            });
        } else if (temporal && build_.motion) {
            PostProcess::TemporalInputs t;
            t.graph = &graph_;
            t.target = current_;
            t.frameIndex = frameIndex;
            t.color = build_.color;
            t.depth = build_.depth;
            t.motion = build_.motion;
            t.outputWidth = outWidth;
            t.outputHeight = outHeight;
            t.invViewProj = inverse(projection * view.view);
            t.viewProj = viewProjNoJitter;
            t.prevViewProj = prevViewProj;
            t.jitterX = jitterX * 0.5f;
            t.jitterY = jitterY * 0.5f;
            t.phase = phase;
            t.preExposure = preExposure_;
            t.sharpness = quality_.taaSharpness;
            t.reset = cameraCut;
            if (const RGTexture resolved = post_->recordTemporal(t)) {
                glow = post_->recordTemporalGlow(t, resolved, view.environment, quality_);
                build_.color = resolved;
            }
        }
        // lens effects on the HDR image
        if (effects_) {
            build_.color = effects_->recordDepthOfField(graph_, frameIndex, view.environment, quality_, fxCamera, build_.color, build_.depth, current_, view.deltaTime, cameraCut);
            if (wantMotionBlur && !view.orthographic) {
                const CameraShutter shutter = openShutter(target, view, viewProjNoJitter, prevViewProj, inverse(projection * view.view), cameraCut);
                build_.color = effects_->recordMotionBlur(graph_, frameIndex, view.environment, quality_, shutter, inverse(projection), build_.color, build_.depth, build_.motion);
            }
        }
        if (lensLight) build_.color = lensLight_->recordFlares(lens, build_.color);
        const RGTexture post = featuresAfter ? graph_.createTexture("Camera Color (graded)", {outWidth, outHeight, kHdrFormat}) : build_.output;
        PostProcess::Inputs in;
        in.graph = &graph_;
        in.target = current_;
        in.frameIndex = frameIndex;
        in.hdr = build_.color;
        in.glow = glow;
        in.destination = post;
        in.encodeSRGB = !featuresAfter;
        in.hdrHeadroom = target.hdrPicture ? target.hdr.headroom() : 0.0f;
        in.hdrScale = target.hdr.sceneScale();
        in.env = &view.environment;
        in.quality = &quality_;
        in.preExposure = preExposure_;
        in.deltaTime = view.deltaTime;
        in.time = view.time;
        in.resetExposure = cameraCut;  // a new map, a jump: the exposure of the new picture at once, not adapting to it
        if (view.environment.bloom.dirtTexture && view.environment.bloom.dirtIntensity > 0.0f)
            in.dirtTexture = textureView(view.environment.bloom.dirtTexture);
        if (post_ && post_->record(in)) {
            build_.color = post;
            graph_.setTexture("CameraColor", build_.color);
        }
    }
    runFeatures(InjectionPoint::AfterPostProcessing);
    runFeatures(InjectionPoint::AfterRendering);
    if (build_.color != build_.output && !capture_.active) {
        RGGroup group(graph_, "Output");
        // linear (features after post-processing, or no post-processing at all): encode into the output
        if (post_) {
            post_->recordEncode(graph_, frameIndex, build_.color, build_.output, quality_.antiAliasing, target.hdrPicture ? target.hdr.headroom() : 0.0f,
                                target.hdr.sceneScale());
        } else {
            RenderContext ctx;
            ctx.graph_ = &graph_;
            ctx.renderer_ = this;
            ctx.view_ = &view;
            ctx.width_ = outWidth;
            ctx.height_ = outHeight;
            ctx.frameIndex_ = frameIndex;
            ctx.blit("Final", build_.color, build_.output);
        }
    }

    // frame generation: what it needs of the finished view (the UI is drawn over it later)
    if (generate && build_.motion) {
        const RGTexture depth = build_.depth, motion = build_.motion;
        RGTexture output = build_.output;
        if (target.hdrPicture) {  // the generators compare it with the window's picture: the same encoding
            const HdrState hdr = target.hdr;
            std::string error;
            if (!displayPass_ && !displayPass_.init(*ctx_, shaderDirectory_, &error)) logWarn("frame generation in HDR: {}", error);
            const RGTexture encoded = graph_.createTexture("Frame without UI", {outWidth, outHeight, hdr.format, 1, 1, 1, rhi::VisualizeHint::None,
                                                                                  rhi::texture_usage::TransferSrc});
            graph_.addPass("Encode for the display", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.read(output);
                b.setColor(0, encoded, RGLoad::DontCare);
                return [this, output, hdr, outWidth, outHeight](RGContext& c) {
                    if (displayPass_) displayPass_.draw(c.cmd, c.view(output), hdr.format, outWidth, outHeight, hdr, false);
                };
            });
            output = encoded;
            temporalFrame.hdrOutput = hdr.output;
            temporalFrame.hdrPeak = hdr.peak;
        }
        graph_.addPass("Frame Generation", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(depth);
            b.read(motion);
            b.read(output);
            b.sideEffects();
            return [this, temporalFrame, depth, motion, output](RGContext& c) mutable {
                FrameGeneration& generation = FrameGeneration::instance();
                if (!generation.active() || generation.frames() == 0) return;
                temporalFrame.depth = {c.image(depth), c.view(depth)};
                temporalFrame.motion = {c.image(motion), c.view(motion)};
                temporalFrame.hudless = {c.image(output), c.view(output)};
                generation.active()->prepare(*ctx_, c.cmd, temporalFrame, generation.frames());
            };
        });
    }

    // --- this call's data in the frame ring: frame (camera + one per shadow view), material
    // blocks, lights, clusters, indices, shadow views, instances (camera, then shadow casters)
    for (MaterialHandle m : build_.used) prepareMaterial(materials_[m]);  // may add textures: before writing uniforms
    // Every instance points to the values it is drawn with (SceneInstance::pad[0] = first float4 + 1 in the buffer of frame
    // set binding 25, 0: the block bound for the draw): its material's block, so one draw covers several materials, or a
    // copy with the entity's own values (MaterialValues). The buffer: the materials' blocks, the block bound for draws of
    // several materials (an id below 0: me_graph_main.slang, generated meSelectMaterialOverride), then those copies.
    const size_t frameBytes = alignUp(sizeof(FrameData), alignment_);
    const size_t blockStride = alignUp(kMaxMaterialBytes, alignment_);
    const size_t firstValue = (build_.used.size() + 1) * blockStride / 16;
    valueData_.clear();
    std::vector<float> blockOf(materials_.size(), 0.0f);
    std::vector<std::pair<uint32_t, float>> ownValues;  // items of sorted_ with values of their own: where those are
    {
        for (size_t k = 0; k < build_.used.size(); ++k)
            if (shaders_[materials_[build_.used[k]].shader].meta->state.instancedMaterials)
                blockOf[build_.used[k]] = static_cast<float>(k * blockStride / 16 + 1);
        for (SurfaceJob& job : surfaceJobs_)
            for (DrawItem& item : job.items) item.instance.pad[0] = blockOf[item.material];
        for (uint32_t i = 0; i < sorted_.size() && cache_->values; ++i) {
            const DrawItem& item = sorted_[i];
            if (!item.values) continue;
            const size_t first = firstValue + valueData_.size() / 4;
            if (appendValueBlock(item.material, *item.values, valueData_)) ownValues.push_back({i, static_cast<float>(first + 1)});
        }
        collectLightRecords(firstValue);
    }
    const size_t valueBytes = valueData_.size() * sizeof(float);
    const size_t materialBytes = (build_.used.size() + 1) * blockStride + valueBytes;
    // the light list ends with the materials of the decals (no cluster names them): the decals say which
    const size_t decalMaterials = decals_ ? decals_->materials().size() : 0;
    if (decalMaterials)
        for (GpuLight& g : cl.lights())
            if (g.colorType[3] == kGpuLightDecal) g.colorType[0] += static_cast<float>(cl.lights().size());
    const size_t lightBytes = std::max<size_t>((cl.lights().size() + decalMaterials) * sizeof(GpuLight), sizeof(GpuLight));
    const size_t clusterBytes = clustered && !build_.gpuLights ? cl.clusters().size() * sizeof(uint32_t) : 16;
    const size_t indexBytes = std::max<size_t>(cl.indices().size() * sizeof(uint32_t), 16);
    const size_t shadowViewBytes = std::max<size_t>(planner.views().size(), 1) * sizeof(ShadowViewGpu);
    size_t surfaceViews = 0, surfaceItems = 0;
    for (const SurfaceJob& job : surfaceJobs_) {
        surfaceViews += job.views.size();
        surfaceItems += job.items.size();
    }
    const size_t instanceBytes = (sorted_.size() + shadowCasters_.size() + surfaceItems) * sizeof(SceneInstance);
    const size_t oCasterFrames = frameBytes;
    const size_t oSurfaceFrames = oCasterFrames + shadowDraws_.size() * frameBytes;
    const size_t oMaterials = oSurfaceFrames + surfaceViews * frameBytes;
    const size_t oLights = alignUp(oMaterials + materialBytes, alignment_);
    const size_t oClusters = alignUp(oLights + lightBytes, alignment_);
    const size_t oIndices = alignUp(oClusters + clusterBytes, alignment_);
    const size_t oShadowViews = alignUp(oIndices + indexBytes, alignment_);
    const size_t oInstances = alignUp(oShadowViews + shadowViewBytes, alignment_);
    const size_t oPalettes = alignUp(oInstances + std::max<size_t>(instanceBytes, sizeof(SceneInstance)), alignment_);
    const size_t oDeformed = alignUp(oPalettes + std::max<size_t>(skinPaletteBytes_, 16), alignment_);
    const size_t oPrevInstances = alignUp(oDeformed + deformBytes_, alignment_);
    const size_t prevInstanceBytes = std::max<size_t>(prevInstances.size(), 1) * sizeof(SceneInstance);
    const size_t oMotionArgs = alignUp(oPrevInstances + prevInstanceBytes, alignment_), motionArgsBytes = sizeof(MotionDraw::args);
    const size_t oDriven = alignUp(oMotionArgs + motionDraws_.size() * (motionArgsBytes + sizeof(uint32_t)), alignment_);  // inputs of the GPU-driven passes
    const size_t drivenBytes = gpuDrivenUploadBytes();
    size_t base = 0;
    uint8_t* data = reserve(frameIndex, oDriven + drivenBytes, base);
    rhi::ResourceSet frameSet = data ? allocateFrameSet(frameIndex) : rhi::ResourceSet{};
    const bool casters = !shadowDraws_.empty() || !surfaceJobs_.empty();
    rhi::ResourceSet casterSet = frameSet && casters ? allocateFrameSet(frameIndex) : rhi::ResourceSet{};
    if (!data || !frameSet || (casters && !casterSet)) {
        lean_.endView();
        return;
    }
    ExtensionLights extensionLights;  // lights the extensions' effects emit (bindings 18, 19)
    for (const ExtensionSlot& s : extensions_)
        if (s.extension->lights(extensionLights)) break;
    ExtensionLightmaps lightmaps;  // bindings 36, 37
    for (const ExtensionSlot& s : extensions_)
        if (s.extension->lightmaps(lightmaps)) break;
    {
        FrameData fd{};
        const Mat4 viewProj = projection * view.view;  // jittered with temporal anti-aliasing
        frameViewProj_ = viewProj;  // the grid rasterizes its plane exactly like the meshes (same jitter)
        writeCamera(fd, view, projection, width_, height_);
        copyMatrix(prevViewProj, fd.prevViewProj);
        copyMatrix(viewProjNoJitter, fd.viewProjNoJitter);
        fd.jitter[0] = jitterX;
        fd.jitter[1] = jitterY;
        const SceneLighting& l = view.lighting;
        const Vec3 sun = normalize(l.sunDirection);
        fd.sunDir[0] = sun.x;
        fd.sunDir[1] = sun.y;
        fd.sunDir[2] = sun.z;
        const float toShader = preExposure_ / kPi;  // lux -> what shaders multiply by
        fd.sunDir[3] = l.sunIntensity * toShader;
        for (int i = 0; i < 3; ++i) {
            fd.sunColor[i] = l.sunColor[i];
            fd.ambientSky[i] = l.ambientSky[i] * l.ambientIntensity * toShader;
            fd.ambientEquator[i] = l.ambientEquator[i] * l.ambientIntensity * toShader;
            fd.ambientGround[i] = l.ambientGround[i] * l.ambientIntensity * toShader;
        }
        fd.sunColor[3] = static_cast<float>(l.sunCastShadows ? std::clamp(l.sunMaskChannel, -1, 3) + 1 : 0);
        fd.exposure[0] = preExposure_;
        fd.exposure[1] = 1.0f / std::max(preExposure_, 1e-30f);
        fd.exposure[2] = -std::log2(std::max(preExposure_, 1e-30f) * 1.2f);
        const EnvironmentSettings& env = view.environment;
        if (fogRecorded) std::memcpy(fd.fog, fog_->frameData(), sizeof(fd.fog));
        if (cloudsRecorded || (capture_.active && capture_.clouds)) std::memcpy(fd.clouds, clouds_->frameData(), sizeof(fd.clouds));
        {
            const WindSettings& wind = env.wind;
            constexpr double kTurn = 6.283185307179586;
            const float angle = wind.direction * static_cast<float>(kTurn / 360.0), speed = std::max(wind.speed, 0.0f) / 3.6f;
            const double size = std::max(static_cast<double>(wind.gustSize), 1.0);
            fd.wind[0] = std::cos(angle);
            fd.wind[1] = std::sin(angle);
            fd.wind[2] = speed;
            fd.wind[3] = std::clamp(wind.gusts, 0.0f, 1.0f);
            fd.wind2[0] = static_cast<float>(kTurn / size);
            fd.wind2[1] = static_cast<float>(std::fmod(static_cast<double>(view.time) * speed / size * kTurn, kTurn));
        }
        std::memcpy(fd.probes, probes_->frameData(), sizeof(fd.probes));
        if (probes_->screen().texture()) fd.probes[14] = 1.0f;
        if (effects_ && effects_->occlusionTexture()) {
            fd.ao[0] = 1.0f;
            fd.ao[1] = std::clamp(env.ambientOcclusion.directLightingStrength, 0.0f, 1.0f);
        }
        if (build_.surfaceLightsDrawn) fd.ao[2] = 1.0f;
        if (l.sunBaked()) fd.ao[3] = build_.traced.light ? 0.25f : 1.0f;
        if (extensionLights.binned && extensionLights.binStride > 1) {
            fd.extensionLights[0] = 1.0f;
            fd.extensionLights[1] = static_cast<float>(extensionLights.binStride - 1);
        }
        if (build_.keepSmoothness) fd.extensionLights[2] = 1.0f;
        fd.relief[0] = static_cast<float>(quality_.reliefSteps);
        fd.relief[1] = quality_.reliefSilhouettes ? 1.0f : 0.0f;
        fd.relief[2] = quality_.reliefShadows ? 1.0f : 0.0f;
        if (effects_ && effects_->contactShadowTexture()) fd.screenShadows[0] = effects_->shadowsTraced() ? 2.0f : 1.0f;
        if (ssgi_ && ssgi_->lightTexture()) {
            std::memcpy(fd.ssgi, ssgi_->frameData(), sizeof(fd.ssgi));
            std::memcpy(fd.lightMemory, ssgi_->memoryData(), sizeof(fd.lightMemory));
            // its visibility instead of GTAO's (light found with rays: that is the share of the sky, not what is close: GTAO's or none)
            if (!build_.traced.light) fd.ao[1] = std::clamp(env.ambientOcclusion.directLightingStrength, 0.0f, 1.0f);
        }
        if (effects_ && effects_->reflectionsTexture()) {
            fd.ssr[0] = 1.0f;
            fd.ssr[1] = reflectionsMinSmoothness(env, build_.traced);
            fd.ssr[2] = effects_->reflectionsExposureRatio(current_);
            fd.ssr[3] = static_cast<float>(effects_->colorHistoryMips(current_) - 1);
        }
        // the sky: ambient light and reflections from its cubemap, the air (physically based sky)
        const TargetHandle surroundings = capture_.active && !capture_.ownSky ? capture_.view : current_;
        const Sky::Bindings skyBindings = sky_ ? sky_->bindings(surroundings) : Sky::Bindings{};
        if (skyRecorded || (capture_.active && skyBindings.skyLighting)) {
            if (skyBindings.skyLighting && env.sky.ambientFromSky) {
                const float fromCube = preExposure_ / Sky::kCubeScale;
                fd.sky[0] = 1.0f;
                fd.sky[1] = fromCube * std::max(env.sky.reflectionIntensity, 0.0f);
                fd.sky[2] = static_cast<float>(Sky::kReflectionMips - 1);
                fd.sky[3] = fromCube * std::max(env.sky.ambientIntensity, 0.0f);
                litSky_.target = current_;
                litSky_.scale = std::max(env.sky.ambientIntensity, 0.0f) / Sky::kCubeScale;
                litSky_.sun = {1, 1, 1};
            }
            if (skyBindings.aerialPerspective && !capture_.active) {
                fd.atmosphere[0] = static_cast<float>(Sky::kAerialSize);
                fd.atmosphere[1] = Sky::kAerialDistance;
                fd.atmosphere[2] = l.sunIntensity * std::exp2(env.sky.exposure) * preExposure_;
                fd.atmosphere[3] = std::max(env.physicalSky.aerialPerspective, 0.0f);
            }
            // the sun's light after crossing the atmosphere (redder and dimmer low in the sky)
            if (env.sky.type == static_cast<int32_t>(SkyType::Physical)) {
                float t[3];
                Sky::sunTransmittance(env.physicalSky, view.cameraPosition.y, sun, env.physicalSky.sunDiskSize, t);
                for (int i = 0; i < 3; ++i) fd.sunColor[i] *= t[i];
                litSky_.sun = {t[0], t[1], t[2]};
            }
        }
        if (reflections_) reflections_->frameData(preExposure_, fd.reflectionProbes);
        if (decalMaterials) fd.reflectionProbes[3] = 1.0f;
        if (decals_) {
            fd.lightPatterns[0] = static_cast<float>(decals_->resolution());
            fd.lightPatterns[1] = static_cast<float>(decals_->mips() - 1);
            // (a light profile needs a place it shines from: the sun has none)
            if (const Decals::Pattern p = decals_->pattern(l.sunCookie); p.layer >= 0 && !p.profile) {
                // (the pattern repeats: its copy next to the camera, so that floats are exact also far from the sun's entity)
                double middle[3] = {l.sunPosition.exactX(), l.sunPosition.exactY(), l.sunPosition.exactZ()};
                const double size = std::max(l.sunCookieSize, 0.001f);
                for (const Vec3& axis : {l.sunRight, l.sunUp}) {
                    const double a[3] = {axis.x, axis.y, axis.z}, along = middle[0] * a[0] + middle[1] * a[1] + middle[2] * a[2];
                    for (int i = 0; i < 3; ++i) middle[i] -= a[i] * std::round(along / size) * size;
                }
                const Vec3 rows[3] = {l.sunRight, l.sunUp, Vec3{static_cast<float>(middle[0]), static_cast<float>(middle[1]), static_cast<float>(middle[2])}};
                for (int i = 0; i < 3; ++i) fd.sunPattern[i][0] = rows[i].x, fd.sunPattern[i][1] = rows[i].y, fd.sunPattern[i][2] = rows[i].z;
                fd.sunPattern[0][3] = static_cast<float>(p.layer + 1);
                fd.sunPattern[1][3] = 1.0f / std::max(l.sunCookieSize, 0.001f);
            }
        }
        fd.clusterGrid[0] = static_cast<float>(ClusteredLights::kX);
        fd.clusterGrid[1] = static_cast<float>(ClusteredLights::kY);
        fd.clusterGrid[2] = static_cast<float>(ClusteredLights::kZ);
        fd.clusterGrid[3] = static_cast<float>(cl.globalCount());
        fd.clusterDepth[0] = cl.depthScale();
        fd.clusterDepth[1] = cl.depthBias();
        fd.clusterDepth[2] = static_cast<float>(cl.lights().size());
        // shadows
        const ShadowSettings& ss = shadowSettings_;
        const std::vector<ShadowCascade>& cascades = planner.cascades();
        const uint32_t kernel = ss.pcfKernel;
        fd.shadowMain[0] = static_cast<float>(cascades.size());
        fd.shadowMain[1] = std::clamp(l.sunShadowStrength, 0.0f, 1.0f);
        fd.shadowMain[2] = ss.filter == ShadowFilter::PCSS ? 1.0f + (temporal ? static_cast<float>(target.frame % 64) : 0.0f) : 0.0f;
        fd.shadowMain[3] = static_cast<float>(kernel);
        const float shadowEnd = cascades.empty() ? 0.0f : cascades.back().splitFar;
        fd.shadowFade[0] = shadowEnd;
        fd.shadowFade[1] = 1.0f / std::max(shadowEnd * ss.fadeRange, 1e-3f);
        fd.shadowFade[2] = std::tan(ss.sunAngle * 0.5f * 3.14159265f / 180.0f);
        fd.shadowFade[3] = static_cast<float>(std::max(shadowMaps_.cascadeResolution, 1u));
        fd.shadowAtlas[0] = ss.normalBias;
        fd.shadowAtlas[1] = static_cast<float>(std::max(shadowMaps_.atlasSize, 1u));
        fd.shadowAtlas[2] = 1.0f / fd.shadowAtlas[1];
        fd.shadowAtlas[3] = static_cast<float>(kernel);
        for (size_t i = 0; i < cascades.size() && i < ShadowPlanner::kMaxCascades; ++i) {
            fd.cascadeSplits[i] = cascades[i].splitFar;
            fd.cascadeTexel[i] = cascades[i].texelWorld;
            fd.cascadeDepth[i] = cascades[i].depthRange;
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) fd.cascades[i * 4 + static_cast<size_t>(c)][r] = cascades[i].viewProj.m[c][r];
        }
        std::memcpy(data, &fd, sizeof(fd));

        // the frame data of each shadow view: the light is the camera
        for (size_t d = 0; d < shadowDraws_.size(); ++d) {
            ShadowDraw& draw = shadowDraws_[d];
            FrameData cf = fd;
            Mat4 v, p;
            Vec3 lightEye, dir;
            float mode, texel;
            if (draw.layer >= 0) {
                const ShadowCascade& c = cascades[static_cast<size_t>(draw.layer)];
                v = c.view;
                p = c.projection;
                lightEye = c.eye;
                dir = c.direction;
                mode = 1.0f;
                texel = c.texelWorld;
                cf.cameraPos[3] = 1.0f;
            } else {
                const ShadowView& sv = planner.views()[draw.view];
                v = sv.view;
                p = sv.projection;
                lightEye = sv.position;
                const Mat4 inv = inverse(sv.view);
                dir = normalize(Vec3{-inv.m[2][0], -inv.m[2][1], -inv.m[2][2]});
                mode = 2.0f;
                texel = sv.texelPerMeter;
                cf.cameraPos[3] = 0.0f;
            }
            const Mat4 vp = p * v;
            copyMatrix(v, cf.view);
            copyMatrix(p, cf.proj);
            copyMatrix(vp, cf.viewProj);
            copyMatrix(inverse(v), cf.invView);
            copyMatrix(inverse(p), cf.invProj);
            copyMatrix(inverse(vp), cf.invViewProj);
            cf.cameraPos[0] = lightEye.x;
            cf.cameraPos[1] = lightEye.y;
            cf.cameraPos[2] = lightEye.z;
            cf.cameraDir[0] = dir.x;
            cf.cameraDir[1] = dir.y;
            cf.cameraDir[2] = dir.z;
            cf.shadowCaster[0] = mode;
            cf.shadowCaster[1] = ss.depthBias;
            cf.shadowCaster[3] = texel;
            cf.shadowMain[0] = 0.0f;  // nothing samples shadow maps while they are being drawn
            const size_t offset = oCasterFrames + d * frameBytes;
            std::memcpy(data + offset, &cf, sizeof(cf));
            draw.frameOffset = base + offset;
        }
        // of each view of a surface picture: a camera of its own, no wind
        size_t surfaceOffset = oSurfaceFrames;
        for (SurfaceJob& job : surfaceJobs_)
            for (const SurfacePicture::View& s : job.views) {
                FrameData cf = fd;
                const Mat4 p = reversedDepth(s.projection, s.nearPlane, s.farPlane), vp = p * s.view, inv = inverse(s.view);
                copyMatrix(s.view, cf.view);
                copyMatrix(p, cf.proj);
                copyMatrix(vp, cf.viewProj);
                copyMatrix(inv, cf.invView);
                copyMatrix(inverse(p), cf.invProj);
                copyMatrix(inverse(vp), cf.invViewProj);
                const Vec3 dir = normalize(Vec3{-inv.m[2][0], -inv.m[2][1], -inv.m[2][2]});
                const float eye[4] = {inv.m[3][0], inv.m[3][1], inv.m[3][2], s.projection.m[3][3] != 0.0f ? 1.0f : 0.0f};
                std::memcpy(cf.cameraPos, eye, sizeof(eye));
                cf.cameraDir[0] = dir.x;
                cf.cameraDir[1] = dir.y;
                cf.cameraDir[2] = dir.z;
                cf.wind[2] = 0.0f;
                cf.shadowMain[0] = 0.0f;
                std::memcpy(data + surfaceOffset, &cf, sizeof(cf));
                job.frameOffsets.push_back(base + surfaceOffset);
                surfaceOffset += frameBytes;
            }

        size_t offset = oMaterials;
        for (MaterialHandle m : build_.used) {
            const std::vector<uint8_t>& block = materials_[m].block;
            std::memset(data + offset, 0, kMaxMaterialBytes);
            std::memcpy(data + offset, block.data(), std::min<size_t>(block.size(), kMaxMaterialBytes));
            materialOffsets_[m] = base + offset;
            offset += blockStride;
        }
        std::fill_n(reinterpret_cast<float*>(data + offset), kMaxMaterialBytes / sizeof(float), -1.0f);
        build_.sharedMaterialOffset = base + offset;
        if (valueBytes) std::memcpy(data + oMaterials + firstValue * 16, valueData_.data(), valueBytes);
        std::memset(data + oLights, 0, lightBytes);
        if (!cl.lights().empty()) std::memcpy(data + oLights, cl.lights().data(), cl.lights().size() * sizeof(GpuLight));
        if (decalMaterials) std::memcpy(data + oLights + cl.lights().size() * sizeof(GpuLight), decals_->materials().data(), decalMaterials * sizeof(GpuLight));
        std::memset(data + oClusters, 0, clusterBytes);
        // (the clusters' lights assigned on the GPU: no CPU lists, and in a renderer's first frame not even memory for them)
        if (clustered && !cl.clusters().empty()) std::memcpy(data + oClusters, cl.clusters().data(), clusterBytes);
        std::memset(data + oIndices, 0, indexBytes);
        if (!cl.indices().empty()) std::memcpy(data + oIndices, cl.indices().data(), cl.indices().size() * sizeof(uint32_t));
        std::memset(data + oShadowViews, 0, shadowViewBytes);
        const float atlas = static_cast<float>(std::max(shadowMaps_.atlasSize, 1u));
        for (size_t i = 0; i < planner.views().size(); ++i) {
            const ShadowView& sv = planner.views()[i];
            ShadowViewGpu g{};
            copyMatrix(sv.viewProj, g.viewProj);
            g.rect[0] = static_cast<float>(sv.x) / atlas;
            g.rect[1] = static_cast<float>(sv.y) / atlas;
            g.rect[2] = g.rect[3] = static_cast<float>(sv.size) / atlas;
            g.params[0] = sv.texelPerMeter;
            g.params[1] = sv.render ? 1.0f : 0.0f;  // redrawn this frame (debug view "updates")
            std::memcpy(data + oShadowViews + i * sizeof(ShadowViewGpu), &g, sizeof(g));
        }
        auto own = ownValues.begin();
        for (uint32_t i = 0; i < sorted_.size(); ++i) {
            DrawItem& item = sorted_[i];
            const bool hasOwn = own != ownValues.end() && own->first == i;
            item.instance.pad[0] = hasOwn ? (own++)->second : blockOf[item.material];
            std::memcpy(data + oInstances + i * sizeof(SceneInstance), &item.instance, sizeof(SceneInstance));
        }
        for (size_t i = 0; i < shadowCasters_.size(); ++i)
            std::memcpy(data + oInstances + (sorted_.size() + i) * sizeof(SceneInstance), &sorted_[shadowCasters_[i]].instance,
                        sizeof(SceneInstance));
        size_t surfaceInstance = oInstances + (sorted_.size() + shadowCasters_.size()) * sizeof(SceneInstance);
        for (SurfaceJob& job : surfaceJobs_) {
            job.instanceOffset = base + surfaceInstance;
            for (const DrawItem& item : job.items) {
                std::memcpy(data + surfaceInstance, &item.instance, sizeof(SceneInstance));
                surfaceInstance += sizeof(SceneInstance);
            }
        }
        for (const SkinJob& job : skinJobs_) {
            const DrawItem& item = sorted_[job.item];
            if (job.bones) std::memcpy(data + oPalettes + size_t{job.paletteRow} * 16, item.bones, size_t{item.boneCount} * 12 * sizeof(float));
            for (uint32_t s = 0; s < job.shapeRows; ++s) {
                const ActiveBlendShape none, &shape = s < item.shapeCount ? item.shapes[s] : none;
                const float row[4] = {static_cast<float>(shape.shape), shape.weight, 0.0f, 0.0f};
                std::memcpy(data + oPalettes + size_t{job.shapeRow + s} * 16, row, sizeof(row));
            }
        }
        for (const DeformJob& job : deformJobs_) std::memcpy(data + oDeformed + job.uploadByte, sorted_[job.item].vertices, job.bytes);
        build_.deformOffset = base + oDeformed;
        if (!deformJobs_.empty()) build_.skinnedBuffer = ring.skinned.buffer;
        if (!prevInstances.empty()) std::memcpy(data + oPrevInstances, prevInstances.data(), prevInstances.size() * sizeof(SceneInstance));
        for (size_t i = 0; i < motionDraws_.size(); ++i) {
            std::memcpy(data + oMotionArgs + i * motionArgsBytes, motionDraws_[i].args, motionArgsBytes);
            std::memcpy(data + oMotionArgs + motionDraws_.size() * motionArgsBytes + i * sizeof(uint32_t), &motionDraws_[i].run, sizeof(uint32_t));
        }
        build_.ringBuffer = ring.buffer.buffer;
        build_.instanceOffset = base + oInstances;
        if ((build_.gpuLights || build_.gpuCulling || !extensionCulls_.empty()) && !writeGpuDriven(frameIndex, data + oDriven, base + oDriven)) {
            // (no sets left: very unlikely) the lights stay unassigned and nothing is culled: drawn as on the CPU path
            if (build_.gpuLights) {  // the camera then sees only the global lights (the clusters were never filled)
                logWarn("light clusters: no resource set for the GPU pass this frame");
                reinterpret_cast<FrameData*>(data)->clusterDepth[2] = static_cast<float>(cl.globalCount());
            }
            build_.lightSet = {};
            build_.gpuCulling = build_.occlusion = false;
            for (ShadowDraw& d : shadowDraws_) d.cullView = d.lateView = -1;
            shadowPlanner_->clearCache();  // (the shadows drawn now have no casters)
        }
        ctx_->flush(ring.buffer.buffer, base, oDriven + drivenBytes);

        // Two frame sets: the camera's samples the shadow maps, the shadow pass's binds the 1x1
        // placeholders instead (a map is never bound for sampling while it is a render target).
        const rhi::Buffer buffer = ring.buffer.buffer;
        auto writeSet = [&](rhi::ResourceSet set, bool realShadowMaps) {
            using rhi::ResourceType;
            const TargetHandle surroundings = capture_.active && !capture_.ownSky ? capture_.view : current_;
            const Sky::Bindings sb = sky_->bindings(surroundings);
            const rhi::ResourceWrite writes[34] = {
                rhi::bufferWrite(0, ResourceType::UniformBufferDynamic, buffer, 0, sizeof(FrameData)),  // + dynamic offset: camera or shadow view
                rhi::bufferWrite(1, ResourceType::UniformBufferDynamic, buffer, 0, kMaxMaterialBytes),  // + dynamic offset per material
                rhi::bufferWrite(2, ResourceType::StorageBuffer, buffer, base + oLights, lightBytes),
                build_.gpuLights ? rhi::bufferWrite(3, ResourceType::StorageBuffer, build_.drivenBuffer, build_.clusterOffset, size_t{ClusteredLights::kClusters} * 8)
                                 : rhi::bufferWrite(3, ResourceType::StorageBuffer, buffer, base + oClusters, clusterBytes),
                build_.gpuLights ? rhi::bufferWrite(4, ResourceType::StorageBuffer, build_.drivenBuffer, build_.indexOffset,
                                                    size_t{ClusteredLights::kClusters} * build_.lightsPerCluster * 4)
                                 : rhi::bufferWrite(4, ResourceType::StorageBuffer, buffer, base + oIndices, indexBytes),
                rhi::bufferWrite(5, ResourceType::StorageBuffer, buffer, base + oShadowViews, shadowViewBytes),
                rhi::textureWrite(6, ResourceType::SampledTexture, realShadowMaps ? shadowMaps_.cascades.view : shadowMaps_.dummyArray.view),
                rhi::textureWrite(7, ResourceType::SampledTexture, realShadowMaps ? shadowMaps_.atlas.view : shadowMaps_.dummy.view),
                rhi::textureWrite(10, ResourceType::SampledTexture, sb.cube),
                rhi::textureWrite(11, ResourceType::SampledTexture, sb.aerial),
                rhi::bufferWrite(12, ResourceType::StorageBuffer, sb.harmonics),
                rhi::textureWrite(14, ResourceType::SampledTexture, fog_->volumeView(current_)),
                rhi::textureWrite(15, ResourceType::SampledTexture, clouds_->shadowView(surroundings)),
                rhi::textureWrite(16, ResourceType::SampledTexture, effects_->occlusionView(current_)),
                rhi::textureWrite(17, ResourceType::SampledTexture, effects_->reflectionsView(current_)),
                rhi::textureWrite(20, ResourceType::SampledTexture, effects_->contactShadowView(current_)),
                rhi::textureWrite(21, ResourceType::SampledTexture, probes_->screen().texture() ? probes_->screen().view(current_) : ssgi_->lightView(current_)),
                rhi::textureWrite(22, ResourceType::SampledTexture, ssgi_->chromaView(current_)),
                rhi::textureWrite(23, ResourceType::SampledTexture, ssgi_->normalView(current_)),
                rhi::textureWrite(41, ResourceType::SampledTexture, ssgi_->ledgeView(current_)),
                rhi::textureWrite(24, ResourceType::SampledTexture, effects_->reflectionHistoryView(current_)),
                rhi::textureWrite(38, ResourceType::SampledTexture, ssgi_->volumeView(current_)),
                rhi::textureWrite(39, ResourceType::SampledTexture, ssgi_->memoryView(current_)),
                rhi::textureWrite(40, ResourceType::SampledTexture, ssgi_->memoryDistancesView(current_)),
                rhi::bufferWrite(25, ResourceType::StorageBuffer, buffer, base + oMaterials, materialBytes),  // the materials' and the entities' values
                rhi::textureWrite(26, ResourceType::SampledTexture, probes_->table()),
                rhi::textureWrite(27, ResourceType::SampledTexture, probes_->light()),
                rhi::textureWrite(28, ResourceType::SampledTexture, probes_->visibility()),
                rhi::textureWrite(29, ResourceType::SampledTexture, reflections_->cubes()),
                rhi::textureWrite(36, ResourceType::SampledTexture, lightmaps.light ? lightmaps.light : sky_->noArray()),
                rhi::textureWrite(37, ResourceType::SampledTexture, lightmaps.data ? lightmaps.data : sky_->noArray()),
                rhi::textureWrite(30, ResourceType::SampledTexture, decals_->maps()),
                // lights of extensions (placeholders without them: the shaders do not read them then)
                extensionLights.lights ? rhi::bufferWrite(18, ResourceType::StorageBuffer, extensionLights.lights)
                                       : rhi::bufferWrite(18, ResourceType::StorageBuffer, buffer, base + oLights, lightBytes),
                extensionLights.bins ? rhi::bufferWrite(19, ResourceType::StorageBuffer, extensionLights.bins)
                                     : rhi::bufferWrite(19, ResourceType::StorageBuffer, buffer, base + oIndices, indexBytes),
            };
            ctx_->updateSet(set, writes);
        };
        writeSet(frameSet, shadowMapsBound);
        if (casterSet) writeSet(casterSet, false);

        // the skinning pass's set 0: this frame's palettes and the output vertices
        if (!skinJobs_.empty()) {
            const rhi::ResourceWrite writes[2] = {
                rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, buffer, base + oPalettes, std::max<size_t>(skinPaletteBytes_, 16)),
                rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, ring.skinned.buffer, skinOutOffset_, skinOutBytes_),
            };
            ctx_->updateSet(skinSet_, writes);
            build_.skinFrameSet = skinSet_;
            build_.skinnedBuffer = ring.skinned.buffer;
        }
    }
    build_.behindSet = behindSet(frameIndex, {});  // glass before (or without) a copy of the scene behind it
    build_.frameSet = frameSet;
    build_.casterSet = casterSet;
    build_.frameOffset = base;  // dynamic offset of the camera's frame data
    build_.ringBuffer = ring.buffer.buffer;
    build_.instanceOffset = base + oInstances;
    prevInstanceOffset_ = base + oPrevInstances;
    motionArgsOffset_ = base + oMotionArgs;
    build_.casterInstanceOffset = base + oInstances + sorted_.size() * sizeof(SceneInstance);

    // --- run it
    graph_.compile();
    graph_.execute(cmd);
    lean_.endView();
    if (((probes_ && probes_->followsDay()) || dayWanted_) && !capture_.active) keepSkyLight(cmd, frameIndex);
    target.depthState = graph_.finalState(build_.depth);  // where the last pass left it (depthImage())
    stats_.terrains = stats_.terrainPatches = stats_.terrainsLoading = 0;
    stats_.terrainBytes = 0;
    for (const ExtensionSlot& s : extensions_)
        if (s.active) s.extension->addStats(stats_);
    target.prevViewProj = viewProjNoJitter;
    target.prevCamera = view.cameraPosition;
    target.prevTime = view.time;
    target.hasPrev = true;
    target.prevAA = quality_.antiAliasing;
    for (const RGPassInfo& p : graph_.passInfo())
        if (p.name == "Shadows") stats_.shadowGpuMs = p.gpuMs;
    if (timed) {
        cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, q + 1);
        cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, q + 2);
        timestampsWritten_[frameIndex] = true;
    }
}

void SceneRenderer::shutdown() {
    async_.reset();  // the worker stops (after the file it is reading)
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    ctx_->waitIdle();
    destroyFeatures();
    destroySurfaceLights();
    shutdownLightingPath();
    shutdownExtensions();  // first: they destroy shaders and materials of their own (effects)
    extensionsVersion_ = 0;  // a renderer that is set up again makes them again
    for (rhi::Pipeline* pipelines : {motionPipeline_, shapeMotionPipeline_})
        for (int resolved = 0; resolved < 2; ++resolved)
            if (pipelines[resolved]) device.destroyPipeline(std::exchange(pipelines[resolved], {}));
    if (fog_) {
        fog_->shutdown();
        fog_.reset();
    }
    if (probes_) {
        probes_->shutdown();
        probes_.reset();
        for (SkyCopy& c : skyCopies_) {
            if (c.buffer) ctx_->destroyBuffer(c.buffer);
            c = {};
        }
        skyKnown_ = false;
    }
    if (clouds_) {
        clouds_->shutdown();
        clouds_.reset();
    }
    if (lensLight_) {
        lensLight_->shutdown();
        lensLight_.reset();
    }
    if (ssgi_) {
        ssgi_->shutdown();
        ssgi_.reset();
    }
    if (effects_) {
        effects_->shutdown();
        effects_.reset();
    }
    if (decals_) {
        decals_->shutdown();
        decals_.reset();
    }
    if (reflections_) {
        destroyProbeShadows();
        reflections_->shutdown();
        reflections_.reset();
    }
    probeTarget_ = 0;
    if (sky_) {
        sky_->shutdown();
        sky_.reset();
    }
    if (post_) {
        post_->shutdown();
        post_.reset();
    }
    graph_.shutdown();
    displayPass_.shutdown();
    for (Target& t : targets_) {
        dropUpscaler(t);
        destroyImageLater(t.color);
        destroyImageLater(t.depth);
        destroyHiddenCounts(t);
    }
    targets_.assign(1, Target{.used = true});
    current_ = 0;
    for (FrameRing& r : rings_) {
        destroyBufferLater(r.buffer);
        for (rhi::ResourceSetPool pool : r.pools) device.destroySetPool(pool);
        for (rhi::ResourceSetPool pool : r.inputPools) device.destroySetPool(pool);
        destroyBufferLater(r.skinned);
        for (rhi::ResourceSetPool pool : r.skinPools) device.destroySetPool(pool);
    }
    destroyGpuDriven();
    for (GpuMesh& m : meshes_) releaseMeshBuffers(m);
    if (arena_) arena_->shutdown();
    arena_.reset();
    if (skinPipeline_) device.destroyPipeline(skinPipeline_);
    if (skinShapesPipeline_) device.destroyPipeline(skinShapesPipeline_);
    if (skinLayout_) device.destroyPipelineLayout(skinLayout_);
    if (skinMeshPools_) {
        for (rhi::ResourceSetPool pool : *skinMeshPools_) device.destroySetPool(pool);
        skinMeshPools_->clear();
    }
    skinMeshPools_.reset();
    if (skinFrameLayout_) device.destroySetLayout(skinFrameLayout_);
    if (skinMeshLayout_) device.destroySetLayout(skinMeshLayout_);
    skinPipeline_ = skinShapesPipeline_ = {};
    skinLayout_ = {};
    skinFrameLayout_ = skinMeshLayout_ = {};
    textureTable_.reset();
    textureSets_.clear();
    streamer_.reset();
    for (GpuTexture& t : textures_) destroyTexture(t);
    for (GpuShader& s : shaders_) {
        if (s.pipeline) device.destroyPipeline(s.pipeline);
        if (s.shadowPipeline) device.destroyPipeline(s.shadowPipeline);
        for (rhi::Pipeline p : s.prepassPipeline)
            if (p) device.destroyPipeline(p);
        for (rhi::Pipeline p : s.depthPipeline)
            if (p) device.destroyPipeline(p);
        for (rhi::Pipeline p : s.lightPipeline)
            if (p) device.destroyPipeline(p);
        for (rhi::Pipeline p : s.gbufferPipeline)
            if (p) device.destroyPipeline(p);
        for (const PipelineVariant& v : s.variants)
            if (v.pipeline) device.destroyPipeline(v.pipeline);
        s.lean.destroy(device);
    }
    destroyShadowMaps();
    destroyImageLater(shadowMaps_.dummyArray);
    destroyImageLater(shadowMaps_.dummy);
    shadowMaps_ = ShadowMaps{};
    meshes_.clear();
    meshUsed_.clear();
    freeMeshes_.clear();
    meshBytes_ = 0;
    meshCount_ = 0;
    byAsset_.clear();
    managedLoads_.reset();
    textures_.clear();
    texturesByAsset_.clear();
    shaders_.clear();
    shadersByAsset_.clear();
    materials_.clear();
    materialsByAsset_.clear();
    textured_.clear();
    if (gridPipeline_) device.destroyPipeline(gridPipeline_);
    for (auto& [bias, set] : samplerSets_)
        for (rhi::Sampler s : set) device.destroySampler(s);
    samplerSets_.clear();
    for (auto& row : samplers_) std::fill(std::begin(row), std::end(row), rhi::Sampler{});
    mipBias_ = 0.0f;
    if (texturePools_) {
        for (const rhi::ResourceSetPool pool : *texturePools_) device.destroySetPool(pool);  // frees every set
        texturePools_->clear();  // pending deferred frees: nothing left to free
    }
    texturePools_.reset();
    if (frameSetLayout_) device.destroySetLayout(frameSetLayout_);
    if (textureSetLayout_) device.destroySetLayout(textureSetLayout_);
    if (inputSetLayout_) device.destroySetLayout(inputSetLayout_);
    if (textureTableLayout_) device.destroySetLayout(textureTableLayout_);
    textureTableLayout_ = {};
    inputSetLayout_ = {};
    if (layout_) device.destroyPipelineLayout(layout_);
    if (shadowCompareSampler_) device.destroySampler(shadowCompareSampler_);
    if (shadowPointSampler_) device.destroySampler(shadowPointSampler_);
    if (skySampler_) device.destroySampler(skySampler_);
    if (decalSampler_) device.destroySampler(decalSampler_);
    shadowCompareSampler_ = shadowPointSampler_ = skySampler_ = decalSampler_ = {};
    if (timestamps_) device.destroyQueryPool(timestamps_);
    timestamps_ = {};
    gridPipeline_ = {};
    frameSetLayout_ = textureSetLayout_ = {};
    layout_ = {};
    for (FrameRing& r : rings_) r = FrameRing{};
    uiPass_.reset();
    uiPassFailed_ = false;
    uiQueue_.clear();
    ctx_ = nullptr;
}

// The three colors of a gradient that lights surfaces as the sky's harmonics do (9 x rgba).
void SceneRenderer::skyColors(const float (&h)[9][4], float scale, SkyLight& out) {
    // what surfaces facing up, down and to the sides receive (meSkyIrradiance of me_lighting.slang)
    const auto band = [&](int i) { return Vec3{h[i][0], h[i][1], h[i][2]} * scale; };
    const Vec3 even = band(0) * 0.282095f, upwards = band(1) * 0.488603f, z2 = band(6) * 0.315392f, xy = band(8) * 0.546274f;
    const Vec3 up = even + upwards - z2 - xy, down = even - upwards - z2 - xy, side = even + z2 * 0.5f + xy * 0.5f;  // (sides: the average all around)
    // the three colors that give the same: with light h + (up - h) y from a height y, up receives h / 3 + up 2 / 3, a side
    // 0.576 h + 0.212 (up + down)
    const auto color = [](Vec3 v) { return Vec3{std::max(v.x, 0.0f), std::max(v.y, 0.0f), std::max(v.z, 0.0f)}; };
    out.horizon = color((side - (up + down) * 0.3183f) * (1.0f / 0.3634f));
    out.up = color((up * 3.0f - out.horizon) * 0.5f);
    out.down = color((down * 3.0f - out.horizon) * 0.5f);
}

bool SceneRenderer::readSkyLight(SkyLight& out) {
    const Sky::Bindings sky = sky_ && litSky_.scale > 0.0f ? sky_->bindings(litSky_.target) : Sky::Bindings{};
    if (!sky.skyLighting) return false;
    constexpr uint64_t kBytes = 9 * 4 * sizeof(float);
    const rhi::Buffer copy = ctx_->createBuffer({kBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Sky light"});
    if (!copy) return false;
    ctx_->waitIdle();
    ctx_->immediate([&](rhi::CommandList& cmd) {
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead});
        cmd.copyBuffer(sky.harmonics, copy, rhi::BufferCopy{0, 0, kBytes});
    });
    ctx_->invalidate(copy, 0, kBytes);
    float h[9][4] = {};
    if (const void* mapped = ctx_->mapped(copy)) std::memcpy(h, mapped, sizeof h);
    ctx_->destroyBuffer(copy);
    skyColors(h, litSky_.scale, out);
    out.sun = litSky_.sun;
    return true;
}

// The sky and the sun of now, for probes that follow them: the sky as it was drawn a few frames ago (nothing waits for the GPU).
std::optional<DistantLight> SceneRenderer::lightOfDay(uint32_t frameIndex, const SceneView& view) {
    const SceneLighting& l = view.lighting;
    DistantLight day;
    Vec3 air{1, 1, 1};
    const EnvironmentSettings& env = view.environment;
    if (env.sky.type != static_cast<int32_t>(SkyType::None) && env.sky.ambientFromSky && sky_) {
        SkyCopy& copy = skyCopies_[frameIndex % rhi::Device::kFramesInFlight];
        if (copy.written && copy.frame != ctx_->frameNumber()) {  // (the last frame with this index is done)
            copy.written = false;
            ctx_->invalidate(copy.buffer, 0, UINT64_MAX);
            float h[9][4] = {};
            if (const void* mapped = ctx_->mapped(copy.buffer)) std::memcpy(h, mapped, sizeof h);
            skyColors(h, copy.scale, skyNow_);
            skyNow_.sun = copy.sun;
            skyKnown_ = true;
        }
        if (!skyKnown_) return std::nullopt;
        day.up = skyNow_.up;
        day.horizon = skyNow_.horizon;
        day.down = skyNow_.down;
        air = skyNow_.sun;
    } else {
        const float k = l.ambientIntensity / kPi;
        day.up = Vec3{l.ambientSky[0], l.ambientSky[1], l.ambientSky[2]} * k;
        day.horizon = Vec3{l.ambientEquator[0], l.ambientEquator[1], l.ambientEquator[2]} * k;
        day.down = Vec3{l.ambientGround[0], l.ambientGround[1], l.ambientGround[2]} * k;
    }
    day.toSun = normalize(l.sunDirection);
    if (l.sunMode != LightMode::Live) day.sun = Vec3{l.sunColor[0] * air.x, l.sunColor[1] * air.y, l.sunColor[2] * air.z} * (std::max(l.sunIntensity, 0.0f) / kPi);
    return day;
}

bool SceneRenderer::distantLight(DistantLight& out) const {
    dayWanted_ = true;
    if (day_) out = *day_;
    return day_.has_value();
}

// At the end of a frame whose probes follow the sky: its light, to be read when the frame is done.
void SceneRenderer::keepSkyLight(rhi::CommandList& cmd, uint32_t frameIndex) {
    const Sky::Bindings sky = sky_ && litSky_.scale > 0.0f ? sky_->bindings(litSky_.target) : Sky::Bindings{};
    SkyCopy& copy = skyCopies_[frameIndex % rhi::Device::kFramesInFlight];
    if (!sky.skyLighting || copy.written) return;
    constexpr uint64_t kBytes = 9 * 4 * sizeof(float);
    if (!copy.buffer) copy.buffer = ctx_->createBuffer({kBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Sky light of the day"});
    if (!copy.buffer) return;
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead});
    cmd.copyBuffer(sky.harmonics, copy.buffer, rhi::BufferCopy{0, 0, kBytes});
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
    copy.scale = litSky_.scale;
    copy.sun = litSky_.sun;
    copy.frame = ctx_->frameNumber();
    copy.written = true;
}

SceneRenderer::ProbeTiles SceneRenderer::probeTiles() const {
    if (!probes_) return {};
    const ProbeLights::Stats s = probes_->stats();
    return {s.tiles, s.waiting};
}

}  // namespace me::render
