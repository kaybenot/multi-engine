#pragma once
// Animation clips: Library/Imported/<id>.anim holds every clip of a model file (an FBX / glTF
// may contain several takes). Clips are resampled on import at a fixed rate, so sampling is two
// key lookups and a blend per bone. A track belongs to a bone by name: a clip plays on every
// skeleton that uses the same bone names (e.g. animations exported separately from the model).
//
// The file starts with the clips' metadata (names, lengths, flags); the key data follows, so a
// process that only needs timing (the server) can read the metadata alone.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

struct AnimationTrack {
    std::string bone;
    uint32_t boneHash = 0;
    // Either one key (the channel does not change) or one per frame.
    std::vector<Vec3> translations;
    std::vector<Quat> rotations;
    std::vector<Vec3> scales;
};

enum ClipFlags : uint32_t {
    kClipLoop = 1u << 0,  // the take is meant to repeat (default for imported clips)
};

struct AnimationClip {
    std::string name;
    uint32_t nameHash = 0;
    float duration = 0.0f;    // seconds
    float sampleRate = 30.0f; // frames per second
    uint32_t frameCount = 0;  // keys of animated channels: (frameCount - 1) / sampleRate == duration
    uint32_t flags = kClipLoop;
    // Average horizontal movement of the root (motion) bone in model space, m/s, taken out of the
    // clip on import ("in place"). Game code moves the character; speed / |rootVelocity| is the
    // playback speed at which the feet do not slide.
    Vec3 rootVelocity;
    std::vector<AnimationTrack> tracks;  // empty when only the metadata was read
};

struct AnimationClipSet {
    std::vector<AnimationClip> clips;
    const AnimationClip* find(std::string_view name) const;
};

inline constexpr uint32_t kClipFileVersion = 2;  // 2: rootVelocity (version 1 files are still read)
bool writeClips(const std::filesystem::path& path, const AnimationClipSet& set, std::string* error = nullptr);
// metadataOnly: names, durations and flags without key data (tracks stay empty).
// Format version of an .anim file (0 if it is not one): importers redo older files.
uint32_t clipFileVersion(const std::filesystem::path& path);
bool readClips(const std::filesystem::path& path, AnimationClipSet& set, bool metadataOnly = false, std::string* error = nullptr);

// Which bone each track of a clip drives on a skeleton (-1: no such bone): computed once per
// (clip, skeleton) pair.
std::vector<int> mapTracks(const AnimationClip& clip, const Skeleton& skeleton);

// The local pose of a clip at `time` (seconds; wrapped for looping, clamped otherwise). Bones the
// clip does not drive get the skeleton's rest transform. `pose` is resized to the bone count.
void sampleClip(const AnimationClip& clip, const std::vector<int>& trackToBone, const Skeleton& skeleton, float time, bool loop,
                std::vector<BoneTransform>& pose);

// Local poses -> model-space bone matrices (parents first).
void localToModel(const Skeleton& skeleton, const std::vector<BoneTransform>& local, std::vector<Mat34>& model);

// Model-space bounds of the posed mesh from the bones' boxes (false if no bone has one).
bool posedBounds(const Skeleton& skeleton, const std::vector<Mat34>& model, Vec3& min, Vec3& max);

}  // namespace me::anim
