#include "SoftBodySimulation.h"

#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/SoftBody/SoftBodyContactListener.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <unordered_map>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/core/Performance.h"

namespace me {

namespace {

// User data of the capsules of a wearer: this bit and the soft body's entity.
constexpr uint64_t kWearerBit = uint64_t{1} << 63;
// Clients: how far around a soft body the world is mirrored (m), on top of how far its particles get in a step.
constexpr float kMirrorMargin = 0.25f;

JPH::Vec3 toJ(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::RVec3 toJR(const WorldPosition& v) { return JPH::RVec3(JPH::Real(v.exactX()), JPH::Real(v.exactY()), JPH::Real(v.exactZ())); }
JPH::Quat toJ(const Quat& q) {
    const Quat n = me::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
Vec3 fromJ(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
#ifdef JPH_DOUBLE_PRECISION
WorldPosition fromJ(JPH::RVec3Arg v) { return WorldPosition::at(v.GetX(), v.GetY(), v.GetZ()); }
#endif
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

template <class T>
uint64_t hashOf(const T* data, size_t count) {
    return fnv1a64(std::string_view(reinterpret_cast<const char*>(data), count * sizeof(T)));
}

// "How much it gives" (SoftBodyTuning) as XPBD's compliance: seven orders of magnitude from 0 to 1, for a particle of 1 kg,
// so that a finer cloth or a heavier one behaves the same. Never 0: with more than about 40 iterations
// a surface without any give trembles for ever (measured on the built-in sphere: it stops from 5e-8 on).
float compliance(float gives, float inverseMass) {
    if (!(gives > 0.0f)) return inverseMass * 5e-8f;
    return inverseMass * 1e-7f * std::pow(10.0f, 7.0f * gives);
}

// Which bodies a soft body touches: not those its entity ignores, not its wearer when that has capsules of its own
// here, and such capsules only for the soft body they were made for.
class Contacts final : public JPH::SoftBodyContactListener {
public:
    struct Worn {
        EntityId wearer = kInvalidEntity;
        bool capsules = false;
    };
    JPH::SoftBodyValidateResult OnSoftBodyContactValidate(const JPH::Body& soft, const JPH::Body& other, JPH::SoftBodyContactSettings&) override {
        const auto accept = [](bool yes) { return yes ? JPH::SoftBodyValidateResult::AcceptContact : JPH::SoftBodyValidateResult::RejectContact; };
        const auto e = static_cast<EntityId>(soft.GetUserData());
        const uint64_t data = other.GetUserData();
        if (data & kWearerBit) return accept(static_cast<EntityId>(data & ~kWearerBit) == e);
        const auto o = static_cast<EntityId>(data);
        if (o == e) return accept(false);
        if (const auto it = worn.find(e); it != worn.end() && it->second.capsules && it->second.wearer == o) return accept(false);
        return accept(!passThrough || !passThrough(e, o));
    }
    std::unordered_map<EntityId, Worn> worn;  // changed only between steps
    std::function<bool(EntityId, EntityId)> passThrough;
};

class SoftBodySimulation final : public SoftBodies, public JPH::PhysicsStepListener {
public:
    explicit SoftBodySimulation(SoftBodyHost host) : host_(std::move(host)) { contacts_.passThrough = host_.passThrough; }

    ~SoftBodySimulation() override {
        for (auto& [e, rec] : bodies_) destroy(rec);
        for (auto& [id, m] : mirrors_) removeBody(m.copy);
        if (host_.server && active_) active_->SetSoftBodyContactListener(nullptr);
        if (active_) active_->RemoveStepListener(this);
    }

    // ---------------------------------------------------------------- making them

    bool put(EntityId e, const SoftBodyDesc& desc, const WorldPosition& position, Quat rotation) override {
        if (!desc.shape || desc.shape->particles.empty() || !finite(position)) {
            remove(e);
            return false;
        }
        const uint64_t key = settingsKey(desc);
        auto it = bodies_.find(e);
        if (it != bodies_.end() && it->second.key == key) {
            it->second.wearer = desc.wearer;
            contacts_.worn[e].wearer = desc.wearer;
            tune(it->second, desc.tuning);
            return true;
        }
        JPH::PhysicsSystem& world = system();
        JPH::RefConst<JPH::SoftBodySharedSettings> settings = settingsFor(desc, key);
        const SoftBodyTuning& t = desc.tuning;
        JPH::SoftBodyCreationSettings s(settings, toJR(position), toJ(rotation), host_.movingLayer(t.layer));
        s.mUserData = e;
        s.mNumIterations = std::max(1u, t.iterations);
        s.mLinearDamping = std::max(0.0f, t.damping);
        s.mFriction = std::max(0.0f, t.friction);
        s.mRestitution = std::max(0.0f, t.restitution);
        s.mGravityFactor = t.gravityScale;
        s.mVertexRadius = std::max(0.0f, t.thickness);
        s.mFacesDoubleSided = !t.closed;
        // a straight rope has no moment of inertia about its length: turned, Jolt cannot find its axes (an assertion in Debug)
        s.mMakeRotationIdentity = !desc.shape->triangles.empty();
        JPH::Body* body = world.GetBodyInterface().CreateSoftBody(s);
        if (!body) {
            logError("soft bodies: body limit reached, entity {} has none", e);
            remove(e);
            return false;
        }
        Rec rec;
        rec.key = key;
        rec.shape = desc.shape;
        rec.held = desc.held;
        rec.wearer = desc.wearer;
        rec.closed = t.closed;
        rec.rest.reserve(desc.shape->particles.size());
        for (const Vec3& p : desc.shape->particles) {
            rec.rest.push_back(scaled(p, desc.scale));
        }
        rec.share = massShares(*desc.shape, desc.scale);
        rec.restCenter = centerOf(rec, rec.rest);
        rec.scale = desc.scale;
        rec.volume = settingsVolume(*settings);
        for (size_t i = 0; i + 2 < desc.shape->triangles.size(); i += 3) {
            const Vec3 a = rec.rest[desc.shape->triangles[i]], b = rec.rest[desc.shape->triangles[i + 1]], c = rec.rest[desc.shape->triangles[i + 2]];
            rec.area += 0.5f * std::sqrt(lengthSq(cross(b - a, c - a)));
        }
        if (!desc.shape->triangles.empty()) rec.edge = std::sqrt(rec.area / static_cast<float>(desc.shape->triangles.size() / 3));
        rec.fit = me::normalize(rotation);
        rec.id = body->GetID();
        if (it != bodies_.end()) {
            // changed while it moves: the new one goes on from the old one's state
            Rec& old = it->second;
            if (old.rest.size() == rec.rest.size()) {
                std::vector<WorldPosition> p;
                std::vector<Vec3> v;
                positions(e, p);
                velocities(e, v);
                if (p.size() == rec.rest.size()) {
                    write(*body, p, &v);
                    rec.fit = old.fit;
                }
            }
            rec.capsules = std::move(old.capsules);
            old.capsules.clear();
            destroy(old);
            bodies_.erase(it);
        }
        refreshBounds(rec);
        world.GetBodyInterface().AddBody(rec.id, JPH::EActivation::Activate);
        contacts_.worn[e] = {desc.wearer, !rec.capsules.empty()};
        Rec& made = bodies_.emplace(e, std::move(rec)).first->second;
        tune(made, t);
        return true;
    }

    void remove(EntityId e) override {
        const auto it = bodies_.find(e);
        if (it == bodies_.end()) return;
        destroy(it->second);
        bodies_.erase(it);
        contacts_.worn.erase(e);
    }
    bool has(EntityId e) const override { return bodies_.count(e) != 0; }
    size_t count() const override { return bodies_.size(); }

    // ---------------------------------------------------------------- particles

    bool positions(EntityId e, std::vector<WorldPosition>& out) const override {
        const Rec* rec = find(e);
        const JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body) return false;
        const JPH::RMat44 com = body->GetCenterOfMassTransform();
        const auto& vertices = motion(*body).GetVertices();
        out.resize(rec->rest.size());
        for (size_t i = 0; i < out.size(); ++i) out[i] = fromJ(com * vertices[i].mPosition);
        return true;
    }
    bool velocities(EntityId e, std::vector<Vec3>& out) const override {
        const Rec* rec = find(e);
        const JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body) return false;
        const auto& vertices = motion(*body).GetVertices();
        out.resize(rec->rest.size());
        for (size_t i = 0; i < out.size(); ++i) out[i] = fromJ(body->GetRotation() * vertices[i].mVelocity);
        return true;
    }
    bool masses(EntityId e, std::vector<float>& out) const override {
        const Rec* rec = find(e);
        const JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body) return false;
        const auto& vertices = motion(*body).GetVertices();
        out.resize(rec->rest.size());
        for (size_t i = 0; i < out.size(); ++i) out[i] = vertices[i].mInvMass > 0.0f ? 1.0f / vertices[i].mInvMass : 0.0f;
        return true;
    }
    void place(EntityId e, std::span<const WorldPosition> positions) override {
        Rec* rec = find(e);
        if (!rec || positions.size() != rec->rest.size()) return;
        for (const WorldPosition& p : positions)
            if (!finite(p)) return;
        // (Jolt keeps a body where its particles are: moved there first, so that they stay small numbers around it)
        Vec3 center{};  // from the first one
        for (const WorldPosition& p : positions) center = center + (p - positions[0]) * (1.0f / static_cast<float>(positions.size()));
        bi().SetPosition(rec->id, toJR(positions[0] + center), JPH::EActivation::Activate);
        if (JPH::Body* body = bodyOf(*rec)) write(*body, positions, nullptr);
        refreshBounds(*rec);
    }
    void addVelocities(EntityId e, std::span<const Vec3> add) override {
        Rec* rec = find(e);
        JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body || add.size() != rec->rest.size()) return;
        const JPH::Quat inverse = body->GetRotation().Conjugated();
        auto& vertices = motion(*body).GetVertices();
        bool any = false;
        for (size_t i = 0; i < add.size(); ++i) {
            if (vertices[i].mInvMass <= 0.0f || !finite(add[i])) continue;
            vertices[i].mVelocity += inverse * toJ(add[i]);
            any |= lengthSq(add[i]) > 1e-8f;
        }
        if (any) wake(*rec);
    }
    void hold(EntityId e, std::span<const WorldPosition> targets, float dt) override {
        Rec* rec = find(e);
        JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body || targets.size() != rec->rest.size() || rec->held.size() != rec->rest.size() || dt <= 0.0f) return;
        const JPH::RMat44 inverse = body->GetInverseCenterOfMassTransform();
        auto& vertices = motion(*body).GetVertices();
        bool moves = false;
        for (size_t i = 0; i < targets.size(); ++i) {
            if (!rec->held[i] || !finite(targets[i])) continue;
            const JPH::Vec3 way = JPH::Vec3(inverse * toJR(targets[i])) - vertices[i].mPosition;
            const bool there = way.LengthSq() < 1e-10f;
            vertices[i].mVelocity = there ? JPH::Vec3::sZero() : way / dt;
            moves |= !there;
        }
        if (moves) wake(*rec);
    }
    void pose(EntityId e, std::span<const float> matrices, const WorldPosition& position, Quat rotation, bool snap) override {
        Rec* rec = find(e);
        JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body || !rec->shape->skinned() || matrices.size() < size_t{rec->shape->boneCount} * 12) return;
        // palettes are model space x inverse bind, before the entity's scale; the particles have it already
        auto safe = [](float s) { return std::abs(s) < 1e-6f ? 1e-6f : s; };
        const JPH::Vec3 scale(safe(rec->scale.x), safe(rec->scale.y), safe(rec->scale.z));
        const JPH::Mat44 toBody = (body->GetInverseCenterOfMassTransform() * JPH::RMat44::sRotationTranslation(toJ(rotation), toJR(position))).ToMat44() *
                                  JPH::Mat44::sScale(scale);
        const JPH::Mat44 unscale = JPH::Mat44::sScale(scale.Reciprocal());
        joints_.resize(rec->shape->boneCount);
        for (size_t b = 0; b < joints_.size(); ++b) {
            const float* m = matrices.data() + b * 12;
            const JPH::Mat44 bone(JPH::Vec4(m[0], m[4], m[8], 0), JPH::Vec4(m[1], m[5], m[9], 0), JPH::Vec4(m[2], m[6], m[10], 0), JPH::Vec4(m[3], m[7], m[11], 1));
            joints_[b] = toBody * bone * unscale;
        }
        // (a pose that did not change does not keep a cape awake)
        const uint64_t hash = hashOf(joints_.data(), joints_.size());
        const bool still = hash == rec->poseHash;
        rec->poseHash = hash;
        motion(*body).SkinVertices(body->GetCenterOfMassTransform(), joints_.data(), static_cast<unsigned>(joints_.size()), snap || !rec->posed, temp());
        rec->posed = true;
        if (snap) refreshBounds(*rec);
        if (!still) wake(*rec);
    }
    void setWearerCapsules(EntityId e, std::span<const SoftBodyCapsule> capsules) override {
        Rec* rec = find(e);
        if (!rec || host_.server) return;  // (the server poses nothing)
        contacts_.worn[e] = {rec->wearer, !capsules.empty()};
        while (rec->capsules.size() > capsules.size()) {
            removeBody(rec->capsules.back().id);
            rec->capsules.pop_back();
        }
        for (size_t i = 0; i < capsules.size(); ++i) {
            const SoftBodyCapsule& c = capsules[i];
            const Vec3 along = c.b - c.a;
            const float length = std::sqrt(lengthSq(along)), radius = std::max(c.radius, 0.005f);
            const JPH::Quat rotation = length > 1e-5f ? JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), toJ(along * (1.0f / length))) : JPH::Quat::sIdentity();
            const JPH::RVec3 center = toJR(c.a + along * 0.5f);
            // bones are rigid but for a rounding error: the shape stays while it is the same to a tenth of a millimeter
            if (i < rec->capsules.size() && (std::abs(rec->capsules[i].length - length) > 1e-4f || std::abs(rec->capsules[i].radius - radius) > 1e-4f)) {
                bi().SetShape(rec->capsules[i].id, capsuleShape(length, radius), false, JPH::EActivation::DontActivate);
                rec->capsules[i].length = length;
                rec->capsules[i].radius = radius;
            }
            if (i < rec->capsules.size()) {
                bi().SetPositionAndRotationWhenChanged(rec->capsules[i].id, center, rotation, JPH::EActivation::DontActivate);
                continue;
            }
            JPH::BodyCreationSettings s(capsuleShape(length, radius), center, rotation, JPH::EMotionType::Kinematic, layerTouching(*rec));
            s.mUserData = kWearerBit | e;
            JPH::Body* body = bi().CreateBody(s);
            if (!body) return;
            bi().AddBody(body->GetID(), JPH::EActivation::DontActivate);
            rec->capsules.push_back({body->GetID(), length, radius});
        }
    }

    // ---------------------------------------------------------------- as a whole

    bool placement(EntityId e, WorldPosition& position, Quat& rotation) override {
        Rec* rec = find(e);
        if (!rec || !positions(e, scratch_)) return false;
        fit(*rec, scratch_, position, rotation);
        return true;
    }
    void moveTowards(EntityId e, const WorldPosition& position, Quat rotation, float share) override {
        Rec* rec = find(e);
        if (!rec || !positions(e, scratch_) || !finite(position)) return;
        WorldPosition at;
        Quat turned;
        fit(*rec, scratch_, at, turned);
        const Quat wanted = me::normalize(rotation);
        // near enough: a copy that is pulled at for ever, against its friction, never sleeps
        const bool stays = lengthSq(position - rec->target) < 1e-8f && std::abs(dot(wanted, rec->targetTurn)) > 0.999999f;
        rec->stays = stays ? std::min(rec->stays + 1u, 1000u) : 0u;
        rec->target = position;
        rec->targetTurn = wanted;
        const float slack = rec->stays > 60 ? 0.05f : 0.001f, angle = 2.0f * slack;  // m, radians
        if (lengthSq(position - at) < slack * slack && std::abs(dot(turned, wanted)) > std::cos(0.5f * angle)) return;
        share = std::clamp(share, 0.0f, 1.0f);
        const Quat inverse = conjugate(turned);
        JPH::Body* body = bodyOf(*rec);
        if (!body) return;
        const JPH::RMat44 toBody = body->GetInverseCenterOfMassTransform();
        const Quat turn = me::normalize(wanted * inverse);
        auto& vertices = motion(*body).GetVertices();
        for (size_t i = 0; i < vertices.size(); ++i) {
            if (i < rec->held.size() && rec->held[i]) continue;
            const WorldPosition p = fromJ(body->GetCenterOfMassTransform() * vertices[i].mPosition);
            const WorldPosition moved = position + rotate(turn, p - at);
            vertices[i].mPosition = JPH::Vec3(toBody * toJR(p + (moved - p) * share));
        }
        refreshBounds(*rec);
        wake(*rec);
    }
    void addImpulse(EntityId e, Vec3 impulse) override {
        Rec* rec = find(e);
        JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body || !finite(impulse)) return;
        auto& vertices = motion(*body).GetVertices();
        float mass = 0.0f;
        for (const auto& v : vertices)
            if (v.mInvMass > 0.0f) mass += 1.0f / v.mInvMass;
        if (mass <= 0.0f) return;
        const JPH::Vec3 dv = body->GetRotation().Conjugated() * toJ(impulse) / mass;
        for (auto& v : vertices)
            if (v.mInvMass > 0.0f) v.mVelocity += dv;
        wake(*rec);
    }
    bool bounds(EntityId e, WorldPosition& min, WorldPosition& max) const override {
        const Rec* rec = find(e);
        const JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        if (!body) return false;
        const JPH::AABox box = motion(*body).GetLocalBounds().Transformed(JPH::Mat44::sRotation(body->GetRotation()));
        const WorldPosition center = fromJ(body->GetCenterOfMassPosition());
        min = center + fromJ(box.mMin);
        max = center + fromJ(box.mMax);
        return true;
    }
    bool sleeping(EntityId e) const override {
        const Rec* rec = find(e);
        const JPH::Body* body = rec ? bodyOf(*rec) : nullptr;
        return body && !body->IsActive();
    }

    // ---------------------------------------------------------------- clients

    void step(float dt) override {
        if (host_.server || bodies_.empty() || dt <= 0.0f) return;
        static const perf::MetricId simulate = perf::metric("Physics: soft bodies", perf::Unit::Milliseconds, perf::Kind::Time, "Physics");
        perf::Measure measure(simulate);
        mirror(dt);
        const JPH::EPhysicsUpdateError err = system().Update(dt, 1, &temp(), host_.jobs);
        if (err != JPH::EPhysicsUpdateError::None) logWarn("soft bodies: update error {}", static_cast<int>(err));
    }
    size_t mirrored() const override { return mirrors_.size(); }

private:
    struct Capsule {
        JPH::BodyID id;
        float length = 0.0f, radius = 0.0f;
    };
    struct Rec {
        JPH::BodyID id;
        uint64_t key = 0;
        std::shared_ptr<const SoftBodyShape> shape;
        std::vector<Vec3> rest;  // with the entity's scale
        std::vector<float> share;  // the mass of each particle against the average
        Vec3 restCenter;
        Vec3 scale{1, 1, 1};
        std::vector<uint8_t> held;
        EntityId wearer = kInvalidEntity;
        std::vector<Capsule> capsules;
        float volume = 0.0f;
        float area = 0.0f, edge = 0.0f;  // m², m between neighbours
        float firmness = 0.0f, wobble = -1.0f;  // as in SoftBodyTuning
        bool closed = false;
        bool posed = false;  // SkinVertices was called
        uint64_t poseHash = 0;
        Quat fit;            // the rotation placement() found last: where it starts looking
        WorldPosition target;                  // of moveTowards, and for how many steps it is the same
        Quat targetTurn;
        uint32_t stays = 0;
    };
    struct Mirror {
        JPH::BodyID copy;
        JPH::RefConst<JPH::Shape> shape;
        bool seen = false;
    };

    // Clients: the soft bodies' own world, made with the first one. Servers: the map's.
    JPH::PhysicsSystem& system() {
        if (active_) return *active_;
        if (host_.server) {
            active_ = host_.system;
        } else {
            own_ = std::make_unique<JPH::PhysicsSystem>();
            own_->Init(host_.maxBodies, 0, host_.maxBodies, host_.maxBodies, *host_.broadPhaseLayers, *host_.objectVsBroadPhase, *host_.pairs);
            own_->SetGravity(host_.system->GetGravity());
            active_ = own_.get();
        }
        active_->SetSoftBodyContactListener(&contacts_);
        active_->AddStepListener(this);
        return *active_;
    }
    JPH::BodyInterface& bi() { return system().GetBodyInterface(); }
    JPH::TempAllocator& temp() {
        // (falls back to the heap: a scene with many or very fine soft bodies needs no setting)
        if (!temp_) temp_ = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(1024 * 1024);
        return *temp_;
    }

    Rec* find(EntityId e) {
        const auto it = bodies_.find(e);
        return it != bodies_.end() ? &it->second : nullptr;
    }
    const Rec* find(EntityId e) const {
        const auto it = bodies_.find(e);
        return it != bodies_.end() ? &it->second : nullptr;
    }
    // Nobody steps while these are used (between steps, on the world's thread): no locks.
    JPH::Body* bodyOf(const Rec& rec) const { return active_ ? active_->GetBodyLockInterfaceNoLock().TryGetBody(rec.id) : nullptr; }
    static JPH::SoftBodyMotionProperties& motion(JPH::Body& body) { return *static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties()); }
    static const JPH::SoftBodyMotionProperties& motion(const JPH::Body& body) {
        return *static_cast<const JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
    }
    void wake(const Rec& rec) {
        if (bi().IsAdded(rec.id)) bi().ActivateBody(rec.id);
    }
    void removeBody(JPH::BodyID id) {
        bi().RemoveBody(id);
        bi().DestroyBody(id);
    }
    void destroy(Rec& rec) {
        for (const Capsule& c : rec.capsules) removeBody(c.id);
        rec.capsules.clear();
        removeBody(rec.id);
    }

    static Vec3 scaled(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }

    static JPH::RefConst<JPH::Shape> capsuleShape(float length, float radius) {
        if (length < 1e-3f) return new JPH::SphereShape(radius);
        return new JPH::CapsuleShape(0.5f * length, radius);
    }

    // At the start of every step of the physics, of which a tick of the server may have several.
    void OnStep(const JPH::PhysicsStepListenerContext& context) override {
        const float dt = context.mDeltaTime;
        for (auto& [e, rec] : bodies_) {
            JPH::Body* body = rec.firmness > 0.0f || rec.wobble >= 0.0f ? bodyOf(rec) : nullptr;
            if (!body || !body->IsActive()) continue;
            // as strong as a spring whatever the rate, so that a body sags as much on the server as on a client
            const float steps = 60.0f * dt, firm = rec.firmness * steps;
            if (firm > 0.0f) restore(e, rec, *body, std::min(firm * firm, 1.0f), dt);
            if (rec.wobble >= 0.0f) calm(*body, rec.wobble > 0.0f ? 1.0f - std::exp(-3.0f * dt / rec.wobble) : 1.0f);
        }
    }
    // Takes `share` (0..1) of the speeds of its particles against each other: how it wobbles, not how it flies and turns.
    static void calm(JPH::Body& body, float share) {
        auto& vertices = motion(body).GetVertices();
        // the motion of a rigid body with the same momentum and angular momentum
        float mass = 0.0f;
        JPH::Vec3 center = JPH::Vec3::sZero(), velocity = JPH::Vec3::sZero();
        for (const auto& v : vertices) {
            if (v.mInvMass <= 0.0f) return;  // (held: what holds it is what it moves with)
            const float m = 1.0f / v.mInvMass;
            mass += m;
            center += v.mPosition * m;
            velocity += v.mVelocity * m;
        }
        center /= mass;
        velocity /= mass;
        JPH::Vec3 momentum = JPH::Vec3::sZero();
        JPH::Mat44 inertia = JPH::Mat44::sZero();
        for (const auto& v : vertices) {
            const float m = 1.0f / v.mInvMass;
            const JPH::Vec3 r = v.mPosition - center;
            momentum += r.Cross(v.mVelocity) * m;
            const JPH::Mat44 spin = JPH::Mat44::sCrossProduct(r);
            inertia += (spin * spin.Transposed3x3()) * m;
        }
        inertia.SetColumn4(3, JPH::Vec4(0, 0, 0, 1));
        JPH::Mat44 inverse;
        JPH::Vec3 turning = JPH::Vec3::sZero();
        if (inverse.SetInversed3x3(inertia)) turning = inverse.Multiply3x3(momentum);
        for (auto& v : vertices) v.mVelocity += (velocity + turning.Cross(v.mPosition - center) - v.mVelocity) * share;
    }
    // Pulls its particles towards its shape at rest where it is now: `share` 1 = there in one step of `dt`. Shape matching
    // (Mueller et al., "Meshless Deformations Based on Shape Matching"): stable however firm it is.
    void restore(EntityId e, Rec& rec, JPH::Body& body, float share, float dt) {
        if (!positions(e, scratch_)) return;
        WorldPosition at;
        Quat turned;
        fit(rec, scratch_, at, turned);
        const float rate = share / dt;
        const JPH::Quat inverse = body.GetRotation().Conjugated();
        auto& vertices = motion(body).GetVertices();
        for (size_t i = 0; i < rec.rest.size(); ++i)
            if (vertices[i].mInvMass > 0.0f) vertices[i].mVelocity += inverse * toJ((at + rotate(turned, rec.rest[i]) - scratch_[i]) * rate);
    }

    // What can change without making the body again.
    void tune(Rec& rec, const SoftBodyTuning& t) {
        JPH::Body* body = bodyOf(rec);
        if (!body) return;
        auto& m = motion(*body);
        m.SetNumIterations(std::max({1u, t.iterations, iterationsFor(rec, t)}));
        m.SetLinearDamping(std::max(0.0f, t.damping));
        m.SetGravityFactor(t.gravityScale);
        m.SetVertexRadius(std::max(0.0f, t.thickness));
        // Jolt wants n R T, the pressure times the volume
        const float pressure = std::max(0.0f, t.pressure) * rec.volume;
        if (pressure != m.GetPressure()) {
            m.SetPressure(pressure);
            wake(rec);
        }
        const float firmness = std::clamp(t.firmness, 0.0f, 1.0f);
        if (firmness != rec.firmness) wake(rec);
        rec.firmness = firmness;
        rec.wobble = t.wobble;
        body->SetFriction(std::max(0.0f, t.friction));
        body->SetRestitution(std::max(0.0f, t.restitution));
        const JPH::ObjectLayer layer = host_.movingLayer(t.layer);
        if (body->GetObjectLayer() != layer) {
            bi().SetObjectLayer(rec.id, layer);
            for (const Capsule& c : rec.capsules) bi().SetObjectLayer(c.id, layerTouching(rec));
        }
    }
    // Pressure throws the light particles of a balloon far between two iterations, more than its skin can hold: as many iterations
    // as keep that to a small part of the way between neighbours.
    static uint32_t iterationsFor(const Rec& rec, const SoftBodyTuning& t) {
        if (!(t.pressure > 0.0f) || !(rec.edge > 0.0f)) return 0;
        constexpr float kStep = 1.0f / 60.0f, kPart = 0.05f;
        const float acceleration = t.pressure * rec.area / std::max(t.mass, 1e-4f);
        return static_cast<uint32_t>(std::min(std::ceil(kStep * std::sqrt(acceleration / (kPart * rec.edge))), 1000.0f));
    }
    // A layer that the soft body's collides with (Project Settings > Physics > Layers), for what only it touches.
    JPH::ObjectLayer layerTouching(const Rec& rec) {
        const JPH::ObjectLayer own = bi().GetObjectLayer(rec.id);
        for (uint32_t layer = 0; layer < 32; ++layer)
            if (host_.pairs->ShouldCollide(own, host_.movingLayer(layer))) return host_.movingLayer(layer);
        return own;
    }

    static uint64_t settingsKey(const SoftBodyDesc& d) {
        const SoftBodyTuning& t = d.tuning;
        const float values[] = {d.scale.x, d.scale.y, d.scale.z, t.mass, t.stretch, t.shear, t.bend, t.maxStretch, t.closed ? 1.0f : 0.0f};
        uint64_t h = hashCombine(d.shape->id, d.shape->particles.size());
        h = hashCombine(h, hashOf(values, std::size(values)));
        return hashCombine(h, d.held.empty() ? 0 : hashOf(d.held.data(), d.held.size()));
    }

    // The particles and constraints of a description, shared by the bodies made from the same one.
    JPH::RefConst<JPH::SoftBodySharedSettings> settingsFor(const SoftBodyDesc& desc, uint64_t key) {
        if (const auto it = settings_.find(key); it != settings_.end()) return it->second;
        // those no body uses any more
        std::erase_if(settings_, [](const auto& entry) { return entry.second->GetRefCount() == 1; });
        JPH::Ref<JPH::SoftBodySharedSettings> made = build(desc);
        settings_.emplace(key, made);
        return made;
    }

    static float settingsVolume(const JPH::SoftBodySharedSettings& s) {
        float six = 0.0f;
        for (const auto& f : s.mFaces) {
            const JPH::Vec3 a(s.mVertices[f.mVertex[0]].mPosition), b(s.mVertices[f.mVertex[1]].mPosition), c(s.mVertices[f.mVertex[2]].mPosition);
            six += a.Cross(b).Dot(c);
        }
        return std::abs(six) / 6.0f;
    }

    // How much heavier than the average each particle is: by the surface around it, or the poles of a sphere, where its triangles
    // are small, would weigh as much as its middle and it would never lie still. Not less than a tenth: a light one between heavy
    // ones is slow to solve.
    static std::vector<float> massShares(const SoftBodyShape& shape, Vec3 scale) {
        std::vector<float> share(shape.particles.size(), 0.0f);
        float sum = 0.0f;
        for (size_t i = 0; i + 2 < shape.triangles.size(); i += 3) {
            const Vec3 a = scaled(shape.particles[shape.triangles[i]], scale), b = scaled(shape.particles[shape.triangles[i + 1]], scale),
                       c = scaled(shape.particles[shape.triangles[i + 2]], scale);
            const float area = std::sqrt(lengthSq(cross(b - a, c - a)));
            for (size_t k = 0; k < 3; ++k) share[shape.triangles[i + k]] += area;
            sum += 3.0f * area;
        }
        if (!(sum > 0.0f)) return std::vector<float>(shape.particles.size(), 1.0f);
        const float average = sum / static_cast<float>(share.size());
        float total = 0.0f;
        for (float& s : share) total += s = std::max(s / average, 0.1f);
        for (float& s : share) s *= static_cast<float>(share.size()) / total;
        return share;
    }

    static JPH::Ref<JPH::SoftBodySharedSettings> build(const SoftBodyDesc& desc) {
        using Settings = JPH::SoftBodySharedSettings;
        const SoftBodyShape& shape = *desc.shape;
        const SoftBodyTuning& t = desc.tuning;
        const size_t n = shape.particles.size();
        const bool skinned = shape.skinned();
        JPH::Ref<Settings> s = new Settings();
        const float particleMass = std::max(t.mass, 1e-4f) / static_cast<float>(n), inverseMass = 1.0f / particleMass;
        bool anyHeld = false;
        s->mVertices.reserve(n);
        const std::vector<float> share = massShares(shape, desc.scale);
        for (size_t i = 0; i < n; ++i) {
            const JPH::Vec3 p = toJ(scaled(shape.particles[i], desc.scale));
            const bool held = (i < desc.held.size() && desc.held[i]) || (skinned && shape.reach[i] == 0.0f);
            anyHeld |= held;
            JPH::Float3 stored;
            p.StoreFloat3(&stored);
            s->mVertices.push_back(Settings::Vertex(stored, JPH::Float3(0, 0, 0), held ? 0.0f : inverseMass / share[i]));
        }
        for (size_t i = 0; i + 2 < shape.triangles.size(); i += 3) {
            const Settings::Face face(shape.triangles[i], shape.triangles[i + 1], shape.triangles[i + 2]);
            if (!face.IsDegenerate()) s->AddFace(face);
        }
        // a mirrored scale (or a model made inside out) turns the surface: pressure needs it outside out
        float six = 0.0f;
        for (const auto& f : s->mFaces)
            six += JPH::Vec3(s->mVertices[f.mVertex[0]].mPosition).Cross(JPH::Vec3(s->mVertices[f.mVertex[1]].mPosition)).Dot(JPH::Vec3(s->mVertices[f.mVertex[2]].mPosition));
        if (t.closed && six < 0.0f)
            for (auto& f : s->mFaces) std::swap(f.mVertex[1], f.mVertex[2]);

        const bool lra = anyHeld && t.maxStretch > 0.0f;
        Settings::VertexAttributes a;
        a.mCompliance = compliance(t.stretch, inverseMass);
        a.mShearCompliance = t.shear >= 1.0f ? FLT_MAX : compliance(t.shear, inverseMass);
        a.mBendCompliance = t.bend >= 1.0f ? FLT_MAX : compliance(t.bend, inverseMass);
        a.mLRAType = lra ? Settings::ELRAType::GeodesicDistance : Settings::ELRAType::None;
        a.mLRAMaxDistanceMultiplier = t.maxStretch;
        // (not Jolt's dihedral constraints: stiff ones on a closed surface gain energy until it bursts)
        if (!s->mFaces.empty()) s->CreateConstraints(&a, 1, t.bend >= 1.0f ? Settings::EBendType::None : Settings::EBendType::Distance);

        // ropes: pieces, and a spring from each particle to the next but one against bending
        if (!shape.lines.empty()) {
            std::vector<uint32_t> order;  // the particles along the rope
            for (size_t i = 0; i + 1 < shape.lines.size(); i += 2) {
                s->mEdgeConstraints.push_back(Settings::Edge(shape.lines[i], shape.lines[i + 1], a.mCompliance));
                if (order.empty()) order.push_back(shape.lines[i]);
                order.push_back(shape.lines[i + 1]);
            }
            if (a.mBendCompliance != FLT_MAX)
                for (size_t i = 0; i + 2 < order.size(); ++i) s->mEdgeConstraints.push_back(Settings::Edge(order[i], order[i + 2], a.mBendCompliance));
            s->CalculateEdgeLengths();
            if (lra) {  // from the held particle before each one along the rope, or the one after it
                std::vector<float> along(order.size(), 0.0f);
                for (size_t i = 1; i < order.size(); ++i)
                    along[i] = along[i - 1] + (JPH::Vec3(s->mVertices[order[i]].mPosition) - JPH::Vec3(s->mVertices[order[i - 1]].mPosition)).Length();
                for (int direction : {1, -1}) {
                    ptrdiff_t held = -1;
                    for (ptrdiff_t k = 0; k < static_cast<ptrdiff_t>(order.size()); ++k) {
                        const size_t i = static_cast<size_t>(direction > 0 ? k : static_cast<ptrdiff_t>(order.size()) - 1 - k);
                        if (s->mVertices[order[i]].mInvMass == 0.0f) held = static_cast<ptrdiff_t>(i);
                        else if (held >= 0)
                            s->mLRAConstraints.push_back(Settings::LRA(order[static_cast<size_t>(held)], order[i], t.maxStretch * std::abs(along[i] - along[static_cast<size_t>(held)])));
                    }
                }
            }
        }

        if (skinned) {
            s->mInvBindMatrices.reserve(shape.boneCount);
            for (uint32_t b = 0; b < shape.boneCount; ++b) s->mInvBindMatrices.push_back(Settings::InvBind(b, JPH::Mat44::sIdentity()));  // (palettes contain it)
            for (uint32_t i = 0; i < n; ++i) {
                Settings::Skinned skin(i, shape.reach[i] < 0.0f ? FLT_MAX : shape.reach[i], FLT_MAX, 40.0f);
                unsigned used = 0;
                for (int k = 0; k < 4; ++k)
                    if (shape.skin[i].weights[k] > 0.0f && shape.skin[i].joints[k] < shape.boneCount)
                        skin.mWeights[used++] = Settings::SkinWeight(shape.skin[i].joints[k], shape.skin[i].weights[k]);
                skin.NormalizeWeights();
                s->mSkinnedConstraints.push_back(skin);
            }
            s->CalculateSkinnedConstraintNormals();
        }
        s->Optimize();
        return s;
    }

    // World positions (and speeds) into the body's own space.
    static void write(JPH::Body& body, std::span<const WorldPosition> positions, const std::vector<Vec3>* velocities) {
        const JPH::RMat44 inverse = body.GetInverseCenterOfMassTransform();
        auto& vertices = motion(body).GetVertices();
        for (size_t i = 0; i < positions.size() && i < vertices.size(); ++i) {
            auto& v = vertices[i];
            v.mPreviousPosition = v.mPosition = JPH::Vec3(inverse * toJR(positions[i]));
            v.mVelocity = velocities && i < velocities->size() && v.mInvMass > 0.0f ? inverse.Multiply3x3(toJ((*velocities)[i])) : JPH::Vec3::sZero();
        }
    }
    // After particles were moved by hand: Jolt looks for what they touch around the bounds of the last step.
    void refreshBounds(Rec& rec) {
        JPH::Body* body = bodyOf(rec);
        if (!body) return;
        auto& m = motion(*body);
        JPH::AABox box;
        for (const auto& v : m.GetVertices()) box.Encapsulate(v.mPosition);
        const_cast<JPH::AABox&>(m.GetLocalBounds()) = box;
        bi().NotifyShapeChanged(rec.id, JPH::Vec3::sZero(), false, JPH::EActivation::DontActivate);  // (its place in the broad phase)
    }

    static Vec3 centerOf(const Rec& rec, const std::vector<Vec3>& points) {
        Vec3 sum{};
        for (size_t i = 0; i < points.size(); ++i) sum = sum + points[i] * rec.share[i];
        return sum * (1.0f / static_cast<float>(points.size()));
    }
    // The rotation and position that take the rest shape closest to `now` (shape matching: Mueller et al., "A Robust
    // Method to Extract the Rotational Part of Deformations"), starting from the last one found.
    void fit(Rec& rec, const std::vector<WorldPosition>& world, WorldPosition& position, Quat& rotation) {
        near_.resize(world.size());
        for (size_t i = 0; i < world.size(); ++i) near_[i] = world[i] - world[0];
        const std::vector<Vec3>& now = near_;
        const Vec3 center = centerOf(rec, now);
        Vec3 columns[3];  // sum of mass * (now - center) * (rest - restCenter)^T
        for (size_t i = 0; i < now.size(); ++i) {
            const Vec3 p = (now[i] - center) * rec.share[i], r = rec.rest[i] - rec.restCenter;
            columns[0] = columns[0] + p * r.x;
            columns[1] = columns[1] + p * r.y;
            columns[2] = columns[2] + p * r.z;
        }
        Quat q = rec.fit;
        for (int i = 0; i < 24; ++i) {
            const Vec3 x = rotate(q, Vec3{1, 0, 0}), y = rotate(q, Vec3{0, 1, 0}), z = rotate(q, Vec3{0, 0, 1});
            const Vec3 omega = (cross(x, columns[0]) + cross(y, columns[1]) + cross(z, columns[2])) *
                               (1.0f / (std::abs(dot(x, columns[0]) + dot(y, columns[1]) + dot(z, columns[2])) + 1e-9f));
            const float angle = std::sqrt(lengthSq(omega));
            if (!(angle > 1e-5f)) break;
            const float half = 0.5f * angle, sine = std::sin(half) / angle;
            q = me::normalize(Quat{omega.x * sine, omega.y * sine, omega.z * sine, std::cos(half)} * q);
        }
        rec.fit = q;
        rotation = q;
        position = world[0] + (center - rotate(q, rec.restCenter));
    }

    // Clients: the bodies of the physics world near a soft body, as they are now. The shapes are shared.
    void mirror(float dt) {
        for (auto& [id, m] : mirrors_) m.seen = false;
        const JPH::PhysicsSystem& from = *host_.system;
        const JPH::BodyLockInterface& locks = from.GetBodyLockInterfaceNoLock();
        for (const auto& [e, rec] : bodies_) {
            const JPH::Body* soft = bodyOf(rec);
            if (!soft) continue;
            const auto& m = motion(*soft);
            JPH::AABox box = m.GetLocalBounds();
            float fastest = 0.0f;
            for (const auto& v : m.GetVertices()) fastest = std::max(fastest, v.mVelocity.LengthSq());
            box.ExpandBy(JPH::Vec3::sReplicate(kMirrorMargin + m.GetVertexRadius() + 2.0f * dt * std::sqrt(fastest)));
            const JPH::AABox world = box.Transformed(soft->GetCenterOfMassTransform());
            const auto reading = host_.ground ? host_.ground(world) : physics::GroundBodies::Reading{};
            found_.clear();
            struct Collect final : JPH::CollideShapeBodyCollector {
                explicit Collect(std::vector<JPH::BodyID>& o) : out(o) {}
                void AddHit(const JPH::BodyID& id) override { out.push_back(id); }
                std::vector<JPH::BodyID>& out;
            } collect(found_);
            from.GetBroadPhaseQuery().CollideAABox(world, collect, from.GetDefaultBroadPhaseLayerFilter(soft->GetObjectLayer()),
                                                   from.GetDefaultLayerFilter(soft->GetObjectLayer()));
            for (const JPH::BodyID& id : found_)
                if (const JPH::Body* body = locks.TryGetBody(id); body && body->IsRigidBody())
                    mirrorBody(id.GetIndexAndSequenceNumber(), *body->GetShape(), body->GetPosition(), body->GetRotation(), body->GetObjectLayer(),
                               body->GetUserData(), body->GetFriction(), body->IsStatic());
        }
        // the player's own character, which is no body there; keys of its own above every body id
        if (host_.characters)
            host_.characters([&](EntityId e, const JPH::Shape& shape, JPH::RVec3Arg position, JPH::QuatArg rotation, JPH::ObjectLayer layer) {
                mirrorBody(uint64_t{1} << 32 | e, shape, position, rotation, layer, e, 0.2f, false);
            });
        for (auto it = mirrors_.begin(); it != mirrors_.end();) {
            if (it->second.seen) {
                ++it;
                continue;
            }
            wakeAround(it->second.copy);  // what lay on it falls
            removeBody(it->second.copy);
            it = mirrors_.erase(it);
        }
    }
    void mirrorBody(uint64_t key, const JPH::Shape& shape, JPH::RVec3Arg position, JPH::QuatArg rotation, JPH::ObjectLayer layer, uint64_t entity,
                    float friction, bool fixed) {
        Mirror& m = mirrors_[key];
        if (m.seen) return;
        m.seen = true;
        if (!m.copy.IsInvalid() && m.shape != &shape) {
            removeBody(m.copy);
            m.copy = {};
        }
        if (m.copy.IsInvalid()) {
            JPH::BodyCreationSettings s(&shape, position, rotation, fixed ? JPH::EMotionType::Static : JPH::EMotionType::Kinematic, layer);
            s.mUserData = entity;
            s.mFriction = friction;
            JPH::Body* body = bi().CreateBody(s);
            if (!body) {
                mirrors_.erase(key);
                return;
            }
            m.copy = body->GetID();
            m.shape = &shape;
            bi().AddBody(m.copy, JPH::EActivation::DontActivate);
            wakeAround(m.copy);
            return;
        }
        JPH::RVec3 p;
        JPH::Quat q;
        bi().GetPositionAndRotation(m.copy, p, q);
        if (p.IsClose(position, 1e-10f) && q.IsClose(rotation, 1e-10f)) return;
        wakeAround(m.copy);  // (where it was)
        bi().SetPositionAndRotation(m.copy, position, rotation, JPH::EActivation::DontActivate);
        wakeAround(m.copy);
    }
    void wakeAround(JPH::BodyID id) {
        const JPH::Body* body = system().GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (!body) return;
        JPH::AABox box = body->GetWorldSpaceBounds();
        box.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        for (const auto& [e, rec] : bodies_)
            if (const JPH::Body* soft = bodyOf(rec); soft && !soft->IsActive() && box.Overlaps(soft->GetWorldSpaceBounds())) wake(rec);
    }

    SoftBodyHost host_;
    Contacts contacts_;  // (referenced by the systems)
    std::unique_ptr<JPH::PhysicsSystem> own_;
    JPH::PhysicsSystem* active_ = nullptr;
    std::unique_ptr<JPH::TempAllocator> temp_;
    std::unordered_map<EntityId, Rec> bodies_;
    std::unordered_map<uint64_t, Mirror> mirrors_;  // by body id of the physics world
    std::unordered_map<uint64_t, JPH::Ref<JPH::SoftBodySharedSettings>> settings_;
    std::vector<JPH::Mat44> joints_;
    std::vector<JPH::BodyID> found_;
    std::vector<WorldPosition> scratch_;
    std::vector<Vec3> near_;  // fit(): the particles from the first of them
};

}  // namespace

std::unique_ptr<SoftBodies> createSoftBodies(SoftBodyHost host) { return std::make_unique<SoftBodySimulation>(std::move(host)); }

}  // namespace me
