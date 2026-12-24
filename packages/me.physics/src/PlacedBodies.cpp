#include "PlacedBodies.h"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>

#include <algorithm>
#include <cmath>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/world/World.h"

namespace me::physics {

namespace {

constexpr float kSquare = 32.0f;       // m: bodies of a few dozen trees
constexpr double kKeepSeconds = 10.0;  // nobody needed it this long: dropped
constexpr float kLeadSeconds = 1.5f;   // things that move are looked at this far ahead ...
constexpr float kLeadMeters = 16.0f;   // ... and this far around

uint64_t hashOf(const std::vector<StaticCapsule>& capsules) {
    uint64_t h = capsules.size();
    for (const StaticCapsule& c : capsules) {
        const float values[] = {c.foot.x, c.foot.y, c.foot.z, c.rotation.x, c.rotation.y, c.rotation.z, c.rotation.w, c.radius, c.height, c.box.x, c.box.y, c.box.z};
        h = hashCombine(hashCombine(h, fnv1a64(std::string_view(reinterpret_cast<const char*>(values), sizeof(values)))), c.entity);
    }
    return h;
}

bool usable(const StaticCapsule& c) {
    const float all = c.foot.x + c.foot.y + c.foot.z + c.rotation.x + c.rotation.y + c.rotation.z + c.rotation.w + c.radius + c.height + c.box.x + c.box.y + c.box.z;
    return std::isfinite(all) && (c.box.y > 0.0f || c.radius > 0.0f) && c.entity != kInvalidEntity;
}

}  // namespace

PlacedBodies::~PlacedBodies() {
    for (const auto& [key, s] : squares_)
        for (const JPH::BodyID id : s->bodies) destroy(id);
}

void PlacedBodies::destroy(JPH::BodyID id) {
    system_.GetBodyInterface().RemoveBody(id);
    system_.GetBodyInterface().DestroyBody(id);
}

StaticColliderRect PlacedBodies::rectOf(uint64_t key) {
    const auto x = static_cast<float>(static_cast<int32_t>(static_cast<uint32_t>(key >> 32))), z = static_cast<float>(static_cast<int32_t>(static_cast<uint32_t>(key)));
    return {x * kSquare, z * kSquare, (x + 1.0f) * kSquare, (z + 1.0f) * kSquare};
}

// ================================================================================ the world

// True: something changed.
bool PlacedBodies::lookAgain(const World& world) {
    std::vector<std::pair<std::string, std::shared_ptr<const StaticColliderField>>> now;
    for (const auto& [id, source] : staticColliderSources()) {
        std::shared_ptr<const StaticColliderField> last;
        for (const auto& [name, field] : fields_)
            if (name == id) last = field;
        if (std::shared_ptr<const StaticColliderField> field = source(world, last)) now.emplace_back(id, std::move(field));
    }
    if (now == fields_) return false;
    fields_ = std::move(now);
    reach_ = 0.0f;
    for (const auto& [id, field] : fields_) reach_ = std::max(reach_, field->reach());
    return true;
}

// The bodies of squares where something else stands now. (They are made again when they are needed: before the next step
// where something moves.)
std::vector<JPH::BodyID> PlacedBodies::takeChanged() {
    ME_PROFILE_SCOPE("Physics: placed things changed");
    std::vector<JPH::BodyID> gone;
    std::vector<uint64_t> keys;
    for (const auto& [key, s] : squares_) keys.push_back(key);
    std::sort(keys.begin(), keys.end());  // (what wakes up does so in the same order on every run)
    for (const uint64_t key : keys) {
        const auto it = squares_.find(key);
        if (any() && hashOf(collect(key)) == it->second->content) continue;
        gone.insert(gone.end(), it->second->bodies.begin(), it->second->bodies.end());
        loaded_ -= it->second->bodies.size();
        squares_.erase(it);
    }
    return gone;
}

// ================================================================================ squares

std::vector<StaticCapsule> PlacedBodies::collect(uint64_t key) const {
    std::vector<StaticCapsule> capsules;
    for (const auto& [id, field] : fields_) field->collect(rectOf(key), capsules);
    std::erase_if(capsules, [](const StaticCapsule& c) { return !usable(c); });
    std::stable_sort(capsules.begin(), capsules.end(), [](const StaticCapsule& a, const StaticCapsule& b) { return a.entity < b.entity; });
    return capsules;
}

std::vector<JPH::BodyCreationSettings> PlacedBodies::bodiesOf(const std::vector<StaticCapsule>& capsules) const {
    std::vector<JPH::BodyCreationSettings> bodies;
    for (size_t first = 0, last = 0; first < capsules.size(); first = last) {
        while (last < capsules.size() && capsules[last].entity == capsules[first].entity) ++last;
        const EntityId entity = capsules[first].entity;
        const JPH::Vec3 origin(capsules[first].foot.x, capsules[first].foot.y, capsules[first].foot.z);  // (positions in a shape stay small)
        JPH::StaticCompoundShapeSettings settings;
        for (size_t i = first; i < last; ++i) {
            const StaticCapsule& c = capsules[i];
            const JPH::Quat turn = JPH::Quat(c.rotation.x, c.rotation.y, c.rotation.z, c.rotation.w).Normalized();
            if (c.box.y > 0.0f) {
                const JPH::Vec3 size(std::max(c.box.x, 1e-3f), std::max(c.box.y, 1e-3f), std::max(c.box.z, 1e-3f));
                const JPH::Vec3 middle = JPH::Vec3(c.foot.x, c.foot.y, c.foot.z) - origin + turn * JPH::Vec3(0.0f, c.box.y, 0.0f);
                const JPH::Ref<JPH::ShapeSettings> box = new JPH::BoxShapeSettings(size, std::min(JPH::cDefaultConvexRadius, 0.5f * size.ReduceMin()));
                settings.AddShape(middle, turn, box, entity);
                continue;
            }
            const float half = std::max(0.5f * c.height - c.radius, 0.0f);
            const JPH::Vec3 center = JPH::Vec3(c.foot.x, c.foot.y, c.foot.z) - origin + turn * JPH::Vec3(0.0f, half + c.radius, 0.0f);
            const JPH::Ref<JPH::ShapeSettings> shape = half > 1e-3f ? static_cast<JPH::ShapeSettings*>(new JPH::CapsuleShapeSettings(half, c.radius))
                                                                  : static_cast<JPH::ShapeSettings*>(new JPH::SphereShapeSettings(c.radius));
            settings.AddShape(center, turn, shape, entity);
        }
        if (last - first == 1) {  // (a compound needs two)
            const JPH::Ref<JPH::ShapeSettings> none = new JPH::SphereShapeSettings(0.01f);
            settings.AddShape(settings.mSubShapes[0].mPosition, JPH::Quat::sIdentity(), none, entity);
        }
        const JPH::ShapeSettings::ShapeResult shape = settings.Create();
        if (shape.HasError()) {
            logError("physics: static colliders near {}, {}: {}", capsules[first].foot.x, capsules[first].foot.z, shape.GetError().c_str());
            continue;
        }
        JPH::BodyCreationSettings s(shape.Get(), JPH::RVec3(origin), JPH::Quat::sIdentity(), JPH::EMotionType::Static, layer_);
        s.mUserData = entity;
        s.mFriction = 0.5f;
        bodies.push_back(std::move(s));
    }
    return bodies;
}

bool PlacedBodies::make(uint64_t key) {
    {
        std::shared_lock lock(mutex_);
        if (const auto it = squares_.find(key); it != squares_.end()) {
            it->second->used.store(clock_, std::memory_order_relaxed);
            return !it->second->bodies.empty();
        }
    }
    ME_PROFILE_SCOPE("Physics: placed things");
    std::vector<StaticCapsule> capsules = collect(key);  // (other queries go on meanwhile)
    auto square = std::make_unique<Square>();
    square->used = clock_;
    square->content = hashOf(capsules);
    const std::vector<JPH::BodyCreationSettings> wanted = bodiesOf(capsules);
    std::vector<JPH::BodyID> bodies;
    std::unique_lock lock(mutex_);  // (no query looks: also a body that is only created moves what Jolt's queries read)
    if (const auto it = squares_.find(key); it != squares_.end()) return !it->second->bodies.empty();  // another query was faster
    for (const JPH::BodyCreationSettings& s : wanted) {
        const JPH::BodyID id = system_.GetBodyInterface().CreateAndAddBody(s, JPH::EActivation::DontActivate);
        if (id.IsInvalid()) {
            logError("physics: body limit reached, what stands near {}, {} has no collision", s.mPosition.GetX(), s.mPosition.GetZ());
            break;
        }
        bodies.push_back(id);
    }
    loaded_ += bodies.size();
    ++made_;
    const bool some = !bodies.empty();
    square->bodies = std::move(bodies);
    squares_.emplace(key, std::move(square));
    return some;
}

template <class Visit>
void PlacedBodies::visit(const JPH::AABox& box, Visit&& each) const {
    const float x0 = box.mMin.GetX() - reach_, x1 = box.mMax.GetX() + reach_, z0 = box.mMin.GetZ() - reach_, z1 = box.mMax.GetZ() + reach_;
    if (!(std::max({std::abs(x0), std::abs(x1), std::abs(z0), std::abs(z1)}) < 1e8f)) return;  // (nor what is not finite)
    // nothing where there are no things at all: a query over the whole map asks only for squares with some
    for (int z = static_cast<int>(std::floor(z0 / kSquare)), lastZ = static_cast<int>(std::floor(z1 / kSquare)); z <= lastZ; ++z)
        for (int x = static_cast<int>(std::floor(x0 / kSquare)), lastX = static_cast<int>(std::floor(x1 / kSquare)); x <= lastX; ++x) {
            const uint64_t key = keyOf(x, z);
            float low = INFINITY, high = -INFINITY;
            for (const auto& [id, field] : fields_) {
                float a = 0.0f, b = 0.0f;
                if (!field->heights(rectOf(key), a, b)) continue;
                low = std::min(low, a);
                high = std::max(high, b);
            }
            if (low <= high && box.mMax.GetY() >= low && box.mMin.GetY() <= high) each(key);
        }
}

void PlacedBodies::needBox(const JPH::AABox& box) {
    if (!any()) return;
    std::vector<uint64_t> keys;
    visit(box, [&](uint64_t key) { keys.push_back(key); });
    for (const uint64_t key : keys) make(key);
}

void PlacedBodies::need(const JPH::AABox& now, const JPH::AABox& soon) {
    if (!any()) return;
    needBox(now);
    std::vector<uint64_t> keys;
    {
        std::shared_lock lock(mutex_);
        visit(soon, [&](uint64_t key) {
            if (const auto it = squares_.find(key); it != squares_.end()) it->second->used.store(clock_, std::memory_order_relaxed);
            else keys.push_back(key);
        });
    }
    for (const uint64_t key : keys)
        for (const auto& [id, field] : fields_) field->prepare(rectOf(key));
}

// What a sweep may touch and is not there yet, nearest first, with the fraction of the way where it begins.
std::vector<std::pair<float, uint64_t>> PlacedBodies::missingAlong(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent, float until) const {
    std::vector<std::pair<float, uint64_t>> missing;
    const JPH::Vec3 way = (to - from) * until;
    const float length = std::max(std::abs(way.GetX()), std::abs(way.GetZ()));
    if (!(length < 1e7f)) return missing;
    const int pieces = static_cast<int>(std::max(std::ceil(length / kSquare), 1.0f));
    std::shared_lock lock(mutex_);
    for (int p = 0; p < pieces; ++p) {
        const float begin = static_cast<float>(p) / static_cast<float>(pieces);
        JPH::AABox box = JPH::AABox::sFromTwoPoints(from + way * begin, from + way * (static_cast<float>(p + 1) / static_cast<float>(pieces)));
        box.ExpandBy(extent);
        visit(box, [&](uint64_t key) {
            if (const auto it = squares_.find(key); it != squares_.end()) it->second->used.store(clock_, std::memory_order_relaxed);
            else if (std::none_of(missing.rbegin(), missing.rbegin() + static_cast<std::ptrdiff_t>(std::min<size_t>(missing.size(), 16)), [&](const auto& m) { return m.second == key; }))
                missing.emplace_back(begin * until, key);
        });
    }
    return missing;
}

void PlacedBodies::needSweep(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent) {
    if (!any()) return;
    for (const auto& [at, key] : missingAlong(from, to, extent, 1.0f)) make(key);
}

void PlacedBodies::trim(float dt) {
    clock_ += dt;
    if (clock_ - trimmed_ < 1.0) return;
    trimmed_ = clock_;
    std::unique_lock lock(mutex_);
    for (auto it = squares_.begin(); it != squares_.end();) {
        if (it->second->used.load(std::memory_order_relaxed) + kKeepSeconds >= clock_) {
            ++it;
            continue;
        }
        for (const JPH::BodyID id : it->second->bodies) destroy(id);  // what sleeps against it sleeps on
        loaded_ -= it->second->bodies.size();
        it = squares_.erase(it);
    }
}

// ================================================================================ all of the ground

namespace {

JPH::AABox around(JPH::AABox box, JPH::Vec3 velocity, float seconds, float margin) {
    box.Encapsulate(JPH::AABox(box.mMin + velocity * seconds, box.mMax + velocity * seconds));
    box.ExpandBy(JPH::Vec3::sReplicate(margin));
    return box;
}

}  // namespace

void GroundBodies::need(const JPH::AABox& box, JPH::Vec3 velocity, float dt) {
    terrains.need(box, velocity, dt);
    if (placed.any() && std::isfinite(velocity.LengthSq())) placed.need(around(box, velocity, dt, 1.0f), around(box, velocity, kLeadSeconds, kLeadMeters));
}

void GroundBodies::needForBodies(float dt) {
    terrains.needForBodies(dt);
    if (!placed.any()) return;
    ME_PROFILE_SCOPE("Physics: placed things for bodies");
    // bodies near each other need the same: together
    struct Group {
        JPH::AABox now, soon;
    };
    std::unordered_map<uint64_t, Group> groups;
    for (const JPH::EBodyType type : {JPH::EBodyType::RigidBody, JPH::EBodyType::SoftBody}) {
        JPH::BodyIDVector ids;
        system_.GetActiveBodies(type, ids);
        for (const JPH::BodyID id : ids) {
            JPH::BodyLockRead lock(system_.GetBodyLockInterface(), id);
            if (!lock.Succeeded() || lock.GetBody().IsKinematic()) continue;  // (kinematic: nothing stops it)
            const JPH::AABox box = lock.GetBody().GetWorldSpaceBounds();
            const JPH::Vec3 v = lock.GetBody().GetLinearVelocity(), at = box.GetCenter();
            if (!(std::abs(at.GetX()) < 1e8f && std::abs(at.GetZ()) < 1e8f) || !std::isfinite(v.LengthSq())) continue;
            const auto cell = [](float p) { return static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int32_t>(std::floor(p / 16.0f)))); };
            Group& g = groups[cell(at.GetX()) << 32 | cell(at.GetZ())];
            g.now.Encapsulate(around(box, v, dt, 1.0f));
            g.soon.Encapsulate(around(box, v, kLeadSeconds, kLeadMeters));
        }
    }
    for (const auto& [key, g] : groups) placed.need(g.now, g.soon);
}

}  // namespace me::physics
