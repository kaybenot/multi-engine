#include "SplineColliders.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/core/Hash.h"
#include "me/core/Profiler.h"
#include "me/splines/AlongSpline.h"
#include "me/world/World.h"

namespace me {
namespace {

// The colliders of one component. Made once and kept while it and its curve stay as they are.
struct Things {
    uint64_t key = 0;
    std::shared_ptr<const SplineCurve> curve;  // (kept, so that another one is never at the same address)
    std::vector<StaticCapsule> colliders;      // in the world
};

// Never changes once made: safe to use from any thread for as long as somebody has it (saved() is not needed).
class ThingsAlongSplines final : public StaticColliderField {
public:
    explicit ThingsAlongSplines(std::vector<std::shared_ptr<const Things>> things) : things_(std::move(things)) {
        for (const auto& t : things_)
            for (const StaticCapsule& c : t->colliders) {
                const Vec3 up = rotate(c.rotation, {0.0f, 1.0f, 0.0f});
                const float height = c.box.y > 0.0f ? 2.0f * c.box.y : c.height;
                const float wide = c.box.y > 0.0f ? std::sqrt(c.box.x * c.box.x + c.box.z * c.box.z) : c.radius;
                const float values[] = {c.foot.x, c.foot.y, c.foot.z, c.rotation.x, c.rotation.y, c.rotation.z, c.rotation.w, c.radius, c.height, c.box.x, c.box.y, c.box.z};
                stamp_ += fnv1a64(std::string_view(reinterpret_cast<const char*>(values), sizeof(values)));  // (a sum: in any order)
                reach_ = std::max(reach_, wide + height * std::sqrt(up.x * up.x + up.z * up.z));
                Square& s = squares_[squareOf(c.foot.x, c.foot.z)];
                s.low = std::min(s.low, c.foot.y - wide - height);
                s.high = std::max(s.high, c.foot.y + wide + height);
                s.colliders.push_back(&c);
            }
    }

    const std::vector<std::shared_ptr<const Things>>& things() const { return things_; }

    void collect(const StaticColliderRect& rect, std::vector<StaticCapsule>& out) const override {
        forSquares(rect, [&](const Square& s) {
            for (const StaticCapsule* c : s.colliders)
                if (c->foot.x >= rect.x0 && c->foot.x < rect.x1 && c->foot.z >= rect.z0 && c->foot.z < rect.z1) out.push_back(*c);
        });
    }
    bool heights(const StaticColliderRect& rect, float& low, float& high) const override {
        bool any = false;
        forSquares(rect, [&](const Square& s) {
            low = any ? std::min(low, s.low) : s.low;
            high = any ? std::max(high, s.high) : s.high;
            any = true;
        });
        return any;
    }
    float reach() const override { return reach_; }
    uint64_t savedStamp() const override { return stamp_; }

private:
    struct Square {
        std::vector<const StaticCapsule*> colliders;
        float low = INFINITY, high = -INFINITY;
    };
    static constexpr float kSquare = 32.0f;
    static int32_t index(float v) { return static_cast<int32_t>(std::clamp(std::floor(v / kSquare), -1.0e9f, 1.0e9f)); }
    static uint64_t keyOf(int32_t x, int32_t z) { return uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z); }
    static uint64_t squareOf(float x, float z) { return keyOf(index(x), index(z)); }
    template <class Each>
    void forSquares(const StaticColliderRect& r, Each&& each) const {
        const int64_t x0 = index(r.x0), x1 = index(r.x1), z0 = index(r.z0), z1 = index(r.z1);
        if ((x1 - x0 + 1) * (z1 - z0 + 1) > static_cast<int64_t>(squares_.size())) {  // the whole map: rather those there are
            std::vector<uint64_t> keys;
            for (const auto& [key, s] : squares_) {
                const auto x = static_cast<int32_t>(static_cast<uint32_t>(key >> 32)), z = static_cast<int32_t>(static_cast<uint32_t>(key));
                if (x >= x0 && x <= x1 && z >= z0 && z <= z1) keys.push_back(key);
            }
            std::sort(keys.begin(), keys.end());  // (always in the same order)
            for (const uint64_t key : keys) each(squares_.at(key));
            return;
        }
        for (int64_t z = z0; z <= z1; ++z)
            for (int64_t x = x0; x <= x1; ++x)
                if (const auto it = squares_.find(keyOf(static_cast<int32_t>(x), static_cast<int32_t>(z))); it != squares_.end()) each(it->second);
    }

    std::vector<std::shared_ptr<const Things>> things_;
    std::unordered_map<uint64_t, Square> squares_;
    float reach_ = 0.0f;
    uint64_t stamp_ = 0;
};

template <class Component>
uint64_t keyOf(const Component& c, EntityId entity, const PlacedSpline& spline) {
    // (what is only drawn does not matter here, but changes it seldom enough)
    uint64_t h = fnv1a64(std::string_view(reinterpret_cast<const char*>(&c), sizeof(c)));
    const float at[] = {spline.position.x, spline.position.y, spline.position.z, spline.position.rest.x, spline.position.rest.y, spline.position.rest.z,
                        spline.rotation.x, spline.rotation.y, spline.rotation.z, spline.rotation.w};
    h = hashCombine(h, fnv1a64(std::string_view(reinterpret_cast<const char*>(at), sizeof(at))));
    return hashCombine(hashCombine(h, entity), sizeof(Component));
}

template <class Component>
void gather(const World& world, const char* name, const ThingsAlongSplines* last, std::vector<std::shared_ptr<const Things>>& out, bool& same) {
    const ComponentId id = world.registry().idOf(name);
    if (id == kInvalidComponent) return;
    for (const EntityId e : world.entitiesWith(id)) {
        const auto& c = *static_cast<const Component*>(world.get(id, e));
        if (static_cast<SplineCollision>(c.collision) == SplineCollision::None) continue;
        const PlacedSpline spline = placedSpline(world, splineOf(c.spline, e));
        if (!spline) continue;
        const uint64_t key = keyOf(c, e, spline);
        const size_t at = out.size();
        std::shared_ptr<const Things> kept;
        if (last) {
            const auto& before = last->things();
            if (at < before.size() && before[at]->key == key && before[at]->curve == spline.curve) kept = before[at];
            else
                for (const auto& t : before)
                    if (t->key == key && t->curve == spline.curve) kept = t;
        }
        if (!kept) {
            ME_PROFILE_SCOPE("Splines: colliders");
            auto made = std::make_shared<Things>();
            made->key = key;
            made->curve = spline.curve;
            made->colliders = collidersAlong(*spline.curve, c);
            for (StaticCapsule& one : made->colliders) {
                one.entity = e;
                one.foot = spline.position + rotate(spline.rotation, one.foot);
                one.rotation = spline.rotation * one.rotation;
            }
            kept = std::move(made);
        }
        same &= last && at < last->things().size() && last->things()[at] == kept;
        out.push_back(std::move(kept));
    }
}

std::shared_ptr<const StaticColliderField> thingsOf(const World& world, const std::shared_ptr<const StaticColliderField>& last) {
    const auto* before = static_cast<const ThingsAlongSplines*>(last.get());
    std::vector<std::shared_ptr<const Things>> things;
    bool same = before != nullptr;
    gather<SplineObjects>(world, kSplineObjectsName, before, things, same);
    gather<SplineMesh>(world, kSplineMeshName, before, things, same);
    if (things.empty()) return nullptr;
    if (same && things.size() == before->things().size()) return last;
    return std::make_shared<ThingsAlongSplines>(std::move(things));
}

int g_registered = 0;
constexpr const char* kId = "me.splines";

}  // namespace

void registerSplineColliders() {
    if (g_registered++ == 0) addStaticColliderSource(kId, thingsOf);
}

void unregisterSplineColliders() {
    if (g_registered > 0 && --g_registered == 0) removeStaticColliderSource(kId);
}

}  // namespace me
