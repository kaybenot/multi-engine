#pragma once
// What happens where bodies touch: moving surfaces, platforms open from one side, how friction and bounce of two surfaces make
// one, and the events of bodies that report what they touch. Jolt asks and tells it from the simulation's threads; everything it
// reads then is changed only between steps.
#include <cstdint>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "me/physics/PhysicsComponents.h"

namespace me::physics {

// The entity whose collider a part of a body is.
inline EntityId entityOf(const JPH::Body& body, const JPH::SubShapeID& /*part*/) { return static_cast<EntityId>(body.GetUserData()); }

class ContactRules final : public JPH::ContactListener, public JPH::CharacterContactListener {
public:
    // `pairs` is asked first whether two bodies collide at all, and last about how.
    ContactRules(JPH::PhysicsSystem& system, JPH::ContactListener& pairs) : system_(system), pairs_(pairs) {}

    // ---- between steps

    // Surfaces for the next step: beginSurfaces, then one call for each PhysicsSurface, then endSurfaces, which returns the
    // entities whose surface came, went or changed (what lies on them has to wake up).
    void beginSurfaces();
    void setSurface(EntityId e, const PhysicsSurface& surface, Vec3 position, const Quat& rotation);
    const std::vector<EntityId>& endSurfaces();

    void setReporting(EntityId e, bool on);  // RigidBody.reportContacts
    void beginStep(float stepDt) { stepDt_ = stepDt; }

    // What started and ended since the last call, in entity order (`alive`: whether an entity still exists).
    template <class Alive>
    void takeEvents(std::vector<CollisionStarted>& started, std::vector<CollisionEnded>& ended, Alive&& alive) {
        collect(started, ended);
        std::erase_if(ended, [&](const CollisionEnded& e) { return !alive(e.entity); });  // nobody is left to tell
        for (CollisionEnded& e : ended) e.gone = !alive(e.other);
    }

    // ---- Jolt's callbacks
    JPH::ValidateResult OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg base, const JPH::CollideShapeResult& hit) override;
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) override;
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) override;
    void OnAdjustBodyVelocity(const JPH::CharacterVirtual* character, const JPH::Body& body, JPH::Vec3& linear, JPH::Vec3& angular) override;
    bool OnContactValidate(const JPH::CharacterVirtual* character, const JPH::CharacterContact& contact) override;

private:
    // Only surfaces that do more than having a friction and a bounce (those are the body's own).
    struct Surface {
        JPH::RVec3 origin = JPH::RVec3::sZero();
        JPH::Vec3 velocity = JPH::Vec3::sZero(), spin = JPH::Vec3::sZero();  // world space
        JPH::Vec3 oneWay = JPH::Vec3::sZero();                               // unit length, or zero: solid
        SurfaceCombine friction = SurfaceCombine::Default, restitution = SurfaceCombine::Default;
        uint64_t key = 0;
    };
    struct Touch {  // seen during a step; a < b
        EntityId a, b;
        JPH::BodyID bodyA, bodyB;
        Vec3 point, normal;  // from a to b
        float speed, impulse;
    };
    struct Touching {
        JPH::BodyID bodyA, bodyB;
        bool toldA = false, toldB = false;  // who got a CollisionStarted
    };
    using Pair = std::pair<EntityId, EntityId>;

    const Surface* surfaceOf(EntityId e) const {
        const auto it = surfaces_.find(e);
        return it != surfaces_.end() ? &it->second : nullptr;
    }
    void applySurfaces(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) const;
    void record(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, const JPH::ContactSettings& settings);
    void collect(std::vector<CollisionStarted>& started, std::vector<CollisionEnded>& ended);

    JPH::PhysicsSystem& system_;
    JPH::ContactListener& pairs_;
    float stepDt_ = 1.0f / 60.0f;
    std::unordered_map<EntityId, Surface> surfaces_, before_;
    bool anyOneWay_ = false;
    std::vector<EntityId> changed_;
    std::unordered_set<EntityId> reporting_;
    std::map<Pair, Touching> touching_;
    std::mutex mutex_;  // touches_: written by the simulation's threads
    std::vector<Touch> touches_;
};

}  // namespace me::physics
