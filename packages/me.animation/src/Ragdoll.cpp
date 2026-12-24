#include "me/animation/Ragdoll.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/FootPlacement.h"
#include "me/animation/HitCapsules.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/Rig.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/PhysicsWorld.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/MapInstance.h"

namespace me::anim {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kGravity = 9.81f;  // (only sizes the default strengths)
constexpr float kPersonMass = 75.0f;  // kg, for a Ragdoll::mass that is not above 0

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
void placeBone(const Transform& at, const Mat34& bone, WorldPosition& position, Quat& rotation) {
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
    for (const BoneCapsule& c : boxCapsules(skeleton, 0.0f)) {  // not the rig's hit capsules: those may merge or drop bones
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

RagdollOptions ragdollOptions(const Ragdoll& settings) {
    RagdollOptions options;
    options.minSize = settings.minSize;
    options.swing = settings.swing;
    options.twist = settings.twist;
    options.allBones = (settings.flags & kRagdollAllBones) != 0;
    return options;
}

std::vector<PlacedRagdollBody> placeRagdoll(const std::vector<RagdollBody>& bodies, const std::vector<Mat34>& model, const Transform& at, float mass) {
    std::vector<PlacedRagdollBody> out;
    if (bodies.empty()) return out;
    out.reserve(bodies.size());
    const std::vector<float> shares = massShares(bodies);
    const float scale = uniform(at.scale), total = mass > 0.0f ? mass : kPersonMass;
    for (size_t i = 0; i < bodies.size(); ++i) {
        const RagdollBody& b = bodies[i];
        PlacedRagdollBody p;
        placeBone(at, model[static_cast<size_t>(b.bone)], p.joint, p.rotation);
        p.rest = b.parent < 0 ? p.rotation : normalize(out[static_cast<size_t>(b.parent)].rotation * b.rest);
        const Vec3 along = axisVector(b.axis) * b.half;
        p.a = p.joint + rotate(p.rotation, b.center - along) * scale;
        p.b = p.joint + rotate(p.rotation, b.center + along) * scale;
        p.radius = b.radius * scale;
        p.mass = total * shares[i];
        out.push_back(p);
    }
    return out;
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
        const RagdollBonePose* p = placed[i];
        if (parent >= 0 && (!p || p->turnOnly)) model[i] = model[static_cast<size_t>(parent)] * (inverse(before[static_cast<size_t>(parent)]) * before[i]);
        if (p) model[i] = toMatrix({p->turnOnly ? model[i].translation() : p->position, p->rotation, decompose(before[i]).scale});
    }
}

RagdollBonePose ragdollBonePose(int bone, uint32_t axis, const Transform& part, const Transform& placement) {
    const Quat inverse = conjugate(normalize(placement.rotation));
    const Vec3 v = rotate(inverse, part.position - placement.position);
    const Vec3 s = placement.scale;
    return {bone, {s.x != 0.0f ? v.x / s.x : v.x, s.y != 0.0f ? v.y / s.y : v.y, s.z != 0.0f ? v.z / s.z : v.z},
            normalize(inverse * normalize(part.rotation) * conjugate(ragdollAlign(axis)))};
}

RagdollLegs ragdollLegs(const Skeleton& s) {
    RagdollLegs out;
    FootSolve feet;
    if (s.bones.empty() || !s.hasHumanoid() || !findFootBones(s, 0, 0, feet)) return out;
    const std::vector<Mat34> rest = restModel(s);
    const auto at = [&](int bone) { return rest[static_cast<size_t>(bone)].translation(); };
    float lowest = 1e30f;
    Vec3 low, high;
    if (posedBounds(s, rest, low, high)) lowest = low.y;
    for (int side = 0; side < 2; ++side) {
        const int foot = feet.foot[side], lower = s.bones[static_cast<size_t>(foot)].parent, upper = s.bones[static_cast<size_t>(lower)].parent;
        out.foot[side] = foot, out.lower[side] = lower, out.upper[side] = upper;
        out.stance[side] = at(foot) - at(feet.pelvis);
        out.length += 0.5f * (std::sqrt(lengthSq(at(lower) - at(upper))) + std::sqrt(lengthSq(at(foot) - at(lower))));
        if (lowest > 1e29f) lowest = std::min(at(foot).y, lowest);  // no vertex boxes: the ankles are the ground
    }
    out.ankle = std::clamp(0.5f * (at(out.foot[0]).y + at(out.foot[1]).y) - lowest, 0.0f, out.length * 0.5f);
    return out;
}

void poseLegs(const Skeleton& s, const RagdollLegs& legs, const Vec3 ankles[2], const Quat turns[2], std::vector<Mat34>& model) {
    if (!legs.valid() || model.size() != s.bones.size()) return;
    std::vector<BoneTransform> local(model.size());
    for (size_t b = 0; b < model.size(); ++b) {
        const int parent = s.bones[b].parent;
        local[b] = decompose(parent < 0 ? model[b] : inverse(model[static_cast<size_t>(parent)]) * model[b]);
    }
    for (int side = 0; side < 2; ++side) {
        const int upper = legs.upper[side], lower = legs.lower[side], foot = legs.foot[side];
        // the knee bends the way it bends now: away from the line hip - ankle
        const Vec3 knee = model[static_cast<size_t>(lower)].translation();
        Vec3 out = knee - (model[static_cast<size_t>(upper)].translation() + model[static_cast<size_t>(foot)].translation()) * 0.5f;
        if (lengthSq(out) < 1e-6f) out = rotate(rotationOf(model[static_cast<size_t>(lower)]), Vec3{0, 0, 1});  // straight: the knee's own front
        solveTwoBone(s, local, upper, lower, foot, ankles[side], knee + normalize(out) * 0.5f);
        localToModel(s, local, model);
        rotateBoneModel(s, local, model, foot, normalize(turns[side] * conjugate(rotationOf(model[static_cast<size_t>(foot)]))));
        localToModel(s, local, model);
    }
}

// ------------------------------------------------------------------ server

RagdollSimulation::RagdollSimulation(World& world, MapInstance* instance, PoseSource animated)
    : world_(world), instance_(instance), animated_(std::move(animated)) {
    const ComponentRegistry& reg = world.registry();
    ragdoll_ = reg.idOf(kRagdollName);
    limb_ = reg.idOf(kRagdollLimbName);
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

void RagdollSimulation::gatherLimbs() {
    limbs_.clear();
    if (limb_ == kInvalidComponent) return;
    const std::vector<EntityId> holders = world_.entitiesWith(limb_);  // (a copy: entities are destroyed below)
    for (EntityId e : holders) {
        const RagdollLimb limb = *get<RagdollLimb>(limb_, e);
        if (limb.owner != kInvalidEntity && !world_.alive(limb.owner)) {  // its character is gone
            if (world_.has(transform_, e)) world_.remove(limb_, e);  // (something of the game's own)
            else world_.destroy(e);
            continue;
        }
        if (limb.bone) limbs_[limb.owner != kInvalidEntity ? limb.owner : e].push_back({limb.bone, std::isfinite(limb.strength) ? std::max(limb.strength, 0.0f) : 0.0f});
    }
}

bool RagdollSimulation::active(EntityId owner) const {
    const auto* settings = get<Ragdoll>(ragdoll_, owner);
    return settings && settings->active;
}

Ragdoll RagdollSimulation::settingsOf(EntityId owner) const {
    const auto* settings = get<Ragdoll>(ragdoll_, owner);
    return settings ? *settings : Ragdoll{};
}

void RagdollSimulation::update(float dt) {
    if (ragdoll_ == kInvalidComponent || part_ == kInvalidComponent) return;
    gatherLimbs();
    if (world_.entitiesWith(ragdoll_).empty() && world_.entitiesWith(part_).empty() && limbs_.empty()) return;
    // bodies whose ragdoll was switched off, or whose entity is gone
    const std::vector<EntityId> parts = world_.entitiesWith(part_);  // (copies: entities are made and destroyed below)
    for (EntityId e : parts) {
        const EntityId owner = get<RagdollPart>(part_, e)->owner;
        if (!world_.alive(owner) || !wanted(owner)) world_.destroy(e);
    }
    for (auto it = records_.begin(); it != records_.end();) {
        if (!world_.alive(it->first) || !wanted(it->first)) it = records_.erase(it);
        else ++it;
    }
    std::vector<EntityId> owners = world_.entitiesWith(ragdoll_);
    owners.erase(std::remove_if(owners.begin(), owners.end(),
                                [&](EntityId e) {
                                    auto* settings = get<Ragdoll>(ragdoll_, e);
                                    if (!settings->active) settings->state = static_cast<uint32_t>(RagdollState::Held);
                                    return !settings->active;
                                }),
                 owners.end());
    const size_t whole = owners.size();
    for (const auto& [owner, limbs] : limbs_)
        if (!active(owner)) owners.push_back(owner);
    std::sort(owners.begin() + static_cast<std::ptrdiff_t>(whole), owners.end());  // (entities are made in the same order everywhere)
    for (EntityId owner : owners)
        if (Record* record = build(owner)) drive(owner, settingsOf(owner), *record, dt);
}

bool RagdollSimulation::make(EntityId owner) {
    if (ragdoll_ == kInvalidComponent || part_ == kInvalidComponent) return false;
    gatherLimbs();
    return wanted(owner) && build(owner) != nullptr;
}

bool RagdollSimulation::startLimb(EntityId owner, uint32_t bone, float strength) {
    if (limb_ == kInvalidComponent || !bone || !world_.alive(owner)) return false;
    RagdollLimb* limb = nullptr;
    for (EntityId e : world_.entitiesWith(limb_)) {
        auto* l = get<RagdollLimb>(limb_, e);
        if (l->bone == bone && (l->owner == owner || (l->owner == kInvalidEntity && e == owner))) limb = l;
    }
    if (!limb) {
        const EntityId e = world_.create();
        if (serverOnly_ != kInvalidComponent) world_.add(serverOnly_, e);
        limb = static_cast<RagdollLimb*>(world_.add(limb_, e));
        *limb = RagdollLimb{owner, bone, 0.0f};
    }
    limb->strength = strength;
    return make(owner);
}

void RagdollSimulation::stopLimb(EntityId owner, uint32_t bone) {
    if (limb_ == kInvalidComponent) return;
    const std::vector<EntityId> holders = world_.entitiesWith(limb_);
    for (EntityId e : holders) {
        const auto* l = get<RagdollLimb>(limb_, e);
        if (bone && l->bone != bone) continue;
        if (l->owner == owner && e != owner && !world_.has(transform_, e)) world_.destroy(e);
        else if (l->owner == owner || (l->owner == kInvalidEntity && e == owner)) world_.remove(limb_, e);
    }
}

RagdollSimulation::Record* RagdollSimulation::build(EntityId owner) {
    const auto skeleton = skeletonOf(owner);
    auto it = records_.find(owner);
    const Ragdoll settings = settingsOf(owner);
    if (it != records_.end() && it->second.skeleton == skeleton) {
        if (it->second.failed) return nullptr;
        Transform at;
        if (animated_(owner, 0, model_, at) && model_.size() == skeleton->bones.size()) arrange(owner, settings, it->second, at);
        return &it->second;
    }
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
    Transform at;
    if (!skeleton || !animated_(owner, 0, model_, at) || model_.size() != skeleton->bones.size()) {
        if (skeleton || !known) logWarn("animation: Ragdoll on entity {}: it has no skinned model", owner);
        return nullptr;
    }
    record.bodies = ragdollBodies(*skeleton, ragdollOptions(settings), &record.size);
    if (record.bodies.empty()) {
        logWarn("animation: Ragdoll on entity {}: no bone is large enough for a body (Ragdoll.MinSize)", owner);
        return nullptr;
    }
    record.failed = false;
    record.loads = motorLoads(*skeleton, record.bodies, std::max(settings.inertia, 0.0f));
    record.legs = ragdollLegs(*skeleton);
    record.scale = uniform(at.scale);
    record.size *= record.scale;
    if (known || !adopt(owner, record)) create(owner, settings, record, at, model_);
    arrange(owner, settings, record, at);
    return &record;
}

// The bodies of a loaded saved game: already there, where they were.
bool RagdollSimulation::adopt(EntityId owner, Record& record) {
    std::vector<EntityId> own;
    record.parts.assign(record.bodies.size(), kInvalidEntity);
    record.simulated.assign(record.bodies.size(), 0);
    record.strengths.assign(record.bodies.size(), 0.0f);
    size_t found = 0;
    for (EntityId e : world_.entitiesWith(part_)) {
        const auto* p = get<RagdollPart>(part_, e);
        if (p->owner != owner) continue;
        own.push_back(e);
        if (p->bone == 0) {
            const auto* joint = get<Joint>(joint_, e);
            if (joint && joint->body != kInvalidEntity && joint->connected == kInvalidEntity) record.hold = e;
            else record.apart.push_back(e);
            continue;
        }
        for (size_t i = 0; i < record.bodies.size(); ++i)
            if (record.skeleton->bones[static_cast<size_t>(record.bodies[i].bone)].nameHash == p->bone && record.parts[i] == kInvalidEntity) {
                record.parts[i] = e;
                const auto* body = get<RigidBody>(rigidBody_, e);
                record.simulated[i] = !body || body->motion == static_cast<uint32_t>(BodyMotion::Dynamic);
                ++found;
                break;
            }
    }
    const auto* root = found && record.parts[0] != kInvalidEntity ? get<Transform>(transform_, record.parts[0]) : nullptr;
    if (root && (record.hold != kInvalidEntity || !record.simulated[0])) {
        if (record.hold != kInvalidEntity) get<Joint>(joint_, record.hold)->connectedAnchor = root->position;  // the joint starts anew from here
        return true;
    }
    for (EntityId e : own) world_.destroy(e);
    record.parts.clear();
    record.apart.clear();
    record.hold = kInvalidEntity;
    return false;
}

// A joint without a body of its own; clients do not need it.
EntityId RagdollSimulation::helper(EntityId owner, const Joint& joint) {
    const EntityId e = world_.create();
    *static_cast<RagdollPart*>(world_.add(part_, e)) = RagdollPart{owner, 0, 0};
    if (serverOnly_ != kInvalidComponent) world_.add(serverOnly_, e);
    *static_cast<Joint*>(world_.add(joint_, e)) = joint;
    return e;
}

// All the bodies, where the animation has them and moving as it moves; arrange() lets go of those that are simulated.
void RagdollSimulation::create(EntityId owner, const Ragdoll& settings, Record& record, const Transform& at, const std::vector<Mat34>& model) {
    const std::vector<EntityId> old = world_.entitiesWith(part_);
    for (EntityId e : old)
        if (get<RagdollPart>(part_, e)->owner == owner) world_.destroy(e);

    // how fast everything moves: the entity, and the bones in its clip (from the pose a tick ago)
    Vec3 velocity;
    if (const auto* character = get<CharacterController>(character_, owner)) velocity = character->velocity;
    else if (const auto* body = get<RigidBody>(rigidBody_, owner)) velocity = body->velocity;
    record.startVelocity = velocity;
    const float tick = instance_ ? instance_->tickInterval() : 0.0f;
    Transform atBefore;
    const bool moving = instance_ && instance_->currentTick() > 1 &&
                        animated_(owner, tickToTime(instance_->currentTick(), instance_->tickRate()), before_, atBefore) && before_.size() == model.size();

    const std::vector<float> shares = massShares(record.bodies);
    const float mass = settings.mass > 0.0f ? settings.mass : kPersonMass;

    // interest management: the parts are seen from as far as their entity
    std::vector<ComponentId> relevance;
    for (const char* name : {kRelevanceName, kAlwaysRelevantName})
        if (const ComponentId c = world_.registry().idOf(name); c != kInvalidComponent && world_.has(c, owner)) relevance.push_back(c);

    // clients pose the models that something animates: one that stands in its bind pose gets an idle player
    const ComponentId player = world_.registry().idOf(kAnimationPlayerName), animator = world_.registry().idOf(kAnimatorName);
    if (player != kInvalidComponent && !world_.has(player, owner) && (animator == kInvalidComponent || !world_.has(animator, owner))) world_.add(player, owner);

    const float s = record.scale;
    record.parts.clear();
    record.apart.clear();
    record.hold = kInvalidEntity;
    record.hasLast = record.stepping = record.landed = record.driven = false;
    record.rest = {};
    record.simulated.assign(record.bodies.size(), 0);
    record.strengths.assign(record.bodies.size(), 0.0f);
    for (const RagdollBody& b : record.bodies) {
        const Bone& bone = record.skeleton->bones[static_cast<size_t>(b.bone)];
        const Quat align = ragdollAlign(b.axis), unalign = conjugate(align);
        WorldPosition position;
        Quat rotation;
        placeBone(at, model[static_cast<size_t>(b.bone)], position, rotation);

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
        collider.internal = 1;
        *static_cast<Collider*>(world_.add(collider_, e)) = collider;

        RigidBody body;
        body.motion = static_cast<uint32_t>(BodyMotion::Kinematic);
        body.mass = mass * shares[record.parts.size()];
        body.minInertia = body.mass * across(b) * s * s * std::max(settings.inertia, 0.0f);
        body.friction = 0.7f;
        body.angularDamping = 0.2f;
        body.velocity = velocity;
        if (moving) {
            WorldPosition was;
            Quat turned;
            placeBone(at, before_[static_cast<size_t>(b.bone)], was, turned);
            const Vec3 swing = ((position + rotate(rotation, b.center) * s) - (was + rotate(turned, b.center) * s)) * (1.0f / tick);
            // faster than a limb moves: the clip jumped (it looped, another one started)
            if (lengthSq(swing) < 100.0f * record.size * record.size) body.velocity = velocity + swing;
        }
        *static_cast<RigidBody*>(world_.add(rigidBody_, e)) = body;
        if (serverOnly_ != kInvalidComponent) world_.add(serverOnly_, e);
        record.parts.push_back(e);
    }
}

// Lets go of a body (it falls, collides with the world and is sent to clients), or takes it back to the animation (it only
// is there for the bodies of this ragdoll).
void RagdollSimulation::simulate(EntityId owner, const Ragdoll& settings, Record& record, size_t i, bool on) {
    record.simulated[i] = on;
    const EntityId e = record.parts[i];
    if (!world_.alive(e)) return;
    if (auto* collider = get<Collider>(collider_, e)) collider->internal = on ? 0 : 1;
    if (auto* body = get<RigidBody>(rigidBody_, e)) body->motion = static_cast<uint32_t>(on ? BodyMotion::Dynamic : BodyMotion::Kinematic);
    if (serverOnly_ != kInvalidComponent) {
        if (on) world_.remove(serverOnly_, e);
        else if (!world_.has(serverOnly_, e)) world_.add(serverOnly_, e);
    }
    const RagdollBody& b = record.bodies[i];
    if (b.parent < 0) {  // what holds the root body where the animation has it (motors off until Ragdoll::balance says so)
        if (!on) {
            world_.destroy(record.hold);
            record.hold = kInvalidEntity;
            return;
        }
        Joint hold;
        hold.type = static_cast<uint32_t>(JointKind::SixDof);
        hold.axis = {1, 0, 0};
        hold.normal = {0, 1, 0};
        hold.freeAxes = 0x3F;
        hold.body = e;
        hold.hasReference = 1;  // the frame is the world's
        if (const auto* t = get<Transform>(transform_, e)) hold.connectedAnchor = t->position;  // not used by the joint: where its motor's positions count from
        record.hold = helper(owner, hold);
        return;
    }
    if (!on) {
        world_.remove(joint_, e);
        return;
    }
    const Quat align = ragdollAlign(b.axis), unalign = conjugate(align);
    const RagdollBody& p = record.bodies[static_cast<size_t>(b.parent)];
    Joint joint;
    joint.connected = record.parts[static_cast<size_t>(b.parent)];
    joint.axis = rotate(unalign, b.limit.axis);
    joint.limits = 1;
    joint.hasReference = 1;  // limits count from the rest pose, whatever the pose now
    joint.reference = normalize(conjugate(ragdollAlign(p.axis)) * b.rest * align);
    joint.friction = std::max(settings.friction, 0.0f);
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

// `model_`: the animated pose now.
void RagdollSimulation::arrange(EntityId owner, const Ragdoll& settings, Record& record, const Transform& at) {
    const bool whole = active(owner);
    const auto limbs = limbs_.find(owner);
    const float strength = std::isfinite(settings.strength) ? std::max(settings.strength, 0.0f) : 0.0f;
    bool changed = false;
    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const LimbOf* limb = nullptr;  // the nearest one that begins at the bone or above it
        if (limbs != limbs_.end())
            for (int b = record.bodies[i].bone; b >= 0 && !limb; b = record.skeleton->bones[static_cast<size_t>(b)].parent)
                for (const LimbOf& l : limbs->second)
                    if (l.bone == record.skeleton->bones[static_cast<size_t>(b)].nameHash) limb = &l;
        record.strengths[i] = limb ? limb->strength : strength;
        const bool on = whole || limb;
        if (on == (record.simulated[i] != 0)) continue;
        simulate(owner, settings, record, i, on);
        changed = true;
    }
    if (!changed) return;
    const uint32_t hangs = record.simulated[0] ? 0 : 1;
    for (EntityId e : record.parts)
        if (auto* part = get<RagdollPart>(part_, e)) part->limb = hangs;
    record.hasLast = record.stepping = record.landed = false;

    // bodies that touch by nature (the thighs, the chest and the upper arms' ends) or in this pose must not push each
    // other apart: a joint that joins nothing takes the pair out of the collisions
    for (EntityId e : record.apart) world_.destroy(e);
    record.apart.clear();
    std::vector<std::pair<int, int>> pairs = ragdollTouching(record.bodies, restModel(*record.skeleton));
    std::vector<Mat34> now = model_;
    pose(owner, 0, at, now);
    for (const auto& pair : ragdollTouching(record.bodies, now))
        if (std::find(pairs.begin(), pairs.end(), pair) == pairs.end()) pairs.push_back(pair);
    for (const auto& [i, j] : pairs) {
        if (!record.simulated[static_cast<size_t>(i)] && !record.simulated[static_cast<size_t>(j)]) continue;
        Joint apart;
        apart.type = static_cast<uint32_t>(JointKind::SixDof);
        apart.freeAxes = 0x3F;
        apart.body = record.parts[static_cast<size_t>(j)];
        apart.connected = record.parts[static_cast<size_t>(i)];
        if (record.simulated[static_cast<size_t>(j)] == 0) std::swap(apart.body, apart.connected);  // (it moves the simulated one)
        record.apart.push_back(helper(owner, apart));
    }
}

void RagdollSimulation::drive(EntityId owner, const Ragdoll& settings, Record& record, float dt) {
    const bool fallen = settings.state == static_cast<uint32_t>(RagdollState::Fallen);
    const float weaker = fallen ? std::max(settings.fallStrength, 0.0f) : 1.0f;
    const float balance = std::isfinite(settings.balance) && !fallen ? std::max(settings.balance, 0.0f) : 0.0f;
    const float mass = settings.mass > 0.0f ? settings.mass : kPersonMass;
    // enough for a person to hold a leg out straight: a quarter of the weight at the end of the body's length
    const float torque = settings.torque > 0.0f ? settings.torque : 0.25f * mass * kGravity * record.size;
    const float force = settings.force > 0.0f ? settings.force : 4.0f * mass * kGravity;
    const bool whole = record.simulated[0] != 0;  // else limbs on an animated body
    const bool strong = std::any_of(record.strengths.begin(), record.strengths.end(), [](float v) { return v > 0.0f; });
    Transform at;
    const bool posed = (strong || balance > 0.0f || !whole) && animated_(owner, 0, model_, at) && model_.size() == record.skeleton->bones.size();
    const auto position = static_cast<uint32_t>(JointMotor::Position), off = static_cast<uint32_t>(JointMotor::Off);

    if (!whole && posed) {  // the animated body that the limbs hang on
        const float most = 100.0f * record.size * record.size * dt * dt;
        for (size_t i = 0; i < record.bodies.size(); ++i) {
            auto* t = record.simulated[i] ? nullptr : get<Transform>(transform_, record.parts[i]);
            if (!t) continue;
            WorldPosition where;
            Quat rotation;
            placeBone(at, model_[static_cast<size_t>(record.bodies[i].bone)], where, rotation);
            const Vec3 moved = where - t->position;
            if (i == 0 && record.driven && lengthSq(moved) > most) {  // a teleport: the limbs start anew where the character is now
                create(owner, settings, record, at, model_);
                arrange(owner, settings, record, at);
                break;
            }
            t->position = where;
            t->rotation = normalize(rotation * ragdollAlign(record.bodies[i].axis));
            // (what it has when it is let go)
            if (auto* body = get<RigidBody>(rigidBody_, record.parts[i]); body && record.driven && dt > 0.0f) body->velocity = moved * (1.0f / dt);
        }
    }

    // where the root body is held, and the legs' pose while it steps
    auto* hold = whole ? get<Joint>(joint_, record.hold) : nullptr;
    if (hold && balance > 0.0f && posed) {
        const RagdollBody& root = record.bodies[0];
        WorldPosition where;
        Quat rotation;
        placeBone(at, model_[static_cast<size_t>(root.bone)], where, rotation);
        // after its steps: what else moves the entity (a character's capsule that does not fit where the hips are) does not
        // jerk the body, which would throw it off balance again
        const WorldPosition animated = where;
        if (record.landed) record.rest = record.lastRoot - animated;
        record.landed = false;
        if (lengthSq(record.rest) > record.size * record.size) record.rest = {};
        record.rest = record.rest * std::exp(-4.0f * dt);
        where = animated + record.rest;
        const Vec3 moved = where - record.lastRoot;
        // a teleport is no speed
        const bool steady = record.hasLast && dt > 0.0f && lengthSq(moved) < 100.0f * record.size * record.size * dt * dt;
        Vec3 velocity = steady ? moved * (1.0f / dt) : Vec3{};
        if (step(owner, record, at, animated, record.hasLast ? velocity : record.startVelocity, balance * force, dt, where, velocity)) {
            const auto* now = get<Ragdoll>(ragdoll_, owner);  // (`settings` is from before the step)
            record.landed = record.hasLast = !record.stepping && now && now->state == static_cast<uint32_t>(RagdollState::Held);
            record.lastRoot = where;
            record.rest = {};
        } else {
            record.lastRoot = where;
            record.hasLast = true;
        }
        hold = get<Joint>(joint_, record.hold);
        hold->motor = position;
        hold->motorPosition = where - hold->connectedAnchor;
        hold->motorRotation = normalize(rotation * ragdollAlign(root.axis));
        hold->motorVelocity = velocity;
        hold->motorStrength = balance * force;
        hold->motorTorque = balance * torque;
        const float stiffer = std::sqrt(record.loads[0]);
        hold->motorFrequency = settings.frequency * stiffer;
        hold->motorDamping = settings.damping * stiffer;
    } else {
        if (hold) hold->motor = off;
        record.hasLast = record.stepping = record.landed = false;
        if (whole && (settings.flags & kRagdollFollow)) follow(owner, record);
    }

    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const RagdollBody& b = record.bodies[i];
        auto* joint = b.parent >= 0 && record.simulated[i] ? get<Joint>(joint_, record.parts[i]) : nullptr;
        if (!joint) continue;  // the root, or a part the game took off
        const float strength = record.strengths[i] * weaker;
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
    record.driven = true;
}

// `where`: the hips in the animation, moving at `reference`.
bool RagdollSimulation::step(EntityId owner, Record& record, Transform& at, const WorldPosition& where, Vec3 reference, float force, float dt, WorldPosition& target, Vec3& velocity) {
    auto* settings = get<Ragdoll>(ragdoll_, owner);
    const auto* hipsBody = get<Transform>(transform_, record.parts[0]);
    const RagdollLegs& legs = record.legs;
    auto* place = get<Transform>(transform_, owner);
    const bool can = settings && (settings->flags & kRagdollStep) && legs.valid() && hipsBody && place && force > 0.0f &&
                     !(attachment_ != kInvalidComponent && world_.has(attachment_, owner));
    const Transform* feet[2] = {};
    float sole = 0.0f;
    for (size_t i = 0; can && i < record.bodies.size(); ++i)
        for (int side = 0; side < 2; ++side)
            if (record.bodies[i].bone == legs.foot[side]) {
                feet[side] = get<Transform>(transform_, record.parts[i]);
                sole = (record.bodies[i].half + record.bodies[i].radius) * record.scale;
            }
    if (!feet[0] || !feet[1]) {
        record.stepping = false;
        return false;
    }
    // the steps are planned near the place where they began: exact in a world of any size
    if (!record.stepping) record.stepsFrom = {hipsBody->position.x, 0.0f, hipsBody->position.z};
    const Vec3 base = record.stepsFrom, hips = hipsBody->position - base;

    // how much faster than expected the body moves: the momentum of all but the legs, which swing on their own
    const Vec3 expected = record.stepping ? record.steps.velocity() : reference;
    Vec3 momentum;
    float mass = 0.0f;
    for (size_t i = 0; i < record.bodies.size(); ++i) {
        const auto* body = get<RigidBody>(rigidBody_, record.parts[i]);
        if (!body) continue;
        mass += body->mass;
        bool leg = false;
        for (int b = record.bodies[i].bone; b >= 0 && !leg; b = record.skeleton->bones[static_cast<size_t>(b)].parent) leg = b == legs.upper[0] || b == legs.upper[1];
        if (!leg) momentum = momentum + (body->velocity - expected) * body->mass;
    }
    const Vec3 pushed = mass > 0.0f ? momentum * (1.0f / mass) : Vec3{};
    const float speed = std::sqrt(pushed.x * pushed.x + pushed.z * pushed.z);
    const float leg = legs.length * record.scale, ankle = legs.ankle * record.scale;

    if (!record.stepping) {
        const Vec3 off = record.hasLast ? hipsBody->position - record.lastRoot : Vec3{};
        const float fast = std::sqrt(leg / kGravity);  // an inverted pendulum: how far a speed carries it
        const Vec3 capture{off.x + pushed.x * fast, 0, off.z + pushed.z * fast};
        if (lengthSq(capture) < sole * sole) return false;  // the feet hold that
        StepSettings s;
        s.leg = leg;
        s.reach = settings->stepLength > 0.0f ? settings->stepLength : 0.65f * leg;
        s.time = settings->stepTime;
        s.sole = sole;
        s.lift = settings->stepHeight > 0.0f ? settings->stepHeight : 0.1f * leg;
        s.gravity = kGravity;
        const Quat facing = normalize(at.rotation);
        const Vec3 ankles[2] = {feet[0]->position - base, feet[1]->position - base};
        const Vec3 stance[2] = {rotate(facing, legs.stance[0]) * record.scale, rotate(facing, legs.stance[1]) * record.scale};
        record.steps.start(s, hips, expected + pushed, ankles, stance);
        record.stepping = true;
        settings->state = static_cast<uint32_t>(RagdollState::Stepping);
    } else {
        if (speed > 0.5f) record.steps.push(pushed);
        record.steps.follow(hips, 0.15f * leg);
    }

    PhysicsWorld* physics = instance_ ? instance_->physics() : nullptr;
    const auto ground = [&](Vec3 from, Vec3 to, Vec3& found) {
        found = to;
        if (!physics) return true;
        RaycastHit hit;
        // a wall between the hips and the place above the foot: beside it, as far along it as wanted
        const Vec3 over = to + Vec3{0, 0.35f * leg, 0}, way = over - from;
        const float distance = std::sqrt(lengthSq(way));
        if (distance > 1e-3f && physics->raycast(base + from, way * (1.0f / distance), distance, hit, owner) && hit.normal.y < 0.5f) {
            const Vec3 side{hit.normal.x, 0, hit.normal.z};
            if (lengthSq(side) < 1e-8f) return false;
            const Vec3 away = normalize(side), into = to - (hit.point - base);
            const Vec3 back = away * std::max(sole - (into.x * away.x + into.z * away.z), 0.0f);
            to.x += back.x, to.z += back.z;
        }
        if (!physics->raycast(base + Vec3{to.x, to.y - ankle + 0.5f * leg, to.z}, {0, -1, 0}, leg, hit, owner) || hit.normal.y < 0.5f) return false;
        found = (hit.point - base) + Vec3{0, ankle, 0};
        return true;
    };
    StepBalance::Phase phase = record.steps.update(dt, ground);
    if (std::sqrt(lengthSq(hips - record.steps.hips())) > 0.5f * leg) phase = StepBalance::Phase::Fallen;  // the motors could not keep up
    if (phase == StepBalance::Phase::Fallen) {
        settings->state = static_cast<uint32_t>(RagdollState::Fallen);
        record.stepping = false;
        if (auto* hold = get<Joint>(joint_, record.hold)) hold->motor = static_cast<uint32_t>(JointMotor::Off);
        target = where;
        return true;  // (the last tick that holds it; the next one lets go)
    }

    // the entity goes along: its animation has the hips where they are now
    const Vec3 planned = record.steps.hips();
    const Vec3 above = where - at.position;
    at.position = base + Vec3{planned.x - above.x, record.steps.groundHeight() - ankle, planned.z - above.z};
    place->position = at.position;
    if (auto* character = get<CharacterController>(character_, owner)) character->velocity = {};
    target = base + Vec3{planned.x, std::min(planned.y, at.position.y + above.y), planned.z};
    velocity = record.steps.velocity();

    // the legs reach the feet's places from where the hips really are
    const Quat unturn = conjugate(normalize(normalize(hipsBody->rotation) * conjugate(ragdollAlign(record.bodies[0].axis))));
    const Mat34& pelvis = model_[static_cast<size_t>(record.bodies[0].bone)];
    const Quat pelvisTurn = rotationOf(pelvis), facing = normalize(at.rotation);
    Vec3 ankles[2];
    Quat turns[2];
    for (int side = 0; side < 2; ++side) {
        const Vec3 local = rotate(unturn, record.steps.foot(side) - hips);
        ankles[side] = pelvis.translation() + rotate(pelvisTurn, local) * (1.0f / std::max(record.scale, 1e-6f));
        turns[side] = normalize(pelvisTurn * (unturn * (facing * rotationOf(model_[static_cast<size_t>(legs.foot[side])]))));
    }
    poseLegs(*record.skeleton, legs, ankles, turns, model_);

    if (phase == StepBalance::Phase::Standing) {
        record.stepping = false;
        settings->state = static_cast<uint32_t>(RagdollState::Held);
    }
    return true;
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
    t->position = root->position;
    t->position.y = lowest;
    t->position.rest.y = 0.0f;
    if (auto* character = get<CharacterController>(character_, owner)) character->velocity = {};
}

EntityId RagdollSimulation::part(EntityId owner, uint32_t bone) {
    const auto it = records_.find(owner);
    if (it == records_.end() || it->second.failed) return kInvalidEntity;
    const Record& record = it->second;
    for (int b = record.skeleton->findHash(bone); b >= 0; b = record.skeleton->bones[static_cast<size_t>(b)].parent)
        for (size_t i = 0; i < record.bodies.size(); ++i)
            if (record.bodies[i].bone == b && record.simulated[i] && world_.alive(record.parts[i])) return record.parts[i];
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
        const auto* stored = !record.simulated[i] ? nullptr : get<Transform>(transform_, record.parts[i]);
        if (!stored) continue;
        Transform t = *stored;
        HistoryState h;
        if (instance_ && time > 0 && instance_->history().tryGet(record.parts[i], time, HistoryAxis::Server, h)) t.position = h.position, t.rotation = h.rotation;
        poses.push_back(ragdollBonePose(record.bodies[i].bone, record.bodies[i].axis, t, placement));
        poses.back().turnOnly = !record.simulated[0];
    }
    applyRagdollPose(*record.skeleton, poses, model);
    return true;
}

}  // namespace me::anim
