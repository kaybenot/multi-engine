#pragma once
// Constraints a Studio clip keeps besides its bone keys (docs/design/animation-studio.md, 2.3): props that follow a
// bone with keyed parent switches, and IK channels (a chain animated by its end's position, baked into the chain's
// rotation keys on save). Pure functions, so tests and tools run them without the editor.
#include <vector>

#include "me/animation/ClipSource.h"
#include "me/animation/Rig.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// ---- props (the parent constraint)

// The prop's parent in effect at `time` (nullptr: it has none).
const PropParent* propParentAt(const ClipProp& prop, float time);
// Where the prop is at `time` in the character's model space, for a pose given in model space.
Mat34 propTransform(const ClipProp& prop, float time, const Skeleton& skeleton, const std::vector<Mat34>& modelPose);
// From `time` on the prop follows `bone` ("" = the character's space): a switch whose offset keeps the prop where it
// is in this pose (a switch at the same time is replaced). Returns its index.
int setPropParent(ClipProp& prop, float time, const std::string& bone, const Skeleton& skeleton, const std::vector<Mat34>& modelPose);
// Moves the prop at `time` to `transform` (model space) by changing the offset of the switch in effect.
void movePropAt(ClipProp& prop, float time, const Mat34& transform, const Skeleton& skeleton, const std::vector<Mat34>& modelPose);

// ---- IK channels

// The channel of a chain (nullptr: none).
IkChannel* findIkChannel(ClipSource& clip, const std::string& chain);
// The IK channels at `time` on a pose (local, the skeleton's order): each chain's end goes `blend` of the way from
// where the FK pose has it to the channel's target.
void applyIkChannels(const std::vector<IkChannel>& channels, const Skeleton& skeleton, const Rig& rig, float time, std::vector<BoneTransform>& pose,
                     bool limits = true);
// Keys a rotation on a bone rotation track (Euler: near the curves' values there, so no flips; quaternion: on the
// same hemisphere as the neighbours).
void keyRotation(SourceTrack& track, float time, Quat rotation, float snap);
// Bakes the IK channels into rotation keys of their chains' bones (every frame where a channel's blend is above
// zero, and the frames next to those), then thins them out (reduceKeys). The channels stay for editing. Returns the
// keys written (before thinning).
int bakeIkChannels(ClipSource& clip, const Skeleton& skeleton, const Rig& rig, bool limits = true);

}  // namespace me::anim
