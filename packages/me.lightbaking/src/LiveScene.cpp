#include "me/lightbaking/LiveScene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

#include "me/assets/RuntimeMeshes.h"
#include "me/core/JobSystem.h"
#include "me/render/WorldView.h"
#include "me/rendering/Foliage.h"

namespace me::lightbaking {
namespace {

using namespace raytracing;

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 32);
}
uint64_t mixBytes(uint64_t h, const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (; size >= 8; size -= 8, p += 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        h = mix(h, v);
    }
    uint64_t rest = 0;
    std::memcpy(&rest, p, size);
    return mix(h, rest);
}

// Something of a scene, to compare it with the next one.
struct Item {
    uint64_t stamp = 0;
    WorldPosition at;  // of its origin
    float turn[9] = {};
    std::shared_ptr<const PreparedMesh> mesh;
    WorldBox box;
    bool same(const Item& o) const { return at.exactX() == o.at.exactX() && at.exactY() == o.at.exactY() && at.exactZ() == o.at.exactZ() && std::memcmp(turn, o.turn, sizeof(turn)) == 0; }
};

// What belongs to an entity at a place.
uint64_t keyOf(EntityId e, const WorldPosition& at) {
    const double place[3] = {at.exactX() + 0.0, at.exactY() + 0.0, at.exactZ() + 0.0};  // (no -0)
    return mixBytes(mix(7, e), place, sizeof(place));
}

// Few boxes for many: a wood that was planted or felled is a change in each square of 8 m, not one per tree.
void fewer(std::vector<WorldBox>& boxes) {
    if (boxes.size() <= 64) return;
    std::map<std::tuple<int64_t, int64_t, int64_t>, WorldBox> cells;
    std::vector<WorldBox> out;
    const WorldPosition from = boxes.front().min;
    for (const WorldBox& b : boxes) {
        const Vec3 lo = b.min - from, size = b.max - b.min;
        if (std::max({size.x, size.y, size.z}) > 32.0f) {
            out.push_back(b);
            continue;
        }
        const Vec3 middle = lo + size * 0.5f;
        const auto cell = [](float v) { return static_cast<int64_t>(std::floor(v / 8.0f)); };
        const auto [it, fresh] = cells.try_emplace({cell(middle.x), cell(middle.y), cell(middle.z)}, b);
        if (fresh) continue;
        const Vec3 a = it->second.min - from, z = it->second.max - from, hi = b.max - from;
        it->second = {from + Vec3{std::min(a.x, lo.x), std::min(a.y, lo.y), std::min(a.z, lo.z)}, from + Vec3{std::max(z.x, hi.x), std::max(z.y, hi.y), std::max(z.z, hi.z)}};
    }
    for (const auto& [cell, b] : cells) out.push_back(b);
    boxes = std::move(out);
}

WorldBox boxOf(const Mat4& m, const Bounds& b, const WorldPosition& origin) {
    Vec3 lo{m.m[3][0], m.m[3][1], m.m[3][2]}, hi = lo;
    for (int c = 0; c < 3; ++c) {
        const float a = (&b.min.x)[c], z = (&b.max.x)[c];
        for (int r = 0; r < 3; ++r) {
            const float u = m.m[c][r] * a, v = m.m[c][r] * z;
            (&lo.x)[r] += std::min(u, v);
            (&hi.x)[r] += std::max(u, v);
        }
    }
    return {origin + lo, origin + hi};
}

// Whether a scene around `origin` reaches it for sure (a little less than the range: what is at the edge comes and goes).
bool within(const WorldBox& box, const WorldPosition& origin, float range) {
    const Vec3 lo = box.min - origin, hi = box.max - origin;
    const float x = std::max({lo.x, -hi.x, 0.0f}), z = std::max({lo.z, -hi.z, 0.0f});
    return x * x + z * z < range * range * 0.96f;
}

// Where a mesh differs from the one it takes the place of, by its vertices: digging changes a corner of a large piece of ground.
// False: nothing can be said (other triangles).
bool differences(const Item& was, const Item& is, const Mat4& m, const WorldPosition& origin, std::vector<WorldBox>& out) {
    if (!was.mesh || !is.mesh || !was.same(is) || was.mesh->vertices.size() != is.mesh->vertices.size() || was.mesh->triangles.size() != is.mesh->triangles.size()) return false;
    constexpr int kCells = 8;  // a side, over the ground the mesh covers
    const Bounds& b = is.mesh->bounds;
    const Vec3 size = b.max - b.min;
    Bounds cells[kCells * kCells];
    bool any = false;
    const auto cellOf = [&](float v, float low, float length) { return length > 0.0f ? std::clamp(static_cast<int>((v - low) / length * kCells), 0, kCells - 1) : 0; };
    for (size_t i = 0; i < is.mesh->vertices.size(); ++i) {
        const float *p = was.mesh->vertices[i].position, *q = is.mesh->vertices[i].position;
        if (p[0] == q[0] && p[1] == q[1] && p[2] == q[2]) continue;
        Bounds& cell = cells[cellOf(q[2], b.min.z, size.z) * kCells + cellOf(q[0], b.min.x, size.x)];
        cell.add(Vec3{p[0], p[1], p[2]});
        cell.add(Vec3{q[0], q[1], q[2]});
        any = true;
    }
    if (!any) return false;  // its color, then: all of it
    for (const Bounds& cell : cells)
        if (!cell.empty()) out.push_back(boxOf(m, cell, origin));
    return true;
}

}  // namespace

struct LiveScene::Shared {
    explicit Shared(bool trees) : cache(trees) {}
    BakeSceneCache cache;  // the job's while it runs
    std::unordered_multimap<uint64_t, Item> items;  // by keyOf(): a terrain has thousands of plants
    std::unordered_map<EntityId, std::pair<uint64_t, WorldBox>> lamps;
    WorldPosition origin;
    float range = 0.0f;
    bool any = false;  // there was a scene
    std::vector<WorldBox> changed;  // since the last result that was taken
    std::mutex mutex;  // of what follows
    std::unique_ptr<Result> result;
};

LiveScene::LiveScene(bool trees) : shared_(std::make_shared<Shared>(trees)), trees_(trees) {}
LiveScene::~LiveScene() = default;  // (waits for the job)

bool LiveScene::busy() const { return job_.valid() || missing_; }

bool LiveScene::take(Result& out) {
    const std::scoped_lock lock(shared_->mutex);
    if (!shared_->result) return false;
    out = std::move(*shared_->result);
    shared_->result.reset();
    return true;
}

void LiveScene::lookAtLamps(const World& world, const LiveSceneSettings& settings) {
    BakeSceneSettings s;
    s.origin = origin_;
    s.range = settings.range;
    s.without = settings.without;
    s.cache = &shared_->cache;
    s.sky = RaySky{};
    BakeScene found;
    collectBakeLights(world, s, found);
    ++look_;
    for (size_t i = 0; i < found.desc.lights.size(); ++i) {
        const RayLight& l = found.desc.lights[i];
        const WorldPosition at = origin_ + l.position;
        const auto [it, fresh] = lamps_.try_emplace(found.lightEntities[i]);
        Lamp& lamp = it->second;
        const float values[] = {l.direction.x, l.direction.y, l.direction.z, l.color.x, l.color.y, l.color.z, l.range, l.innerAngle, l.outerAngle,
                                l.right.x, l.right.y, l.right.z, l.halfWidth, l.halfHeight, l.twoSided ? 1.0f : 0.0f, static_cast<float>(l.type)};
        const double place[] = {std::round(at.exactX() * 64), std::round(at.exactY() * 64), std::round(at.exactZ() * 64)};
        const uint64_t stamp = mixBytes(mixBytes(1, values, sizeof(values)), place, sizeof(place)) | 1;
        lamp.look = look_;
        if (fresh) {  // (a new one counts at once)
            lamp.still = 2;
        } else if (stamp != lamp.seen) {
            lamp.still = 0;
            if (distanceSq(at, lamp.seenAt) > 0.0025f) {
                lamp.moved = true;
                lamp.used = 0;
            }
        } else if (lamp.still < 1000) {
            ++lamp.still;
        }
        lamp.seen = stamp;
        lamp.seenAt = at;
        // One that flickers keeps the light it had, one that is carried around gives none until it was put down.
        if (lamp.used != stamp && lamp.still >= (lamp.moved ? 12u : 1u)) {
            lamp.used = stamp;
            lamp.light = l;
            lamp.at = at;
            lamp.moved = false;
        }
    }
    lampSum_ = 0;
    std::erase_if(lamps_, [&](const auto& e) { return e.second.look != look_; });
    for (const auto& [e, lamp] : lamps_)
        if (lamp.used) lampSum_ += mix(e, lamp.used);
}

void LiveScene::update(const World& world, const WorldPosition& place, const LiveSceneSettings& settings, float seconds) {
    since_ += seconds;
    waited_ += seconds;
    if (job_.valid()) {  // (it has the cache)
        if (job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        job_.get();
        cacheBytes_ = shared_->cache.bytes();
    }
    const float range = std::max(settings.range, 1.0f), step = range * 0.25f;
    const Vec3 off = place - origin_;
    if (!started_ || range != range_ || std::max({std::abs(off.x), std::abs(off.y), std::abs(off.z)}) > step) {
        // a whole step, so that coming back finds the same places
        const auto snap = [&](double v) { return std::round(v / step) * step; };
        const WorldPosition to = WorldPosition::at(snap(place.exactX()), snap(place.exactY()), snap(place.exactZ()));
        if (!started_ || range != range_ || lengthSq(to - origin_) > 0.0f) wanted_ = true;
        origin_ = to;
        range_ = range;
        if (!started_) lookAtLamps(world, settings);
        started_ = true;
    }
    if (wanted_) {
        start(world, settings);
        return;
    }
    if (!looking_) {
        if (since_ < settings.interval) return;
        looking_ = true;
        since_ = 0.0f;
        next_ = 0;
        sum_ = 0;
    }
    // The models, some of them a frame. The sum does not depend on their order, which changes as entities come and go.
    const ComponentRegistry& r = world.registry();
    const ComponentId modelId = r.idOf(kModelName), valuesId = r.idOf(kMaterialValuesName), foliageId = r.idOf(kFoliageName);
    const ComponentHandle<Transform> transform(r);
    const RuntimeMeshes& made = RuntimeMeshes::instance();
    const size_t models = modelId != kInvalidComponent ? world.entitiesWith(modelId).size() : 0;
    const auto of = [&](EntityId e, const void* component, size_t size, uint64_t mesh) {
        const Transform* t = world.get(transform, e);
        if (!t) return uint64_t{0};
        const Vec3 at = t->position - origin_;
        // (its size is not known here: anything not much farther than the scene reaches)
        const float reach = range_ * 1.5f + 64.0f * std::max({std::abs(t->scale.x), std::abs(t->scale.z), 1.0f});
        if (at.x * at.x + at.z * at.z > reach * reach) return uint64_t{0};
        const LightBakingRole role = render::lightBakingOf(world, e);
        if (!role.contributes) return uint64_t{0};
        uint64_t h = mixBytes(mixBytes(mix(1, e), t, sizeof(Transform)), component, size);
        if (isRuntimeMesh(mesh)) h = mix(h, made.drawnRevision(mesh));
        return h;
    };
    if (models) {
        const std::vector<EntityId>& entities = world.entitiesWith(modelId);
        const auto* data = static_cast<const std::byte*>(world.denseData(modelId));
        const size_t stride = r.get(modelId).stride, end = std::min(models, next_ + std::max(settings.perFrame, 1u));
        for (; next_ < end; ++next_) {
            const EntityId e = entities[next_];
            const auto& model = *reinterpret_cast<const Model*>(data + next_ * stride);
            const uint64_t look[3] = {model.mesh, model.material, model.tint};
            uint64_t h = of(e, look, sizeof(look), model.mesh);
            if (!h) continue;
            if (const void* v = valuesId != kInvalidComponent ? world.get(valuesId, e) : nullptr) h = mixBytes(h, v, sizeof(MaterialValues));
            sum_ += h;
        }
        if (next_ < models) return;
    }
    looking_ = false;
    if (foliageId != kInvalidComponent)
        for (const EntityId e : world.entitiesWith(foliageId)) sum_ += of(e, world.get(foliageId, e), sizeof(Foliage), 0);
    std::vector<BakeGeometry> pieces;
    BakeRegion region{origin_, range_, settings.groundCell};
    region.pieces = true;
    region.known = [](uint64_t) { return true; };  // only the stamps
    bool missing = false;
    region.missing = &missing;
    collectBakeGeometry(world, region, pieces);
    for (const BakeGeometry& g : pieces) {
        if (!geometryRole(world, g).contributes) continue;
        sum_ += mixBytes(mix(mix(2, g.entity), g.stamp), &g.transform, sizeof(g.transform));
    }
    for (const BakeBox& b : settings.without) {
        const Vec3 at = b.center - origin_;
        sum_ += mixBytes(mixBytes(mixBytes(3, &at, sizeof(at)), &b.rotation, sizeof(b.rotation)), &b.half, sizeof(b.half));
    }
    lookAtLamps(world, settings);
    const bool different = sum_ != lastSum_ || lampSum_ != lastLampSum_;
    if (different || (missing_ && waited_ >= again_)) {
        again_ = different ? settings.interval : std::min(again_ * 2.0f, 4.0f);
        waited_ = 0.0f;
        start(world, settings);
    }
}

void LiveScene::start(const World& world, const LiveSceneSettings& settings) {
    // The next look compares with this moment; one that found other sums has them already.
    if (!wanted_) lastSum_ = sum_;
    lastLampSum_ = lampSum_;
    wanted_ = false;
    looking_ = false;
    auto scene = std::make_shared<BakeScene>();
    BakeSceneSettings s;
    s.origin = origin_;
    s.range = range_;
    s.groundCell = settings.groundCell;
    s.sky = RaySky{};
    s.without = settings.without;
    s.cache = &shared_->cache;
    s.detail = settings.detail;
    collectBakeScene(world, s, *scene);
    missing_ = scene->missing;
    notes_ = scene->notes;
    // the lamps as they were when they last stood still
    scene->desc.lights.clear();
    scene->lightEntities.clear();
    std::vector<uint64_t> lampStamps;
    for (const auto& [e, lamp] : lamps_) {
        if (!lamp.used) continue;
        scene->desc.lights.push_back(lamp.light);
        scene->desc.lights.back().position = lamp.at - origin_;
        scene->lightEntities.push_back(e);
        lampStamps.push_back(lamp.used);
    }
    job_ = runAsync([shared = shared_, scene, stamps = std::move(lampStamps), range = range_, textureSize = settings.textureSize, trees = trees_] {
        Shared& k = *shared;
        finishBakeScene(*scene, k.cache);
        const RaySceneDesc& d = scene->desc;

        // What is different: of every entity, the instances that have no equal among those it had.
        std::vector<WorldBox> changed;
        const auto differs = [&](const WorldBox& b) {
            if (k.any && within(b, k.origin, k.range) && within(b, scene->origin, range)) changed.push_back(b);
        };
        std::unordered_multimap<uint64_t, Item> items;
        items.reserve(d.instances.size());
        for (size_t i = 0; i < d.instances.size(); ++i) {
            const RayInstance& in = d.instances[i];
            const auto& mesh = d.meshes[in.mesh].prepared;
            if (!mesh) continue;
            Item item;
            item.stamp = scene->stamps[i];
            const Mat4& m = in.objectToWorld;
            item.at = scene->origin + Vec3{m.m[3][0], m.m[3][1], m.m[3][2]};
            // (the place counts from the scene's origin: as near as floats keep it)
            item.at = WorldPosition::at(std::round(item.at.exactX() * 1024) / 1024, std::round(item.at.exactY() * 1024) / 1024, std::round(item.at.exactZ() * 1024) / 1024);
            for (int c = 0; c < 9; ++c) item.turn[c] = m.m[c / 3][c % 3];
            item.mesh = mesh;
            item.box = boxOf(m, mesh->bounds, scene->origin);
            const uint64_t key = keyOf(scene->entities[i], item.at);
            auto [first, last] = k.items.equal_range(key);
            auto equal = last, other = last;
            for (auto it = first; it != last; ++it) {
                if (!it->second.same(item)) continue;
                if (it->second.stamp == item.stamp) equal = it;
                else other = it;
            }
            if (equal != last) {
                k.items.erase(equal);
            } else {
                std::vector<WorldBox> parts;
                if (other != last && differences(other->second, item, m, scene->origin, parts)) {
                    for (const WorldBox& b : parts) differs(b);
                    k.items.erase(other);
                } else {
                    differs(item.box);
                }
            }
            items.emplace(key, std::move(item));
        }
        for (const auto& [key, item] : k.items) differs(item.box);  // gone, or not there any more
        k.items = std::move(items);
        std::unordered_map<EntityId, std::pair<uint64_t, WorldBox>> lamps;
        for (size_t i = 0; i < d.lights.size(); ++i) {
            const RayLight& l = d.lights[i];
            const WorldPosition at = scene->origin + l.position;
            const Vec3 r{l.range, l.range, l.range};
            const WorldBox box{at - r, at + r};
            const EntityId e = scene->lightEntities[i];
            const auto was = k.lamps.find(e);
            if (was == k.lamps.end() || was->second.first != stamps[i]) differs(box);
            else k.lamps.erase(was);
            lamps.emplace(e, std::pair{stamps[i], box});
        }
        for (const auto& [e, lamp] : k.lamps) differs(lamp.second);
        k.lamps = std::move(lamps);
        const bool first = !k.any, moved = first || lengthSq(scene->origin - k.origin) > 0.0f || range != k.range;
        k.any = true;
        k.origin = scene->origin;
        k.range = range;
        fewer(changed);
        if (!moved && changed.empty()) return;  // the same as before after all

        auto result = std::make_unique<Result>();
        std::string error;
        if (!buildRayScene(d, {.trees = trees, .textureSize = textureSize}, result->data, &error)) return;
        result->origin = scene->origin;
        result->range = range;
        result->first = first;
        result->instances = d.instances.size();
        result->lamps = d.lights.size();
        const std::scoped_lock lock(k.mutex);
        if (k.result) {  // nobody took the one before
            result->first = k.result->first;
            changed.insert(changed.end(), k.result->changed.begin(), k.result->changed.end());
        }
        result->changed = std::move(changed);
        k.result = std::move(result);
    });
}

}  // namespace me::lightbaking
