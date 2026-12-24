#include "RagdollOverlay.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "me/animation/AnimationSystem.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/packages/Package.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/PlaySession.h"

namespace me::editor {

using namespace me::anim;

namespace {

constexpr const char* kPackageId = "me.animation";
constexpr float kTau = 6.2831853f;

struct Frame {  // a direction and two across it
    Vec3 along, u, v;
};
Frame frameOf(Vec3 along) {
    const Vec3 other = std::fabs(along.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    const Vec3 u = normalize(cross(along, other));
    return {along, u, cross(along, u)};
}

template <class Line>
void arc(Vec3 center, Vec3 u, Vec3 v, float radius, float from, float to, int steps, const Line& line) {
    Vec3 previous;
    for (int i = 0; i <= steps; ++i) {
        const float angle = from + (to - from) * static_cast<float>(i) / static_cast<float>(steps);
        const Vec3 p = center + u * (std::cos(angle) * radius) + v * (std::sin(angle) * radius);
        if (i) line(previous, p);
        previous = p;
    }
}

template <class Line>
void capsule(Vec3 a, Vec3 b, float radius, const Line& line) {
    const Vec3 way = b - a;
    const Frame f = frameOf(lengthSq(way) > 1e-12f ? normalize(way) : Vec3{0, 1, 0});
    arc(a, f.u, f.v, radius, 0.0f, kTau, 16, line);
    if (lengthSq(way) > 1e-12f) arc(b, f.u, f.v, radius, 0.0f, kTau, 16, line);
    for (const Vec3 side : {f.u, f.v}) {
        line(a + side * radius, b + side * radius);
        line(a - side * radius, b - side * radius);
        arc(b, side, f.along, radius, 0.0f, kTau * 0.5f, 8, line);
        arc(a, side, f.along * -1.0f, radius, 0.0f, kTau * 0.5f, 8, line);
    }
}

// How far a joint lets its bone turn: a hinge's fan (in the direction of the body, which it turns through), a ball's cone.
template <class Line>
void jointRange(const JointLimit& limit, const PlacedRagdollBody& body, Vec3 toBody, float length, const Line& line) {
    const auto world = [&](Vec3 direction) { return body.joint + rotate(body.rest, direction) * length; };
    const Vec3 axis = lengthSq(limit.axis) > 1e-12f ? normalize(limit.axis) : Vec3{0, 1, 0};
    Vec3 previous;
    if (limit.type == JointType::Hinge) {
        constexpr int kSteps = 16;
        for (int i = 0; i <= kSteps; ++i) {
            const float angle = limit.minAngle + (limit.maxAngle - limit.minAngle) * static_cast<float>(i) / kSteps;
            const Vec3 p = world(rotate(axisAngle(axis, angle), toBody));
            if (i) line(previous, p);
            if (i == 0 || i == kSteps) line(body.joint, p);
            previous = p;
        }
        return;
    }
    const Vec3 u = swingAxisOf(limit), v = cross(axis, u);
    constexpr int kSteps = 24;
    for (int i = 0; i <= kSteps; ++i) {
        const float phi = kTau * static_cast<float>(i) / kSteps, c = std::cos(phi), s = std::sin(phi);
        // the edge of an ellipse with the two swings as its half axes
        const float a = limit.swing[1] * c, b = limit.swing[0] * s, r = std::sqrt(a * a + b * b);
        const float swing = r > 1e-6f ? limit.swing[0] * limit.swing[1] / r : 0.0f;
        const Vec3 p = world(axis * std::cos(swing) + (u * c + v * s) * std::sin(swing));
        if (i) line(previous, p);
        if (i % 6 == 0) line(body.joint, p);
        previous = p;
    }
}

bool same(const RagdollOptions& a, const RagdollOptions& b) {
    return a.minSize == b.minSize && a.swing == b.swing && a.twist == b.twist && a.allBones == b.allBones;
}

// The bones the entity's limbs begin with (RagdollLimb on it, or on entities that name it).
std::vector<uint32_t> limbsOf(const World& world, EntityId entity) {
    std::vector<uint32_t> out;
    const ComponentId id = world.registry().idOf(kRagdollLimbName);
    if (id == kInvalidComponent) return out;
    for (EntityId e : world.entitiesWith(id)) {
        const auto* limb = static_cast<const RagdollLimb*>(world.get(id, e));
        if (limb->bone && (limb->owner == entity || (limb->owner == kInvalidEntity && e == entity))) out.push_back(limb->bone);
    }
    return out;
}

const Ragdoll* ragdollOf(const World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kRagdollName);
    return id == kInvalidComponent ? nullptr : static_cast<const Ragdoll*>(world.get(id, entity));
}

}  // namespace

bool RagdollOverlay::showAll() const { return context_.packageSettings(kPackageId).value("showRagdolls", false); }

void RagdollOverlay::drawMenuItem() {
    bool all = showAll();
    if (ImGui::MenuItem(tr("Show ragdolls"), nullptr, &all)) {
        context_.packageSettings(kPackageId)["showRagdolls"] = all;
        context_.saveEditorSettings();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The bodies and joints every Ragdoll in the scene would get, and those of a selected skinned model without one. Off: "
                                   "only of the selected Ragdoll."));
}

const RagdollOverlay::Plan* RagdollOverlay::planOf(const World& world, EntityId entity) {
    const ComponentId modelId = world.registry().idOf(kModelName);
    const auto* model = modelId == kInvalidComponent ? nullptr : static_cast<const Model*>(world.get(modelId, entity));
    auto skeleton = model && model->mesh ? AnimationAssets::instance().skeleton(model->mesh) : nullptr;
    if (!skeleton || skeleton->bones.empty()) return nullptr;
    const Ragdoll* settings = ragdollOf(world, entity);
    const RagdollOptions options = ragdollOptions(settings ? *settings : Ragdoll{});
    Plan& plan = plans_[entity];
    if (plan.skeleton != skeleton || !same(plan.options, options)) {
        plan.bodies = ragdollBodies(*skeleton, options);
        plan.options = options;
        if (plan.skeleton != skeleton) {
            std::vector<BoneTransform> local;
            for (const Bone& bone : skeleton->bones) local.push_back(bone.rest);
            localToModel(*skeleton, local, plan.rest);
        }
        plan.skeleton = std::move(skeleton);
    }
    return &plan;
}

const std::vector<Mat34>& RagdollOverlay::poseOf(const World& world, EntityId entity, const Plan& plan, Transform& at) {
    if (PlaySession* session = context_.playSession()) {
        for (const auto& instance : session->server().instances())
            if (&instance->world() == &world)
                if (auto* system = instance->findSystem<AnimationServerSystem>())
                    if (system->animatedPose(entity, 0, pose_, at) && pose_.size() == plan.rest.size()) return pose_;
    }
    ClientHost* client = context_.viewedClient();
    if (client && &client->world() == &world) client->sampleTransform(entity, at);
    const AnimationSystem* system = AnimationSystem::forWorld(world);
    const bool posed = system && system->skeleton(entity) == plan.skeleton.get();
    pose_ = plan.rest;
    for (const RagdollBody& body : plan.bodies) {  // (the others are not asked for)
        const auto bone = static_cast<size_t>(body.bone);
        Mat34 matrix;
        if (posed ? system->boneMatrix(entity, plan.skeleton->bones[bone].name, matrix) : PoseOverrides::instance().boneMatrix(world, entity, body.bone, matrix))
            pose_[bone] = matrix;
    }
    return pose_;
}

void RagdollOverlay::drawEntity(const SceneOverlay& view, EntityId entity, bool strong) {
    const World& world = *view.world;
    const ComponentId transformId = world.registry().idOf(kTransformName);
    const auto* transform = transformId == kInvalidComponent ? nullptr : static_cast<const Transform*>(world.get(transformId, entity));
    const Plan* plan = transform ? planOf(world, entity) : nullptr;
    if (!plan || plan->bodies.empty()) return;
    const Ragdoll* settings = ragdollOf(world, entity);
    const std::vector<uint32_t> limbs = limbsOf(world, entity);
    Transform at = *transform;
    const std::vector<Mat34>& pose = poseOf(world, entity, *plan, at);
    const std::vector<PlacedRagdollBody> placed = placeRagdoll(plan->bodies, pose, at, settings ? settings->mass : 0.0f);

    const std::vector<Bone>& bones = plan->skeleton->bones;
    const auto simulated = [&](int bone) {  // only limbs: the rest of the body stays animated
        if (settings || limbs.empty()) return true;
        for (; bone >= 0; bone = bones[static_cast<size_t>(bone)].parent)
            if (std::find(limbs.begin(), limbs.end(), bones[static_cast<size_t>(bone)].nameHash) != limbs.end()) return true;
        return false;
    };
    for (size_t i = 0; i < placed.size(); ++i) {
        const RagdollBody& body = plan->bodies[i];
        const PlacedRagdollBody& p = placed[i];
        const bool on = simulated(body.bone);
        const float alpha = (strong ? 1.0f : 0.6f) * (on ? 1.0f : 0.35f);
        const ImU32 color = ui::overlayColor(ui::Hue::Violet, alpha);
        capsule(p.a, p.b, p.radius, [&](Vec3 a, Vec3 b) { view.line(a, b, color); });
        if (body.parent < 0 || !on || !strong) continue;
        // from the parent body to the joint, and how far it turns
        const PlacedRagdollBody& parent = placed[static_cast<size_t>(body.parent)];
        const ImU32 mark = ui::overlayColor(ui::Hue::Yellow, 0.75f), faint = ui::overlayColor(ui::Hue::Yellow, 0.35f);
        view.line((parent.a + parent.b) * 0.5f, p.joint, faint, 1.0f);
        const float reach = std::sqrt(lengthSq((p.a + p.b) * 0.5f - p.joint));
        const Vec3 toBody = lengthSq(body.center) > 1e-10f ? normalize(body.center) : Vec3{0, 1, 0};
        jointRange(body.limit, p, toBody, std::max(reach, p.radius), [&](Vec3 a, Vec3 b) { view.line(a, b, mark, 1.0f); });
    }
}

void RagdollOverlay::draw(const SceneOverlay& view) {
    if (!view.world || !view.draw) return;
    const World& world = *view.world;
    const ComponentRegistry& registry = world.registry();
    const ComponentId ragdollId = registry.idOf(kRagdollName), limbId = registry.idOf(kRagdollLimbName), partId = registry.idOf(kRagdollPartName);
    if (ragdollId == kInvalidComponent) return;

    std::unordered_set<EntityId> made;  // they have their bodies already
    if (partId != kInvalidComponent)
        for (EntityId e : world.entitiesWith(partId)) made.insert(static_cast<const RagdollPart*>(world.get(partId, e))->owner);

    std::vector<EntityId> shown;
    const auto add = [&](EntityId e) {
        if (e != kInvalidEntity && world.alive(e) && !made.count(e) && std::find(shown.begin(), shown.end(), e) == shown.end()) shown.push_back(e);
    };
    const auto limbOwner = [&](EntityId e) {
        const auto* limb = limbId == kInvalidComponent ? nullptr : static_cast<const RagdollLimb*>(world.get(limbId, e));
        return !limb ? kInvalidEntity : limb->owner != kInvalidEntity ? limb->owner : e;
    };
    EntityId chosen = kInvalidEntity;
    const bool all = showAll();
    if (view.selected != kInvalidEntity && world.alive(view.selected)) {
        chosen = limbOwner(view.selected);
        if (all || world.has(ragdollId, view.selected)) chosen = view.selected;
        add(chosen);
    }
    if (all) {
        for (EntityId e : world.entitiesWith(ragdollId)) add(e);
        if (limbId != kInvalidComponent)
            for (EntityId e : world.entitiesWith(limbId)) add(limbOwner(e));
    }
    for (EntityId e : shown) drawEntity(view, e, e == chosen);
    if (plans_.size() > shown.size() + 64) plans_.clear();  // entities that are gone
}

void RagdollOverlay::drawInspector(World& world, EntityId entity) {
    const ComponentId limbId = world.registry().idOf(kRagdollLimbName);
    const auto* limb = limbId == kInvalidComponent ? nullptr : static_cast<const RagdollLimb*>(world.get(limbId, entity));
    const EntityId owner = !ragdollOf(world, entity) && limb && limb->owner != kInvalidEntity ? limb->owner : entity;
    const Plan* plan = world.alive(owner) ? planOf(world, owner) : nullptr;
    if (!plan) {
        ui::helpBox(tr("Needs a Model with a skeleton."), 1);
        return;
    }
    if (!context_.packages().enabled("me.physics")) ui::helpBox(tr("Needs the package me.physics (Package Manager)."), 1);
    if (plan->bodies.empty()) {
        ui::helpBox(tr("No bone is large enough for a body: lower Min Size."), 1);
        return;
    }
    const std::string count = trf("{} bodies, {} joints", plan->bodies.size(), plan->bodies.size() - 1);
    const char* limits = !plan->skeleton->limits.empty()  ? tr("The joints turn as far as the model's rig says.")
                         : plan->skeleton->hasHumanoid() ? tr("The joints turn as far as a person's.")
                                                          : tr("The joints turn by Swing and Twist.");
    ui::hint((count + ". " + limits).c_str());
}

}  // namespace me::editor
