#include "me/animation/AnimationComponents.h"
#include "me/assets/AssetDatabase.h"

#include <cstddef>
#include <string>
#include <vector>

namespace me {

void registerAnimationComponents(ComponentRegistry& registry) {
    registry.add<AnimationPlayer>(kAnimationPlayerName, {
                                                            ME_FIELD(AnimationPlayer, clip, String, Reliable),
                                                            ME_FIELD_ASSET(AnimationPlayer, clips, Reliable, ME_ASSET_TYPE(Model) | ME_ASSET_TYPE(Animation)),
                                                            ME_FIELD(AnimationPlayer, speed, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, fade, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, flags, UInt, Reliable),
                                                            ME_FIELD(AnimationPlayer, sequence, UInt, Reliable),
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
                                          });
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kAnimationPlayerName, "Animation");
    registry.setCategory(kAnimationParametersName, "Animation");
    registry.setCategory(kAnimatorName, "Animation");
}

}  // namespace me
