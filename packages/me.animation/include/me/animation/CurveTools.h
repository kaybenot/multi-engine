#pragma once
// Curve editing for animators (Animation Studio): ease presets, blocking -> spline, breakdowns (tweens),
// the Euler filter, switching a rotation track between Euler and quaternion, and slerp / squad sampling of
// quaternion tracks. Presets only write tangents, weights and interpolation (and Settle adds ordinary keys),
// so compiled clips and the run time do not change. Design: docs/design/animation-studio.md, 2.4.
#include <string_view>
#include <vector>

#include "me/animation/ClipSource.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

enum class EasePreset : uint8_t {
    Smooth,         // Clamped tangents (the default: smooth, never past the neighbours)
    Linear,         // straight segments into and out of the key
    EaseIn,         // slows down into the key
    EaseOut,        // starts slowly out of the key
    EaseInOut,      // slows into the key and starts slowly out of it
    Stepped,        // holds the key's value until the next key
    Overshoot,      // arrives past the key's value and comes back ("back")
    Settle,         // arrives, overshoots and settles with a small wobble (adds two keys after the key)
    MatchPrevious,  // the previous key's interpolation, tangent mode and weights
    MatchNext,      // the next key's
};
constexpr int kEasePresetCount = 10;
const char* easePresetName(EasePreset preset);  // "smooth", "linear", "easeIn", ...
bool easePresetFrom(std::string_view name, EasePreset& out);

// Applies a preset to key `index` of a curve (and the segments on both sides of it). Returns the number of
// keys added (Settle) so callers can keep their key indices.
int applyEase(Curve& curve, int index, EasePreset preset);
// The same preset on the key at (almost) `time` of every curve of a track. Quaternion tracks with slerp
// take only the interpolation (Stepped / Linear / Smooth).
void applyEase(SourceTrack& track, float time, EasePreset preset, float snap = 1e-3f);

// Blocking: every key of the tracks held (Constant), or back to smooth splines (Clamped cubic). Stepped
// property types (Bool, Int, Asset) are left alone. Empty list: every track.
void setBlocking(ClipSource& clip, bool stepped, const std::vector<int>& tracks = {});
// A copy of the clip with every curve stepped: what the timeline shows in blocking view.
ClipSource steppedView(const ClipSource& clip);

// A breakdown (tween) key at `time` on each listed track: `fraction` of the way from the pose of the key
// before it to the pose of the key after it (0 = the previous pose, 1 = the next, > 1 or < 0 overshoots).
// Rotations blend as rotations. A track without a key on both sides gets none. Returns the tracks keyed.
int insertBreakdown(ClipSource& clip, const std::vector<int>& tracks, float time, float fraction);

// Rewrites a Euler track's keys so no angle jumps by more than 180 degrees between keys (the same rotations,
// the closest angles). Keys must be at the same times on the three curves; the others are left. Returns
// the keys changed.
int eulerFilter(SourceTrack& track);
// Switches a rotation track between Euler (3 curves, degrees) and quaternion (4 curves, slerp): the same
// rotation at every key time of the old curves.
void setRotationMode(SourceTrack& track, RotationMode mode);

// The rotation of a rotation track at a time, as compiled: Euler curves, or a quaternion track with slerp
// (Constant: held, Linear: slerp, Cubic: squad through the neighbours) or with free curves (normalized).
Quat sampleRotation(const SourceTrack& track, float time);

// Every key time of a track (union of its curves), sorted, merged within `snap`.
std::vector<float> keyTimes(const SourceTrack& track, float snap = 1e-4f);
// Moves the keys of the listed tracks that lie in [t0, t1] by `offset` seconds (a key landing on another
// replaces it). Returns the keys moved.
int moveKeys(ClipSource& clip, const std::vector<int>& tracks, float t0, float t1, float offset);

// A clip of a character: bone tracks only, no component fields, not a correction layer. Animation Studio
// opens these by default; the Animation window keeps clips of scene objects and correction layers.
bool characterClip(const ClipSource& clip);

// The clip's region from the bones it keys, unless the region is locked: the keyed bones whose parents have no
// keys (each takes the bones below it); a keyed root bone, or no keys, means the whole body (an empty region).
// Without a skeleton every keyed bone is listed. Returns whether the region changed.
bool updateRegion(ClipSource& clip, const Skeleton* skeleton);

}  // namespace me::anim
