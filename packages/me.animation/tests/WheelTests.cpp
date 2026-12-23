// Tests of a vehicle's wheels that are bones of its model (WheelBones.h, docs/design/vehicles.md). Included by
// AnimationTests.cpp (after LayerTests.cpp: it uses its project).
#include "me/animation/WheelBones.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/VehicleComponents.h"

namespace wheels {

using namespace me;
using namespace me::anim;

constexpr float kDeg = 0.0174532925f;

void testPose() {
    std::printf("wheel bones: the pose\n");
    Skeleton s;  // a body, a wheel turned as exporters like to leave them, a cap on its rim
    Bone body, wheel, cap;
    body.name = "Body", body.parent = -1, body.rest = {{0, 0.5f, 0}, axisAngle({0, 1, 0}, 90 * kDeg), {1, 1, 1}};
    wheel.name = "Wheel", wheel.parent = 0, wheel.rest = {{1, 0, 2}, axisAngle({0, 0, 1}, 90 * kDeg), {2, 2, 2}};
    cap.name = "Cap", cap.parent = 1, cap.rest = {{0.1f, 0, 0}, Quat{}, {1, 1, 1}};
    s.bones = {body, wheel, cap};
    std::vector<BoneTransform> local, rest;
    for (const Bone& b : s.bones) rest.push_back(b.rest);
    std::vector<Mat34> model, still;
    localToModel(s, rest, still);
    const Vec3 center = still[1].translation();
    const Vec3 arm = still[2].translation() - center;
    const auto near = [](Vec3 a, Vec3 b) { return std::sqrt(lengthSq(a - b)) < 1e-4f; };
    local = rest;
    applyWheelBones(s, {}, local, model);
    CHECK(near(local[1].translation, rest[1].translation));
    // rolled a quarter forwards: what is up goes to the front (-Z)
    applyWheelBones(s, {{1, 0.0f, 0.0f, 90 * kDeg}}, local, model);
    localToModel(s, local, model);
    CHECK(near(model[1].translation(), center));
    CHECK(near(model[2].translation() - center, {arm.x, arm.z, -arm.y}));
    CHECK(near(model[0].translation(), still[0].translation()));
    // steered to the right by 30 degrees and lifted: about the center, up in the model whatever way the bone looks
    local = rest;
    applyWheelBones(s, {{1, 0.1f, 30 * kDeg, 0.0f}}, local, model);
    localToModel(s, local, model);
    CHECK(near(model[1].translation(), center + Vec3{0, 0.1f, 0}));
    CHECK(near(model[2].translation() - model[1].translation(), rotate(axisAngle({0, 1, 0}, -30 * kDeg), arm)));
    CHECK(std::fabs(local[1].scale.x - 2.0f) < 1e-4f);
}

void testVehicle() {
    std::printf("wheel bones: a vehicle whose model plays nothing\n");
    layers::LayerProject project;
    CHECK(project.make());
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerRenderComponents(registry);
    registerAnimationComponents(registry);
    registerPhysicsComponents(registry);
    registry.finalize();
    World world(registry);
    const EntityId car = world.create(), wheel = world.create(), other = world.create();
    world.add<Transform>(car)->scale = {2, 2, 2};
    world.add<Model>(car)->mesh = layers::kPersonModel;  // (a foot will do as a wheel)
    world.add<Vehicle>(car);
    VehicleWheel* w = world.add<VehicleWheel>(wheel);
    w->vehicle = car;
    std::snprintf(w->bone, sizeof(w->bone), "LeftFoot");
    VehicleWheel* o = world.add<VehicleWheel>(other);  // attached: belongs to what it is attached to
    std::snprintf(o->bone, sizeof(o->bone), "RightFoot");
    world.add<Attachment>(other)->parent = car;
    AnimationSystem system(world, nullptr);
    system.update(world, 1.0f / 60.0f);
    Mat34 at, right;
    CHECK(system.boneMatrix(car, "LeftFoot", at));
    const Vec3 rest = at.translation();
    world.get<VehicleWheel>(wheel)->lift = 0.1f;
    world.get<VehicleWheel>(other)->steerAngle = 0.5f;
    system.update(world, 1.0f / 60.0f);
    CHECK(system.posedLastFrame() == 1);
    CHECK(system.boneMatrix(car, "LeftFoot", at) && std::fabs(at.translation().y - rest.y - 0.05f) < 1e-4f);  // (meters on a model twice as big)
    CHECK(system.boneMatrix(car, "RightFoot", right) && layers::angleDeg(rotationOf(right), rotationOf(at)) > 20.0f);
    // parked: nothing to do
    system.update(world, 1.0f / 60.0f);
    CHECK(system.posedLastFrame() == 0);
    CHECK(system.boneMatrix(car, "LeftFoot", at) && std::fabs(at.translation().y - rest.y - 0.05f) < 1e-4f);
    world.destroy(wheel), world.destroy(other);
    system.update(world, 1.0f / 60.0f);
    CHECK(!system.boneMatrix(car, "LeftFoot", at));  // (the renderer draws the rest pose itself)
}

void run() {
    testPose();
    testVehicle();
}

}  // namespace wheels
