#include "me/animation/AnimationComponents.h"
#include "me/assets/AssetDatabase.h"

#include <cstddef>
#include <string>
#include <vector>

namespace me {

namespace {
// Written by the server's animation system while a game runs: saved games leave them out (a loaded game
// starts its clips again), scene files keep their zeros.
FieldDesc transient(FieldDesc f) {
    f.flags |= kFieldTransient;
    return f;
}
}  // namespace

void registerAnimationComponents(ComponentRegistry& registry) {
    registry.add<AnimationPlayer>(kAnimationPlayerName, {
                                                            ME_FIELD(AnimationPlayer, clip, String, Reliable),
                                                            ME_FIELD_ASSET(AnimationPlayer, clips, Reliable, ME_ASSET_TYPE(Model) | ME_ASSET_TYPE(Animation)),
                                                            ME_FIELD(AnimationPlayer, speed, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, fade, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, flags, UInt, Reliable),
                                                            ME_FIELD(AnimationPlayer, sequence, UInt, Reliable),
                                                            transient(ME_FIELD(AnimationPlayer, startTick, UInt, Reliable)),
                                                            transient(ME_FIELD(AnimationPlayer, startTime, Float, Reliable)),
                                                            transient(ME_FIELD(AnimationPlayer, endTick, UInt, Reliable)),
                                                        });
    std::vector<FieldDesc> parameters;
    for (int i = 0; i < AnimationParameters::kSlots; ++i)
        parameters.push_back({"name" + std::to_string(i), static_cast<uint32_t>(offsetof(AnimationParameters, name0) + i * 4), 4, FieldKind::UInt,
                              SyncMode::Reliable});
    for (int i = 0; i < AnimationParameters::kSlots; ++i)
        parameters.push_back({"value" + std::to_string(i), static_cast<uint32_t>(offsetof(AnimationParameters, value0) + i * 4), 4,
                              FieldKind::Float, SyncMode::Unreliable});
    registry.add<AnimationParameters>(kAnimationParametersName, std::move(parameters));
    registry.add<Animator>(kAnimatorName, {
                                              ME_FIELD_ASSET(Animator, controller, Reliable, ME_ASSET_TYPE(Animation)),
                                              ME_FIELD(Animator, state, UInt, Reliable),
                                              ME_FIELD(Animator, sequence, UInt, Reliable),
                                              ME_FIELD(Animator, speed, Float, Reliable),
                                              transient(ME_FIELD(Animator, startTick, UInt, Reliable)),
                                          });
    std::vector<FieldDesc> layers;
    for (int i = 1; i <= AnimatorLayers::kLayers; ++i) {
        const std::string n = std::to_string(i);
        const uint32_t step = static_cast<uint32_t>((i - 1) * 4);
        layers.push_back({"state" + n, static_cast<uint32_t>(offsetof(AnimatorLayers, state1)) + step, 4, FieldKind::UInt, SyncMode::Reliable});
        layers.push_back({"sequence" + n, static_cast<uint32_t>(offsetof(AnimatorLayers, sequence1)) + step, 4, FieldKind::UInt, SyncMode::Reliable});
        layers.push_back(transient({"startTick" + n, static_cast<uint32_t>(offsetof(AnimatorLayers, startTick1)) + step, 4, FieldKind::UInt, SyncMode::Reliable}));
        layers.push_back({"weight" + n, static_cast<uint32_t>(offsetof(AnimatorLayers, weight1)) + step, 4, FieldKind::Float, SyncMode::Reliable});
    }
    registry.add<AnimatorLayers>(kAnimatorLayersName, std::move(layers));
    FieldDesc target = ME_FIELD(AnimationTarget, id, UInt, Reliable);
    target.flags = kFieldUniqueOnCopy;  // a duplicated part is another part
    registry.add<AnimationTarget>(kAnimationTargetName, {target});
    std::vector<FieldDesc> ik;
    for (int i = 0; i < AnimationIk::kGoals; ++i) {
        const std::string n = std::to_string(i);
        const uint32_t at = static_cast<uint32_t>(offsetof(AnimationIk, goal0) + i * sizeof(AnimationIkGoal));
        ik.push_back({"bone" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, bone)), 4, FieldKind::UInt, SyncMode::None});
        ik.push_back({"solver" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, solver)), 4, FieldKind::UInt, SyncMode::None});
        ik.push_back({"chain" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, chain)), 4, FieldKind::UInt, SyncMode::None});
        ik.push_back({"flags" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, flags)), 4, FieldKind::UInt, SyncMode::None});
        ik.push_back({"weight" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, weight)), 4, FieldKind::Float, SyncMode::None});
        ik.push_back({"target" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, target)), 12, FieldKind::Vec3, SyncMode::None});
        ik.push_back({"pole" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, pole)), 12, FieldKind::Vec3, SyncMode::None});
        ik.push_back({"axis" + n, at + static_cast<uint32_t>(offsetof(AnimationIkGoal, axis)), 12, FieldKind::Vec3, SyncMode::None});
    }
    ik.push_back(ME_FIELD(AnimationIk, fade, Float, None));
    registry.add<AnimationIk>(kAnimationIkName, std::move(ik));
    std::vector<FieldDesc> aim;
    for (int i = 0; i < AnimationAim::kBones; ++i)
        aim.push_back(transient({"bone" + std::to_string(i), static_cast<uint32_t>(offsetof(AnimationAim, bone0) + i * 4), 4, FieldKind::UInt, SyncMode::None}));
    for (int i = 0; i < AnimationAim::kBones; ++i)
        aim.push_back(transient({"weight" + std::to_string(i), static_cast<uint32_t>(offsetof(AnimationAim, weight0) + i * 4), 4, FieldKind::Float, SyncMode::None}));
    aim.push_back(transient(ME_FIELD(AnimationAim, pitch, Float, None)));  // written every frame by me.actions: never saved
    aim.push_back(transient(ME_FIELD(AnimationAim, yaw, Float, None)));
    registry.add<AnimationAim>(kAnimationAimName, std::move(aim));
    registry.add<FootPlacement>(kFootPlacementName, {
                                                        ME_FIELD(FootPlacement, weight, Float, Reliable),
                                                        ME_FIELD(FootPlacement, leftFoot, UInt, Reliable),
                                                        ME_FIELD(FootPlacement, rightFoot, UInt, Reliable),
                                                        ME_FIELD(FootPlacement, stepUp, Float, Reliable),
                                                        ME_FIELD(FootPlacement, stepDown, Float, Reliable),
                                                        ME_FIELD(FootPlacement, speed, Float, Reliable),
                                                        ME_FIELD(FootPlacement, maxSlope, Float, Reliable),
                                                        ME_FIELD(FootPlacement, layers, UInt, Reliable),
                                                        ME_FIELD(FootPlacement, flags, UInt, Reliable),
                                                    });
    // the server simulates it; clients see the parts
    registry.add<Ragdoll>(kRagdollName, {
                                            ME_FIELD(Ragdoll, active, UInt, Reliable),
                                            ME_FIELD(Ragdoll, strength, Float, None),
                                            ME_FIELD(Ragdoll, balance, Float, None),
                                            ME_FIELD(Ragdoll, mass, Float, None),
                                            ME_FIELD(Ragdoll, torque, Float, None),
                                            ME_FIELD(Ragdoll, force, Float, None),
                                            ME_FIELD(Ragdoll, frequency, Float, None),
                                            ME_FIELD(Ragdoll, damping, Float, None),
                                            ME_FIELD(Ragdoll, friction, Float, None),
                                            ME_FIELD(Ragdoll, swing, Float, None),
                                            ME_FIELD(Ragdoll, twist, Float, None),
                                            ME_FIELD(Ragdoll, minSize, Float, None),
                                            ME_FIELD(Ragdoll, fade, Float, Reliable),
                                            ME_FIELD(Ragdoll, layer, UInt, None),
                                            ME_FIELD(Ragdoll, flags, UInt, None),
                                            ME_FIELD(Ragdoll, inertia, Float, None),
                                            ME_FIELD(Ragdoll, iterations, UInt, None),
                                            ME_FIELD(Ragdoll, stepLength, Float, None),
                                            ME_FIELD(Ragdoll, stepTime, Float, None),
                                            ME_FIELD(Ragdoll, stepHeight, Float, None),
                                            ME_FIELD(Ragdoll, fallStrength, Float, None),
                                            ME_FIELD(Ragdoll, state, UInt, None),
                                        });
    registry.add<RagdollLimb>(kRagdollLimbName, {
                                                    ME_FIELD_ENTITY(RagdollLimb, owner, None),
                                                    ME_FIELD(RagdollLimb, bone, UInt, None),
                                                    ME_FIELD(RagdollLimb, strength, Float, None),
                                                });
    registry.add<RagdollPart>(kRagdollPartName, {
                                                    ME_FIELD_ENTITY(RagdollPart, owner, Reliable),
                                                    ME_FIELD(RagdollPart, bone, UInt, Reliable),
                                                    ME_FIELD(RagdollPart, axis, UInt, Reliable),
                                                    ME_FIELD(RagdollPart, limb, UInt, Reliable),
                                                });
    // what a client keeps of a far crowd member (me.netcode, CrowdMember)
    for (const char* look : {kAnimationPlayerName, kAnimationParametersName, kAnimatorName, kAnimatorLayersName, kAnimationTargetName, kRagdollName, kRagdollPartName})
        registry.setCrowdLook(look);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kAnimationPlayerName, "Animation");
    registry.setCategory(kAnimationParametersName, "Animation");
    registry.setCategory(kAnimatorName, "Animation");
    registry.setCategory(kAnimatorLayersName, "Animation");
    registry.setCategory(kAnimationTargetName, "Animation");
    registry.setCategory(kAnimationIkName, "Animation");
    registry.setCategory(kAnimationAimName, "Animation");
    registry.setCategory(kFootPlacementName, "Animation");
    registry.setCategory(kRagdollName, "Animation");
    registry.setCategory(kRagdollLimbName, "Animation");
    registry.setCategory(kRagdollPartName, "Animation");
}

}  // namespace me
