#include "ContactRules.h"

#include "GroundSeams.h"

#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>

#include "me/core/Hash.h"
#include "me/core/Math.h"

namespace me::physics {

namespace {

// How far something may already be inside a one-way platform and still land on it (m): what a body at rest sinks in, and a little.
constexpr float kOneWayDepth = 0.05f;
// A contact counts as standing on a one-way platform when its normal is within 60 degrees of the direction things come from.
constexpr float kOneWayCos = 0.5f;

Vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
#ifdef JPH_DOUBLE_PRECISION
WorldPosition fromJolt(JPH::RVec3Arg v) { return WorldPosition::at(v.GetX(), v.GetY(), v.GetZ()); }
#endif

JPH::Vec3 finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) ? JPH::Vec3(v.x, v.y, v.z) : JPH::Vec3::sZero();
}
SurfaceCombine combineOf(uint32_t mode) { return static_cast<SurfaceCombine>(std::min<uint32_t>(mode, static_cast<uint32_t>(SurfaceCombine::Maximum))); }

float combine(SurfaceCombine mode, float a, float b, float byDefault) {
    switch (mode) {
        case SurfaceCombine::Average: return 0.5f * (a + b);
        case SurfaceCombine::Minimum: return std::min(a, b);
        case SurfaceCombine::Multiply: return a * b;
        case SurfaceCombine::Maximum: return std::max(a, b);
        default: return byDefault;
    }
}

}  // namespace

// ---------------------------------------------------------------- surfaces

void ContactRules::beginSurfaces() {
    before_.swap(surfaces_);
    surfaces_.clear();
    changed_.clear();
    anyOneWay_ = anyPart_ = false;
}

void ContactRules::setSurface(EntityId e, const PhysicsSurface& s, const WorldPosition& position, const Quat& rotation, EntityId partOf) {
    Surface out;
    out.body = partOf;
    out.friction = combineOf(s.frictionCombine);
    out.restitution = combineOf(s.restitutionCombine);
    const Quat q = me::normalize(rotation);
    const JPH::Quat turn(q.x, q.y, q.z, q.w);
    out.velocity = turn * finite(s.velocity);
    out.spin = turn * finite(s.spin);
    out.oneWay = (turn * finite(s.oneWay)).NormalizedOr(JPH::Vec3::sZero());
    out.origin = JPH::RVec3(JPH::Real(position.exactX()), JPH::Real(position.exactY()), JPH::Real(position.exactZ()));
    const bool oneWay = out.oneWay != JPH::Vec3::sZero();
    if (partOf == kInvalidEntity && !oneWay && out.velocity == JPH::Vec3::sZero() && out.spin == JPH::Vec3::sZero() && out.friction == SurfaceCombine::Default &&
        out.restitution == SurfaceCombine::Default)
        return;
    anyOneWay_ |= oneWay;
    if (partOf != kInvalidEntity) {
        anyPart_ = true;
        out.ownFriction = std::isfinite(s.friction) ? std::max(0.0f, s.friction) : 0.0f;
        out.ownRestitution = std::isfinite(s.restitution) ? std::max(0.0f, s.restitution) : 0.0f;
    }
    // what a change of wakes up whatever lies there: the component's own values (a platform that only moves wakes nobody by itself)
    const Vec3 values[] = {s.velocity, s.spin, s.oneWay};
    out.key = hashCombine(fnv1a64(std::string_view(reinterpret_cast<const char*>(values), sizeof(values))), s.frictionCombine * 8u + s.restitutionCombine);
    if (partOf != kInvalidEntity) {
        const float own[] = {out.ownFriction, out.ownRestitution};
        out.key = hashCombine(hashCombine(out.key, fnv1a64(std::string_view(reinterpret_cast<const char*>(own), sizeof(own)))), partOf);
    }
    surfaces_.insert_or_assign(e, out);
}

const std::vector<EntityId>& ContactRules::endSurfaces() {
    for (const auto& [e, s] : surfaces_)
        if (const auto it = before_.find(e); it == before_.end() || it->second.key != s.key) changed_.push_back(s.body != kInvalidEntity ? s.body : e);
    for (const auto& [e, s] : before_)
        if (!surfaces_.count(e)) changed_.push_back(s.body != kInvalidEntity ? s.body : e);
    std::sort(changed_.begin(), changed_.end());  // (bodies wake up in the same order on every run)
    return changed_;
}

// Friction and restitution are those of the two bodies already, combined Jolt's way; `a` has the lower body id.
void ContactRules::applySurfaces(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) const {
    if (surfaces_.empty()) return;
    const Surface* sa = surfaceOf(a, manifold.mSubShapeID1);
    const Surface* sb = surfaceOf(b, manifold.mSubShapeID2);
    if (!sa && !sb) return;
    const SurfaceCombine none = SurfaceCombine::Default;
    const bool partA = sa && sa->body != kInvalidEntity, partB = sb && sb->body != kInvalidEntity;
    const float frictionA = partA ? sa->ownFriction : a.GetFriction(), frictionB = partB ? sb->ownFriction : b.GetFriction();
    const float bounceA = partA ? sa->ownRestitution : a.GetRestitution(), bounceB = partB ? sb->ownRestitution : b.GetRestitution();
    if (partA || partB) {  // (Jolt combined the values of the bodies)
        settings.mCombinedFriction = std::sqrt(frictionA * frictionB);
        settings.mCombinedRestitution = std::max(bounceA, bounceB);
    }
    settings.mCombinedFriction = combine(std::max(sa ? sa->friction : none, sb ? sb->friction : none), frictionA, frictionB, settings.mCombinedFriction);
    settings.mCombinedRestitution = combine(std::max(sa ? sa->restitution : none, sb ? sb->restitution : none), bounceA, bounceB, settings.mCombinedRestitution);
    // Jolt wants the speed of b's surface over a's, turning measured around a's center of mass
    const JPH::RVec3 center = a.GetCenterOfMassPosition();
    JPH::Vec3 linear = JPH::Vec3::sZero(), angular = JPH::Vec3::sZero();
    if (sb) {
        linear += sb->velocity + sb->spin.Cross(JPH::Vec3(center - sb->origin));
        angular += sb->spin;
    }
    if (sa) {
        linear -= sa->velocity + sa->spin.Cross(JPH::Vec3(center - sa->origin));
        angular -= sa->spin;
    }
    settings.mRelativeLinearSurfaceVelocity = linear;
    settings.mRelativeAngularSurfaceVelocity = angular;
}

void ContactRules::OnAdjustBodyVelocity(const JPH::CharacterVirtual*, const JPH::Body& body, JPH::Vec3& linear, JPH::Vec3& angular) {
    if (surfaces_.empty()) return;
    const Surface* s = surfaceOf(entityOf(body));
    if (!s) return;
    linear += s->velocity + s->spin.Cross(JPH::Vec3(body.GetCenterOfMassPosition() - s->origin));
    angular += s->spin;
}

// ---------------------------------------------------------------- one-way platforms

JPH::ValidateResult ContactRules::OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg base, const JPH::CollideShapeResult& hit) {
    const JPH::ValidateResult result = pairs_.OnContactValidate(a, b, base, hit);
    if (!anyOneWay_ || result == JPH::ValidateResult::RejectAllContactsForThisBodyPair) return result;
    const Surface* sa = surfaceOf(a, hit.mSubShapeID1);
    const Surface* sb = surfaceOf(b, hit.mSubShapeID2);
    const bool oneWayA = sa && sa->oneWay != JPH::Vec3::sZero(), oneWayB = sb && sb->oneWay != JPH::Vec3::sZero();
    if (!oneWayA && !oneWayB) return result;
    if (system_.WereBodiesInContact(a.GetID(), b.GetID())) return JPH::ValidateResult::AcceptContact;  // it landed before, and stays
    const JPH::Vec3 axis = hit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero());  // the way b gets out of a
    const JPH::RVec3 point = base + hit.mContactPointOn2;
    const JPH::Vec3 velocity = b.GetPointVelocity(point) - a.GetPointVelocity(point);
    // Solid for what comes from the open side: `out` pushes it back there, and a step ago it was not inside yet.
    const auto solid = [&](const Surface& platform, JPH::Vec3Arg out, JPH::Vec3Arg otherVelocity) {
        if (out.Dot(platform.oneWay) < kOneWayCos) return false;
        const float cameIn = std::max(0.0f, -otherVelocity.Dot(out)) * stepDt_;
        return hit.mPenetrationDepth - cameIn <= kOneWayDepth;
    };
    if ((oneWayA && !solid(*sa, axis, velocity)) || (oneWayB && !solid(*sb, -axis, -velocity))) return JPH::ValidateResult::RejectContact;
    return JPH::ValidateResult::AcceptContact;  // (this one only: other parts of the bodies are asked about too)
}

bool ContactRules::OnContactValidate(const JPH::CharacterVirtual* character, const JPH::CharacterContact& contact) {
    if (seams_.walksOver(*character, contact)) return false;
    if (!anyOneWay_) return true;
    const JPH::Body* body = anyPart_ ? system_.GetBodyLockInterfaceNoLock().TryGetBody(contact.mBodyB) : nullptr;
    const Surface* s = body ? surfaceOf(*body, contact.mSubShapeIDB) : surfaceOf(static_cast<EntityId>(contact.mUserData));
    if (!s || s->oneWay == JPH::Vec3::sZero()) return true;
    // a character is swept along its path, so it is never deep in what it lands on
    return contact.mContactNormal.Dot(s->oneWay) >= kOneWayCos && contact.mDistance >= -kOneWayDepth;
}

// ---------------------------------------------------------------- who touches whom

void ContactRules::setReporting(EntityId e, bool on) {
    if (on) reporting_.insert(e);
    else if (!reporting_.empty()) reporting_.erase(e);
}

void ContactRules::OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) {
    applySurfaces(a, b, manifold, settings);
    pairs_.OnContactAdded(a, b, manifold, settings);
    if (!reporting_.empty()) record(a, b, manifold, settings);
}
void ContactRules::OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) {
    applySurfaces(a, b, manifold, settings);
    pairs_.OnContactPersisted(a, b, manifold, settings);
    if (!reporting_.empty()) record(a, b, manifold, settings);
}

void ContactRules::record(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, const JPH::ContactSettings& settings) {
    const EntityId ea = entityOf(a), eb = entityOf(b);
    if (ea == eb || (!reporting_.count(ea) && !reporting_.count(eb))) return;
    if (touching_.count(ea < eb ? Pair{ea, eb} : Pair{eb, ea})) return;  // known already
    const JPH::RVec3 point = manifold.GetWorldSpaceContactPointOn1(0);
    // before the contact pushes back: how fast they come together
    const float speed = (a.GetPointVelocity(point) - b.GetPointVelocity(point)).Dot(manifold.mWorldSpaceNormal);
    // Jolt sees contacts a little before bodies touch: not one that this step will not bring together
    if (manifold.mPenetrationDepth + std::max(0.0f, speed) * stepDt_ < -1.0e-3f) return;
    Touch t{};
    t.point = fromJolt(point);
    t.normal = fromJolt(manifold.mWorldSpaceNormal);
    t.speed = std::max(0.0f, speed);
    if (a.IsDynamic() || b.IsDynamic()) {
        JPH::CollisionEstimationResult result;
        JPH::EstimateCollisionResponse(a, b, manifold, result, settings, system_.GetPhysicsSettings().mMinVelocityForRestitution, 5);
        for (const float impulse : result.mContactImpulse) t.impulse += impulse;
    }
    t.a = ea, t.b = eb, t.bodyA = a.GetID(), t.bodyB = b.GetID();
    if (t.a > t.b) {
        std::swap(t.a, t.b);
        std::swap(t.bodyA, t.bodyB);
        t.normal = t.normal * -1.0f;
    }
    std::lock_guard lock(mutex_);
    touches_.push_back(t);
}

void ContactRules::collect(std::vector<CollisionStarted>& started, std::vector<CollisionEnded>& ended) {
    started.clear();
    ended.clear();
    if (touching_.empty() && touches_.empty()) return;
    // one for each pair, the hardest hit: which thread saw what first does not matter
    std::sort(touches_.begin(), touches_.end(), [](const Touch& x, const Touch& y) {
        return std::tie(x.a, x.b, y.speed, y.impulse, x.point.x, x.point.y, x.point.z) < std::tie(y.a, y.b, x.speed, x.impulse, y.point.x, y.point.y, y.point.z);
    });
    touches_.erase(std::unique(touches_.begin(), touches_.end(), [](const Touch& x, const Touch& y) { return x.a == y.a && x.b == y.b; }), touches_.end());

    const JPH::BodyInterface& bodies = system_.GetBodyInterfaceNoLock();
    for (auto it = touching_.begin(); it != touching_.end();) {
        Touching& t = it->second;
        const Pair pair = it->first;
        bool together = bodies.IsAdded(t.bodyA) && bodies.IsAdded(t.bodyB);
        // two bodies that sleep still touch, though Jolt forgets it
        together = together && (system_.WereBodiesInContact(t.bodyA, t.bodyB) || (!bodies.IsActive(t.bodyA) && !bodies.IsActive(t.bodyB)));
        if (together) {
            ++it;
            continue;
        }
        if (t.toldA) ended.push_back({pair.first, pair.second});
        if (t.toldB) ended.push_back({pair.second, pair.first});
        it = touching_.erase(it);
    }
    for (const Touch& t : touches_) {
        Touching now{t.bodyA, t.bodyB, reporting_.count(t.a) != 0, reporting_.count(t.b) != 0};
        if (now.toldA) started.push_back({t.a, t.b, t.point, t.normal * -1.0f, t.speed, t.impulse});
        if (now.toldB) started.push_back({t.b, t.a, t.point, t.normal, t.speed, t.impulse});
        touching_.emplace(Pair{t.a, t.b}, now);
    }
    touches_.clear();
    const auto order = [](const auto& x, const auto& y) { return std::tie(x.entity, x.other) < std::tie(y.entity, y.other); };
    std::sort(ended.begin(), ended.end(), order);
    std::sort(started.begin(), started.end(), order);
}

}  // namespace me::physics
