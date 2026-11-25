#pragma once
// Tools for clips from imports and motion capture (the Animation window's Tools, the editor's C# API
// and the animation_clip tool use them): key reduction, smoothing, loop repair, trimming, retiming,
// foot contacts, baking a correction layer (a .clip with a base) into a clip of its own.
// No editor needed: plain functions on ClipSource (tests run them).
#include <functional>
#include <string>
#include <vector>

#include "me/animation/ClipSource.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// ---- the base of a correction layer: a clip of an imported file (ClipSource::base)
// Finds the base clip (the model file's compiled .anim): null when it is missing.
using BaseResolver = std::function<const AnimationClip*(uint64_t model, const std::string& clip)>;
// The resolver of the active project: the imported clips (AnimationAssets).
BaseResolver projectBaseResolver();

// Compiles a clip with a base: the base clip resampled at the clip's rate, every layer track applied
// over it (additive: added to the base, override: replaces it with its weight and ramps), the
// layer's fields and events added. A clip without a base compiles as compileClip().
// An additive source (ClipSource::additive) comes out as changes from its reference (makeAdditive).
bool compileLayered(const ClipSource& source, const BaseResolver& resolve, AnimationClip& out, std::string* error = nullptr);

// A compiled clip's bones as their change from a reference pose (kClipAdditive set): rotation conj(ref) * q,
// translation p - ref, scale s / ref. The reference: `reference` at `time`, for the bones it has, else the
// clip's own first frame.
void makeAdditive(AnimationClip& clip, const AnimationClip* reference, float time);

// A compiled clip (from an import, or a layered one) as a standalone source: a key per frame on every
// animated channel (Euler rotations unwrapped), the clip's events and markers kept. reduce() thins it.
ClipSource sourceFromClip(const AnimationClip& clip);

// ---- key reduction: fewer keys within a tolerance
struct ReduceSettings {
    float positionTolerance = 0.002f;  // meters (bone positions, Vec3 fields)
    float angleTolerance = 0.25f;      // degrees (Euler rotations)
    float valueTolerance = 0.001f;     // everything else, in its own unit
};
struct ReduceResult {
    size_t keysBefore = 0, keysAfter = 0;
    float maxPositionError = 0.0f, maxAngleError = 0.0f, maxValueError = 0.0f;
};
// Every curve of the chosen tracks (all when `tracks` is empty) loses the keys it can do without:
// dense samples become sparse Hermite keys (auto tangents) whose curve stays within the tolerance of
// the original at every frame.
ReduceResult reduceKeys(ClipSource& clip, const ReduceSettings& settings, const std::vector<int>& tracks = {});
// One curve: within `tolerance` of the curve as it is (checked at `step` seconds).
size_t reduceCurve(Curve& curve, float tolerance, float step, float* maxError = nullptr);

// ---- smoothing: jitter of motion capture filtered out of the chosen tracks between t0 and t1
// (strength 0..1: how much of the filtered value is taken; radius: keys on each side averaged).
void smoothKeys(ClipSource& clip, const std::vector<int>& tracks, float strength, int radius, float t0, float t1);

// ---- loop repair: the end meets the start (value and slope); the difference is spread over the
// last `frames` frames (positions and rotations alike).
void fixLoop(ClipSource& clip, int frames);

// ---- time: keep [t0, t1] only (keys at the cut ends added); a range played `factor` times as fast
void trimClip(ClipSource& clip, float t0, float t1);
void retimeRange(ClipSource& clip, float t0, float t1, float factor);

// ---- foot contacts: when a foot bone is down (low and slow), markers FootL / FootR where contacts
// begin and, optionally, a cosmetic event (e.g. "Footstep") there.
struct FootSettings {
    std::string leftBone, rightBone;  // empty: found by name (foot / ankle / toe with left / right)
    float heightTolerance = 0.04f;    // meters above the lowest height of the foot in the clip
    float speedThreshold = 0.25f;     // m/s
    std::string eventName;            // empty: markers only
};
struct FootResult {
    int left = 0, right = 0;  // contacts found
    std::string leftBone, rightBone;
};
FootResult detectFootContacts(ClipSource& clip, const AnimationClip& compiled, const Skeleton& skeleton, const FootSettings& settings);

// The bone of a side found by its name ("LeftFoot", "foot_l", "mixamorig:LeftToeBase", ...): -1 none.
int findFootBone(const Skeleton& skeleton, bool left);

}  // namespace me::anim
