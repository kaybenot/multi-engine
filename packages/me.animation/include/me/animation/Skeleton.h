#pragma once
// The skeleton of a skinned model: Library/Imported/<id>.skel, written by the model importer
// next to the model's .mesh (whose SkinVertex::joints index these bones).
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "me/animation/AnimMath.h"

namespace me::anim {

struct Bone {
    std::string name;
    uint32_t nameHash = 0;     // nameHash(name)
    int32_t parent = -1;       // index of the parent bone (always smaller), -1 = a root
    BoneTransform rest;        // relative to the parent when no clip moves the bone
    Mat34 inverseBind;         // model space (bind pose) -> bone space
    // Box around the vertices this bone moves, in bone space (empty when min > max): the posed
    // model's bounds are these boxes moved by the pose (no per-vertex work on the CPU).
    Vec3 boundsMin{1, 1, 1}, boundsMax{-1, -1, -1};

    bool hasBounds() const { return boundsMin.x <= boundsMax.x; }
};

struct Skeleton {
    std::vector<Bone> bones;  // parents before children

    int find(std::string_view name) const;  // -1 when missing
    int findHash(uint32_t hash) const;
};

inline constexpr uint32_t kSkeletonFileVersion = 1;
bool writeSkeleton(const std::filesystem::path& path, const Skeleton& skeleton, std::string* error = nullptr);
bool readSkeleton(const std::filesystem::path& path, Skeleton& skeleton, std::string* error = nullptr);

}  // namespace me::anim
