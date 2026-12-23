#include "me/animation/Ragdoll.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/HitCapsules.h"
#include "me/animation/Rig.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/MapInstance.h"

namespace me::anim {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kGravity = 9.81f;  // (only sizes the default strengths)

Vec3 axisVector(uint32_t axis) { return axis == 0 ? Vec3{1, 0, 0} : axis == 2 ? Vec3{0, 0, 1} : Vec3{0, 1, 0}; }
float component(Vec3 v, uint32_t axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
Vec3 scaled(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }
float uniform(Vec3 s) { return (std::fabs(s.x) + std::fabs(s.y) + std::fabs(s.z)) / 3.0f; }

uint32_t longest(Vec3 v) {
    const float x = std::fabs(v.x), y = std::fabs(v.y), z = std::fabs(v.z);
    return x > y && x >= z ? 0u : z > y ? 2u : 1u;
}

// The squared distance between two segments.
float segmentDistanceSq(Vec3 p1, Vec3 q1, Vec3 p2, Vec3 q2) {
    const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r), c = dot(d1, r), b = dot(d1, d2);
    float s = 0.0f, t = 0.0f;
    if (a <= 1e-12f && e <= 1e-12f) return lengthSq(r);
    if (a <= 1e-12f) {
        t = std::clamp(f / e, 0.0f, 1.0f);
    } else if (e <= 1e-12f) {
        s = std::clamp(-c / a, 0.0f, 1.0f);
    } else {
        const float denominator = a * e - b * b;
        s = denominator > 1e-12f ? std::clamp((b * f - c * e) / denominator, 0.0f, 1.0f) : 0.0f;
        t = (b * s + f) / e;
        if (t < 0.0f) t = 0.0f, s = std::clamp(-c / a, 0.0f, 1.0f);
        else if (t > 1.0f) t = 1.0f, s = std::clamp((b - c) / a, 0.0f, 1.0f);
    }
    return lengthSq((p1 + d1 * s) - (p2 + d2 * t));
}

// The bones of a person that get a body. Shoulders, neck and toes move with what they hang on.
constexpr HumanBone kHumanBodies[] = {
    HumanBone::Hips,         HumanBone::Spine,         HumanBone::Chest,         HumanBone::Head,          HumanBone::LeftUpperArm,
    HumanBone::LeftLowerArm, HumanBone::LeftHand,      HumanBone::RightUpperArm, HumanBone::RightLowerArm, HumanBone::RightHand,
    HumanBone::LeftUpperLeg, HumanBone::LeftLowerLeg,  HumanBone::LeftFoot,      HumanBone::RightUpperLeg, HumanBone::RightLowerLeg,
    HumanBone::RightFoot,
};

std::vector<Mat34> restModel(const Skeleton& skeleton) {
    std::vector<BoneTransform> local(skeleton.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = skeleton.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(skeleton, local, model);
    return model;
}

// A bone in the world: the model's space placed by the entity's Transform.
void placeBone(const Transform& at, const Mat34& bone, Vec3& position, Quat& rotation) {
    const Quat q = normalize(at.rotation);
    position = at.position + rotate(q, scaled(bone.translation(), at.scale));
    rotation = normalize(q * rotationOf(bone));
}

// The share of a ragdoll's mass each body has: by volume, but no body lighter than a fifth of an even share (chains of
// very different masses are hard to solve).
std::vector<float> massShares(const std::vector<RagdollBody>& bodies) {
    float volume = 0.0f, total = 0.0f;
    for (const RagdollBody& b : bodies) volume += b.volume();
    std::vector<float> out;
    for (const RagdollBody& b : bodies) total += out.emplace_back(std::max(b.volume(), volume * 0.2f / static_cast<float>(bodies.size())));
    for (float& share : out) share /= total;
    return out;
}

// The moment of inertia of a body of 1 kg about a line across it.
float across(const RagdollBody& b) {
    const float length = 2.0f * (b.half + b.radius);
    return length * length / 12.0f + b.radius * b.radius * 0.25f;
}

// How much heavier to turn than the two bodies of a joint is all that hangs on it, per body (the root: than itself). A
// joint's motor is a spring of a frequency measured on its two bodies alone: a spine that carries the chest, head and
// arms needs the stiffness (and damping) of that load.
std::vector<float> motorLoads(const Skeleton& skeleton, const std::vector<RagdollBody>& bodies, float inertia) {
    const std::vector<Mat34> rest = restModel(skeleton);
    const std::vector<float> mass = massShares(bodies);
    std::vector<Vec3> middle;
    std::vector<float> least, most;  // moments of inertia: about the capsule's own line (or RigidBody::minInertia), and across it
    for (size_t i = 0; i < bodies.size(); ++i) {
        const RagdollBody& b = bodies[i];
        const Mat34& bone = rest[static_cast<size_t>(b.bone)];
        middle.push_back(bone.translation() + rotate(rotationOf(bone), b.center));
        most.push_back(mass[i] * across(b));
        least.push_back(std::max(mass[i] * b.radius * b.radius * 0.4f, most[i] * inertia));
    }
    std::vector<float> out;
    for (size_t i = 0; i < bodies.size(); ++i) {
        const Vec3 joint = rest[static_cast<size_t>(bodies[i].bone)].translation();
        float load = 0.0f;
        for (size_t j = i; j < bodies.size(); ++j) {
            int up = static_cast<int>(j);
            while (up > static_cast<int>(i)) up = bodies[static_cast<size_t>(up)].parent;
            if (up == static_cast<int>(i)) load += most[j] + mass[j] * lengthSq(middle[j] - joint);
        }
        const float own = bodies[i].parent < 0 ? least[i] : 1.0f / (1.0f / least[i] + 1.0f / least[static_cast<size_t>(bodies[i].parent)]);
        out.push_back(std::max(1.0f, load / own));
    }
    return out;
}

}  // namespace

float RagdollBody::volume() const { return kPi * radius * radius * (2.0f * half + 4.0f / 3.0f * radius); }

Quat ragdollAlign(uint32_t axis) {
    if (axis == 0) return axisAngle({0, 0, 1}, -kPi * 0.5f);
    if (axis == 2) return axisAngle({1, 0, 0}, kPi * 0.5f);
    return {};
}

std::vector<RagdollBody> ragdollBodies(const Skeleton& skeleton, const RagdollOptions& options, float* sizeOut) {
    std::vector<RagdollBody> bodies;
    const size_t n = skeleton.bones.size();
    if (sizeOut) *sizeOut = 1.0f;
    if (n == 0) return bodies;
    const std::vector<Mat34> rest = restModel(skeleton);
    std::vector<Vec3> scale(n);
    for (size_t i = 0; i < n; ++i) scale[i] = decompose(rest[i]).scale;

    // the model's largest side: the boxes of its bones, or the bones alone when it has none
    Vec3 low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    if (!posedBounds(skeleton, rest, low, high)) {
        low = {1e30f, 1e30f, 1e30f}, high = {-1e30f, -1e30f, -1e30f};
        for (const Mat34& m : rest) {
            const Vec3 p = m.translation();
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
    }
    const float size = std::max({high.x - low.x, high.y - low.y, high.z - low.z, 1e-3f});
    if (sizeOut) *sizeOut = size;

    // a capsule per bone: from the vertices it moves, else along the bone to its longest child
    std::vector<RagdollBody> shape(n);
    std::vector<bool> boxed(n, false);
    for (const BoneCapsule& c : hitCapsules(skeleton, 0.0f)) {
        const auto b = static_cast<size_t>(c.bone);
        const Vec3 a = scaled(c.a, scale[b]), z = scaled(c.b, scale[b]);
        const float radius = c.radius * uniform(scale[b]);
        if (radius <= 1e-5f * size) continue;
        RagdollBody& s = shape[b];
        s.axis = longest(z - a);
        s.center = (a + z) * 0.5f;
        s.half = std::fabs(component(z - a, s.axis)) * 0.5f;
        s.radius = radius;
        boxed[b] = true;
    }
    for (size_t i = 0; i < n; ++i) {
        if (boxed[i]) continue;
        Vec3 along;
        for (const Bone& child : skeleton.bones)
            if (child.parent == static_cast<int>(i) && lengthSq(scaled(child.rest.translation, scale[i])) > lengthSq(along))
                along = scaled(child.rest.translation, scale[i]);
        RagdollBody& s = shape[i];
        s.axis = longest(along);
        const float reach = component(along, s.axis), length = std::fabs(reach);
        s.radius = std::max(length * 0.2f, size * 0.025f);
        s.half = std::max(0.0f, length * 0.5f - s.radius);
        s.center = axisVector(s.axis) * (reach * 0.5f);
    }

    std::vector<bool> chosen(n, false);
    const bool person = skeleton.hasHumanoid() && !options.allBones;
    if (person) {
        for (HumanBone h : kHumanBodies) {
            int b = skeleton.human(h);
            if (b < 0 && h == HumanBone::Chest) b = skeleton.human(HumanBone::UpperChest);
            if (b >= 0) chosen[static_cast<size_t>(b)] = true;
        }
    } else {
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            chosen[i] = boxed[i] && 2.0f * (shape[i].half + shape[i].radius) >= std::max(options.minSize, 0.0f) * size;
            any = any || chosen[i];
        }
        if (!any)  // no vertex boxes (an old import): the bones that are long enough
            for (size_t i = 0; i < n; ++i) chosen[i] = 2.0f * (shape[i].half + shape[i].radius) >= std::max(options.minSize, 0.0f) * size;
    }

    // how the joints turn
    std::vector<JointLimit> limits = skeleton.limits;
    if (limits.empty() && skeleton.hasHumanoid()) {
        Rig rig;
        if (makeRig(skeleton, RigTemplate::Humanoid, rig)) {
            Skeleton limited;
            limited.bones = skeleton.bones;
            applyRig(rig, limited);
            limits = std::move(limited.limits);
        }
    }
    limits.resize(n);

    std::vector<int> bodyOf(n, -1);
    for (size_t i = 0; i < n; ++i) {
        if (!chosen[i]) continue;
        RagdollBody body = shape[i];
        body.bone = static_cast<int>(i);
        for (int p = skeleton.bones[i].parent; p >= 0 && body.parent < 0; p = skeleton.bones[static_cast<size_t>(p)].parent) body.parent = bodyOf[static_cast<size_t>(p)];
        if (body.parent < 0 && !bodies.empty()) body.parent = 0;  // a second root (two bones side by side): one ragdoll all the same
        body.limit = limits[i];
        if (body.limit.type == JointType::Free) {
            body.limit = JointLimit{};
            body.limit.type = JointType::Ball;
            body.limit.axis = axisVector(body.axis) * (component(body.center, body.axis) < 0.0f ? -1.0f : 1.0f);
            body.limit.swing[0] = body.limit.swing[1] = std::clamp(options.swing, 0.0f, kPi);
            body.limit.twistMax = std::clamp(options.twist, 0.0f, kPi);
            body.limit.twistMin = -body.limit.twistMax;
        }
        const Quat own = rotationOf(rest[i]);
        body.rest = body.parent < 0 ? own : normalize(conjugate(rotationOf(rest[static_cast<size_t>(bodies[static_cast<size_t>(body.parent)].bone)])) * own);
        bodyOf[i] = static_cast<int>(bodies.size());
        bodies.push_back(body);
    }
    return bodies;
}

std::vector<std::pair<int, int>> ragdollTouching(const std::vector<RagdollBody>& bodies, const std::vector<Mat34>& model) {
    std::vector<Vec3> a(bodies.size()), b(bodies.size());
    for (size_t i = 0; i < bodies.size(); ++i) {
        const Mat34& m = model[static_cast<size_t>(bodies[i].bone)];
        const Quat q = rotationOf(m);
        const Vec3 along = axisVector(bodies[i].axis) * bodies[i].half;
        a[i] = m.translation() + rotate(q, bodies[i].center - along);
        b[i] = m.translation() + rotate(q, bodies[i].center + along);
    }
    std::vector<std::pair<int, int>> out;
    for (size_t i = 0; i < bodies.size(); ++i)
        for (size_t j = i + 1; j < bodies.size(); ++j) {
            if (bodies[j].parent == static_cast<int>(i)) continue;
            const float reach = (bodies[i].radius + bodies[j].radius) * 1.05f;
            if (segmentDistanceSq(a[i], b[i], a[j], b[j]) < reach * reach) out.emplace_back(static_cast<int>(i), static_cast<int>(j));
        }
    return out;
}

void applyRagdollPose(const Skeleton& skeleton, const std::vector<RagdollBonePose>& poses, std::vector<Mat34>& model) {
    if (poses.empty() || model.size() != skeleton.bones.size()) return;
    thread_local std::vector<const RagdollBonePose*> placed;
    thread_local std::vector<Mat34> before;
    placed.assign(model.size(), nullptr);
    for (const RagdollBonePose& p : poses)
        if (p.bone >= 0 && static_cast<size_t>(p.bone) < placed.size()) placed[static_cast<size_t>(p.bone)] = &p;
    before = model;
    for (size_t i = 0; i < model.size(); ++i) {
        const int parent = skeleton.bones[i].parent;
        if (const RagdollBonePose* p = placed[i]) model[i] = toMatrix({p->position, p->rotation, decompose(before[i]).scale});
        else if (parent >= 0) model[i] = model[static_cast<size_t>(parent)] * (inverse(before[static_cast<size_t>(parent)]) * before[i]);
    }
}

RagdollBonePose ragdollBonePose(int bone, uint32_t axis, const Transform& part, const Transform& placement) {
    const Quat inverse = conjugate(normalize(placement.rotation));
    const Vec3 v = rotate(inverse, part.position - placement.position);
    const Vec3 s = placement.scale;
    return {bone, {s.x != 0.0f ? v.x / s.x : v.x, s.y != 0.0f ? v.y / s.y : v.y, s.z != 0.0f ? v.z / s.z : v.z},
            normalize(inverse * normalize(part.rotation) * conjugate(ragdollAlign(axis)))};
}

// ------------------------------------------------------------------ server

RagdollSimulation::RagdollSimulation(World& world, MapInstance* instance, PoseSource animated)
    : world_(world), instance_(instance), animated_(std::move(animated)) {
    const ComponentRegistry& reg = world.registry();
    ragdoll_ = reg.idOf(kRagdollName);
    part_ = reg.idOf(kRagdollPartName);
    transform_ = reg.idOf(kTransformName);
    model3d_ = reg.idOf(kModelName);
    collider_ = reg.idOf(kColliderName);
    rigidBody_ = reg.idOf(kRigidBodyName);
    joint_ = reg.idOf(kJointName);
    character_ = reg.idOf(kCharacterControllerName);
    serverOnly_ = reg.idOf(kServerOnlyName);
    name_ = reg.idOf(kNameName);
    attachment_ = reg.idOf(kAttachmentName);
}

std::shared_ptr<const Skeleton> RagdollSimulation::skeletonOf(EntityId owner) const {
    const auto* model = get<Model>(model3d_, owner);
    auto skeleton = model && model->mesh ? AnimationAssets::instance().skeleton(model->mesh) : nullptr;
    return skeleton && !skeleton->bones.empty() ? skeleton : nullptr;
}

void RagdollSimulation::update(float dt) {
    if (ragdoll_ == kInvalidComponent || part_ == kInvalidComponent) return;
    if (world_.entitiesWith(ragdoll_).empty() && world_.entitiesWith(part_).empty()) return;
    // bodies whose ragdoll was switched off, or whose entity is gone
    const std::vector<EntityId> parts = world_.entitiesWith(part_);  // (copies: entities are made and destroyed below)
    for (EntityId e : parts) {
        const EntityId owner = get<RagdollPart>(part_, e)->owner;
        const auto* settings = world_.alive(owner) ? get<Ragdoll>(ragdoll_, owner) : nullptr;
        if (!settings || !settings->active) world_.destroy(e);
    }
    for (auto it = records_.begin(); it != records_.end();) {
        const auto* settings = world_.alive(it->first) ? get<Ragdoll>(ragdoll_, it->first) : nullptr;
        if (!settings || !settings->active) it = records_.erase(it);
        else ++it;
    }
    const std::vector<EntityId> owners = world_.entitiesWith(ragdoll_);
    for (EntityId owner : owners) {
        const Ragdoll settings = *get<Ragdoll>(ragdoll_, owner);
        if (!settings.active) continue;
        if (Record* record = build(owner)) drive(owner, settings, *record, dt);
    }
}

bool RagdollSimulation::make(EntityId owner) {
    const auto* settings = get<Ragdoll>(ragdoll_, owner);
    return settings && settings->active && build(owner) != nullptr;
}

RagdollSimulation::Record* RagdollSimulation::build(EntityId owner) {
    const auto skeleton = skeletonOf(owner);
    auto it = records_.find(owner);
    if (it != records_.end() && it->second.skeleton == skeleton) return it->second.failed ? nullptr : &it->second;
    if (collider_ == kInvalidComponent || rigidBody_ == kInvalidComponent || joint_ == kInvalidComponent) {
        if (!warned_) logWarn("animation: Ragdoll needs package me.physics (Package Manager)");
        warned_ = true;
        return nullptr;
    }
    const bool known = it != records_.end();  // another model, or the model was imported again: made anew
    Record& record = records_[owner];
    record = Record{};
    record.skeleton = skeleton;
    record.failed = true;
    const Ragdoll settings = *get<Ragdoll>(ragdoll_, owner);
    Transform at;
    if (!skeleton || !animated_(owner, 0, model_, at) || model_.size() != skeleton->bones.size()) {
        if (skeleton || !known) logWarn("animation: Ragdoll on entity {}: it has no skinned model", owner);
        return nullptr;
    }
    RagdollOptions options;
    options.minSize = settings.minSize;
    options.swing = settings.swing;
    options.twist = settings.twist;
    options.allBones = (settings.flags & kRagdollAllBones) != 0;
    record.bodies = ragdollBodies(*skeleton, options, &record.size);
    if (record.bodies.empty()) {
        logWarn("animation: Ragdoll on entity {}: no bone is large enough for a body (Ragdoll.MinSize)", owner);
        return nullptr;
    }
    record.failed = false;
    record.loads = motorLoads(*skeleton, record.bodies, std::max(settings.inertia, 0.0f));
    record.scale = uniform(at.scale);
    record.size *= record.scale;
    if (known || !adopt(owner, record)) create(owner, settings, record, at, model_);
    return &record;
}

// The bodies of a loaded saved game: already there, where they were.
bool RagdollSimulation::adopt(EntityId owner, Record& record) {
    std::vector<EntityId> own;
    record.parts.assign(record.bodies.size(), kInvalidEntity);
    size_t found = 0;
    for (EntityId e : world_.entitiesWith(part_)) {
        const auto* p = get<RagdollPart>(part_, e);
        if (p->owner != owner) continue;
        own.push_back(e);
        if (p->bone == 0) {
            if (const auto* joint = get<Joint>(joint_, e); joint && joint->body != kInvalidEntity && joint->connected == kInvalidEntity) record.hold = e;
            continue;
        }
        for (size_t i = 0; i < record.bodies.size(); ++i)
            if (record.skeleton->bones[static_cast<size_t>(record.bodies[i].bone)].nameHash == p->bone && record.parts[i] == kInvalidEntity) {
                record.parts[i] = e;
                ++found;
                break;
            }
    }
    const auto* root = found && record.parts[0] != kInvalidEntity ? get<Transform>(transform_, record.parts[0]) : nullptr;
    if (root && record.hold != kInvalidEntity) {
        get<Joint>(joint_, record.hold)->connectedAnchor = root->position;  // the joint starts anew from here
        return true;
    }
    for (EntityId e : own) world_.destroy(e);
    record.parts.clear();
    record.hold = kInvalidEntity;
    return false;
}

void RagdollSimulation::create(EntityId owner, const Ragdoll& settings, Record& record, const Transform& at, const std::vector<Mat34>& model) {
    const std::vector<EntityId> old = world_.entitiesWith(part_);
    for (EntityId e : old)
        if (get<RagdollPart>(part_, e)->owner == owner) world_.destroy(e);

    // how fast everything moves: the entity, and the bones in its clip (from the pose a tick ago)
    Vec3 velocity;
    if (const auto* character = get<CharacterController>(character_, owner)) velocity = character->velocity;
    else if (const auto* body = get<RigidBody>(rigidBody_, owner)) velocity = body->velocity;
    const float tick = instance_ ? instance_->tickInterval() : 0.0f;
    Transform atBefore;
    const bool moving = instance_ && instance_->currentTick() > 1 &&
                        animated_(owner, tickToTime(instance_->currentTick(), instance_->tickRate()), before_, atBefore) && before_.size() == model.size();

    const std::vector<float> shares = massShares(record.bodies);
    const float mass = settings.mass > 0.0f ? settings.mass : 75.0f;

    // interest management: the parts are seen from as far as their entity
    std::vector<ComponentId> relevance;
    for (const char* name : {kRelevanceName, kAlwaysRelevantName})
        if (const ComponentId c = world_.registry().idOf(name); c != kInvalidComponent && world_.has(c, owner)) relevance.push_back(c);

    auto helper = [&](const Joint& joint) {  // a joint without a body of its own; clients do not need it
        const EntityId e = world_.create();
        *static_cast<RagdollPart*>(world_.add(part_, e)) = RagdollPart{owner, 0, 0};
        if (serverOnly_ != kInvalidComponent) world_.add(serverOnly_, e);
        *static_cast<Joint*>(world_.add(joint_, e)) = joint;
        return e;
    };

    // clients pose the models that something animates: one that stands in its bind pose gets an idle player
    const ComponentId player = world_.registry().idOf(kAnimationPlayerName), animator = world_.registry().idOf(kAnimatorName);
    if (player != kInvalidComponent && !world_.has(player, owner) && (animator == kInvalidComponent || !world_.has(animator, owner))) world_.add(player, owner);

    const float s = record.scale;
    record.parts.clear();
    Vec3 rootPosition;
    for (const RagdollBody& b : record.bodies) {
        const Bone& bone = record.skeleton->bones[static_cast<size_t>(b.bone)];
        const Quat align = ragdollAlign(b.axis), unalign = conjugate(align);
        Vec3 position;
        Quat rotation;
        placeBone(at, model[static_cast<size_t>(b.bone)], position, rotation);
        if (b.parent < 0) rootPosition = position;

        const EntityId e = world_.create();
        Transform t;
        t.position = position;
        t.rotation = normalize(rotation * align);
        *static_cast<Transform*>(world_.add(transform_, e)) = t;
        *static_cast<RagdollPart*>(world_.add(part_, e)) = RagdollPart{owner, bone.nameHash, b.axis};
        for (ComponentId c : relevance) {
            void* to = world_.add(c, e);
            std::memcpy(to, world_.get(c, owner), world_.registry().get(c).stride);
        }
        if (name_ != kInvalidComponent) std::snprintf(static_cast<Name*>(world_.add(name_, e))->text, sizeof(Name::text), "Ragdoll %s", bone.name.c_str());

        Collider collider;
        collider.shape = static_cast<uint32_t>(b.half * s > 1e-3f ? ColliderShape::Capsule : ColliderShape::Sphere);
        collider.radius = b.radius * s;
        collider.height = 2.0f * (b.half + b.radius) * s;
        collider.center = rotate(unalign, b.center) * s;
        collider.layer = settings.layer;
        collider.ignore = owner;
        *static_cast<Collider*>(world_.add(collider_, e)) = collider;

        RigidBody body;
        body.mass = mass * shares[record.parts.size()];
        body.minInertia = body.mass * across(b) * s * s * std::max(settings.inertia, 0.0f);
        body.friction = 0.7f;
        body.angularDamping = 0.2f;
        body.velocity = velocity;
        if (moving) {
            Vec3 was;
            Quat turned;
            placeBone(at, before_[static_cast<size_t>(b.bone)], was, turned);
            const Vec3 swing = ((position + rotate(rotation, b.center) * s) - (was + rotate(turned, b.center) * s)) * (1.0f / tick);
            // faster than a limb moves: the clip jumped (it looped, another one started)
            if (lengthSq(swing) < 100.0f * record.size * record.size) body.velocity = velocity + swing;
        }
        *static_cast<RigidBody*>(world_.add(rigidBody_, e)) = body;

        if (b.parent >= 0) {
            const RagdollBody& p = record.bodies[static_cast<size_t>(b.parent)];
            Joint joint;
            joint.connected = record.parts[static_cast<size_t>(b.parent)];
            joint.axis = rotate(unalign, b.limit.axis);
            joint.limits = 1;
            joint.hasReference = 1;  // limits count from the rest pose, whatever the pose now
            joint.reference = normalize(conjugate(ragdollAlign(p.axis)) * b.rest * align);
            if (b.limit.type == JointType::Hinge) {
                joint.type = static_cast<uint32_t>(JointKind::Hinge);
                joint.limitMin = std::min(b.limit.minAngle, b.limit.maxAngle);
                joint.limitMax = std::max(b.limit.minAngle, b.limit.maxAngle);
            } else {
                joint.type = static_cast<uint32_t>(JointKind::Cone);
                joint.normal = rotate(unalign, swingAxisOf(b.limit));
                joint.coneAngle = b.limit.swing[0];
                joint.coneAngle2 = b.limit.swing[1];
                joint.limitMin = std::min(b.limit.twistMin, b.limit.twistMax);
                joint.limitMax = std::max(b.limit.twistMin, b.limit.twistMax);
            }
            *static_cast<Joint*>(world_.add(joint_, e)) = joint;
        }
        record.parts.push_back(e);
    }

    // bodies that touch by nature (the thighs, the chest and the upper arms' ends) or in this pose must not push each
    // other apart: a joint that joins nothing takes the pair out of the collisions
    std::vector<std::pair<int, int>> pairs = ragdollTouching(record.bodies, restModel(*record.skeleton));
    for (const auto& pair : ragdollTouching(record.bodies, model))
        if (std::find(pairs.begin(), pairs.end(), pair) == pairs.end()) pairs.push_back(pair);
    for (const auto& [i, j] : pairs) {
        Joint apart;
        apart.type = static_cast<uint32_t>(JointKind::SixDof);
        apart.freeAxes = 0x3F;
        apart.body = record.parts[static_cast<size_t>(j)];
        apart.connected = record.parts[static_cast<size_t>(i)];
        helper(apart);
    }

    // what holds the root body where the animation has it (motors off until Ragdoll::balance says so)
    Joint hold;
    hold.type = static_cast<uint32_t>(JointKind::SixDof);
    hold.axis = {1, 0, 0};
    hold.normal = {0, 1, 0};
    hold.freeAxes = 0x3F;
    hold.body = record.parts[0];
    hold.hasReference = 1;  // the frame is the world's
    hold.connectedAnchor = rootPosition;  // not used by the joint: where its motor's positions count from
    record.hold = helper(hold);
}

void RagdollSimulation::drive(EntityId owner, const Ragdoll& settings, Record& record, float dt) {
    const float strength = std::isfinite(settings.strength) ? std::max(settings.strength, 0.0f) : 0.0f;
    const float balance = std::isfinite(settings.balance) ? std::max(settings.balance, 0.0f) : 0.0f;
    const float mass = settings.mass > 0.0f ? settings.mass : 75.0f;
    // enough for a person to hold a leg out straight: a quarter of the weight at the end of the body's length
    const float torque = settings.torque > 0.0f ? settings.torque : 0.25f * mass * kGravity * record.size;
    const float force = settings.force > 0.0f ? settings.force : 4.0f * mass * kGravity;
    Transform at;
    const bool posed = (strength > 0.0f || balance > 0.0f) && animated_(owner, 0, model_, at) && model_.size() == record.skeleton->bones.size();
    const auto position = static_cast<uint32_t>(JointMotor::Position), off = static_cast<uint32_t>(JointMotor::Off);

    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const RagdollBody& b = record.bodies[i];
        auto* joint = b.parent >= 0 ? get<Joint>(joint_, record.parts[i]) : nullptr;
        if (!joint) continue;  // the root, or a part the game took off
        joint->friction = std::max(settings.friction, 0.0f);
        joint->iterations = settings.iterations;
        joint->motor = strength > 0.0f && posed ? position : off;
        if (joint->motor == off) continue;
        // the bone's turn from its rest pose, as its parent body's bone sees it
        const Quat parent = rotationOf(model_[static_cast<size_t>(record.bodies[static_cast<size_t>(b.parent)].bone)]);
        const Quat turn = normalize(conjugate(b.rest) * (conjugate(parent) * rotationOf(model_[static_cast<size_t>(b.bone)])));
        if (b.limit.type == JointType::Hinge) {
            Quat swing, twist;
            swingTwist(turn, b.limit.axis, swing, twist);
            joint->motorTarget = twistAngle(twist, b.limit.axis);
        } else {
            const Quat align = ragdollAlign(b.axis);
            joint->motorRotation = normalize(conjugate(align) * turn * align);
        }
        const float stiffer = std::sqrt(record.loads[i]);
        joint->motorStrength = strength * torque;
        joint->motorFrequency = settings.frequency * stiffer;
        joint->motorDamping = settings.damping * stiffer;
    }

    auto* hold = get<Joint>(joint_, record.hold);
    if (hold && balance > 0.0f && posed) {
        const RagdollBody& root = record.bodies[0];
        Vec3 where;
        Quat rotation;
        placeBone(at, model_[static_cast<size_t>(root.bone)], where, rotation);
        hold->motor = position;
        hold->motorPosition = where - hold->connectedAnchor;
        hold->motorRotation = normalize(rotation * ragdollAlign(root.axis));
        const Vec3 moved = where - record.lastRoot;
        // a teleport is no speed
        const bool steady = record.hasLast && dt > 0.0f && lengthSq(moved) < 100.0f * record.size * record.size * dt * dt;
        hold->motorVelocity = steady ? moved * (1.0f / dt) : Vec3{};
        hold->motorStrength = balance * force;
        hold->motorTorque = balance * torque;
        const float stiffer = std::sqrt(record.loads[0]);
        hold->motorFrequency = settings.frequency * stiffer;
        hold->motorDamping = settings.damping * stiffer;
        record.lastRoot = where;
        record.hasLast = true;
    } else {
        if (hold) hold->motor = off;
        record.hasLast = false;
        if (settings.flags & kRagdollFollow) follow(owner, record);
    }
}

// The entity stays with its fallen body: under the root body, on the height of the lowest part. What looks for the
// entity (interest management, cameras, game code that brings it back to its feet) finds it where it lies.
void RagdollSimulation::follow(EntityId owner, Record& record) {
    auto* t = get<Transform>(transform_, owner);
    const auto* root = get<Transform>(transform_, record.parts[0]);
    if (!t || !root || (attachment_ != kInvalidComponent && world_.has(attachment_, owner))) return;
    float lowest = 1e30f;
    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const auto* part = get<Transform>(transform_, record.parts[i]);
        if (!part) continue;
        const RagdollBody& b = record.bodies[i];
        const Quat q = normalize(part->rotation);
        const Vec3 middle = part->position + rotate(q, rotate(conjugate(ragdollAlign(b.axis)), b.center)) * record.scale;
        lowest = std::min(lowest, middle.y - (std::fabs(rotate(q, Vec3{0, 1, 0}).y) * b.half + b.radius) * record.scale);
    }
    t->position = {root->position.x, lowest, root->position.z};
    if (auto* character = get<CharacterController>(character_, owner)) character->velocity = {};
}

EntityId RagdollSimulation::part(EntityId owner, uint32_t bone) {
    const auto it = records_.find(owner);
    if (it == records_.end() || it->second.failed) return kInvalidEntity;
    const Record& record = it->second;
    for (int b = record.skeleton->findHash(bone); b >= 0; b = record.skeleton->bones[static_cast<size_t>(b)].parent)
        for (size_t i = 0; i < record.bodies.size(); ++i)
            if (record.bodies[i].bone == b && world_.alive(record.parts[i])) return record.parts[i];
    return kInvalidEntity;
}

bool RagdollSimulation::push(EntityId owner, uint32_t bone, Vec3 impulse) {
    auto* body = get<RigidBody>(rigidBody_, part(owner, bone));
    if (!body || body->mass <= 0.0f) return false;
    body->velocity = body->velocity + impulse * (1.0f / body->mass);
    return true;
}

bool RagdollSimulation::pose(EntityId owner, NetTime time, const Transform& placement, std::vector<Mat34>& model) {
    const auto it = records_.find(owner);
    if (it == records_.end() || it->second.failed || it->second.parts.empty()) return false;
    const Record& record = it->second;
    std::vector<RagdollBonePose> poses;
    poses.reserve(record.bodies.size());
    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const auto* stored = get<Transform>(transform_, record.parts[i]);
        if (!stored) continue;
        Transform t = *stored;
        HistoryState h;
        if (instance_ && time > 0 && instance_->history().tryGet(record.parts[i], time, HistoryAxis::Server, h)) t.position = h.position, t.rotation = h.rotation;
        poses.push_back(ragdollBonePose(record.bodies[i].bone, record.bodies[i].axis, t, placement));
    }
    applyRagdollPose(*record.skeleton, poses, model);
    return true;
}

}  // namespace me::anim
