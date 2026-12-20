#pragma once
// Chains of Studio clips (docs/design/animation-studio.md, 2.6): exit poses and sequences. A clip marks where it can
// hand over to the next one with "exitPose" markers (they are compiled with the clip, so game code can read them
// too); a clip that follows another (ClipSource::follows) starts there by default. A sequence is the chain of clips
// the follows links make (A -> B -> C: a combo, sit -> idle -> stand), which the Studio lays end to end and plays with
// the transitions a game shows. Pure functions, so tests and tools run them without the editor.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/animation/ClipSource.h"

namespace me::anim {

inline constexpr const char* kExitPoseMarker = "exitPose";

// The clip's exit poses (seconds, by time).
std::vector<float> exitPoses(const ClipSource& clip);
std::vector<float> exitPoses(const AnimationClip& clip);
// Adds an exit pose at `time`, or removes the one within `snap` of it. Returns true when one was added.
bool toggleExitPose(ClipSource& clip, float time, float snap = 1e-3f);

// Where a clip hands over to the one that follows it: `at` when it is set (>= 0, within the clip), else its first
// exit pose, else its end.
float handOverTime(const ClipSource& clip, float at = -1.0f);
float handOverTime(const AnimationClip& clip, float at = -1.0f);

// One clip of a sequence.
struct SequenceStep {
    uint64_t clip = 0;       // its .clip file
    std::string name;        // the clip's name (for showing)
    float length = 0.0f;     // seconds
    float handOver = 0.0f;   // where the next step starts (seconds into this one; the last step: its length)
    float start = 0.0f;      // where this step starts in the sequence
};

// The sequence the clip `id` is in: back through each clip's first follows link to the clip that follows none, then
// forward through the clips that follow the last one (the first in `clips` that does). `clips` are the project's
// .clip files with their sources; ids missing from it end the chain. Cycles (a combo that loops back) stop at the
// first repeat; at most `maxSteps` steps.
std::vector<SequenceStep> buildSequence(uint64_t id, const std::vector<std::pair<uint64_t, const ClipSource*>>& clips, size_t maxSteps = 16);

// The sequence's length: where its last step ends.
float sequenceLength(const std::vector<SequenceStep>& steps);
// The step playing at `time` of the sequence and the time in it (step -1: the sequence is empty).
struct SequenceTime {
    int step = -1;
    float local = 0.0f;
};
SequenceTime locateInSequence(const std::vector<SequenceStep>& steps, float time);

}  // namespace me::anim
