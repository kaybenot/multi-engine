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
    FieldDesc target = ME_FIELD(AnimationTarget, id, UInt, Reliable);
    target.flags = kFieldUniqueOnCopy;  // a duplicated part is another part
    registry.add<AnimationTarget>(kAnimationTargetName, {target});
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kAnimationPlayerName, "Animation");
    registry.setCategory(kAnimationParametersName, "Animation");
    registry.setCategory(kAnimatorName, "Animation");
    registry.setCategory(kAnimationTargetName, "Animation");
}

}  // namespace me
