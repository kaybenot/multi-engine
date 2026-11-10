#include "me/animation/AnimationComponents.h"

namespace me {

void registerAnimationComponents(ComponentRegistry& registry) {
    registry.add<AnimationPlayer>(kAnimationPlayerName, {
                                                            ME_FIELD(AnimationPlayer, clip, String, Reliable),
                                                            ME_FIELD(AnimationPlayer, clips, Asset, Reliable),
                                                            ME_FIELD(AnimationPlayer, speed, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, fade, Float, Reliable),
                                                            ME_FIELD(AnimationPlayer, flags, UInt, Reliable),
                                                            ME_FIELD(AnimationPlayer, sequence, UInt, Reliable),
                                                        });
}

}  // namespace me
