#pragma once
// Editor-only model import: FBX / glTF / OBJ / DAE / 3DS / PLY / STL via assimp, converted into
// the engine's own formats in Library/Imported. Games never link assimp.
//   <id>.mesh   vertices + indices (+ skin weights for skinned models)
//   <id>.skel   the skeleton (models with bones or animated nodes), package me.animation
//   <id>.anim   the animation clips of the file, package me.animation
#include <filesystem>
#include <string>

#include "me/animation/AnimationClip.h"
#include "me/animation/Skeleton.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Mesh.h"

namespace me::editor {

enum class RootMotion : uint8_t {
    InPlace,  // the clips' horizontal movement of the root bone is removed (kept as AnimationClip::rootVelocity)
    Keep,     // clips move the model away from its entity, as authored
};

// Stored in the model's .meta file.
struct ImportSettings {
    float scale = 1.0f;          // "importScale": multiplies everything
    bool convertUnits = true;    // "convertUnits": the file's unit -> meters (FBX in centimeters: x 0.01)
    float rotateY = 0.0f;        // "rotateY", degrees: Mixamo / glTF characters face +Z, the engine's forward is -Z (use 180)
    RootMotion rootMotion = RootMotion::InPlace;  // "rootMotion": "inPlace" / "keep"
};

ImportSettings readImportSettings(const std::filesystem::path& modelFile);
void writeImportSettings(const std::filesystem::path& modelFile, const ImportSettings& settings);

struct ModelImport {
    MeshData mesh;                  // skinned (mesh.skin) when the skeleton is not empty
    anim::Skeleton skeleton;        // empty: a static model (its node transforms are baked in)
    anim::AnimationClipSet clips;
    float fileScale = 1.0f;         // the file's unit in meters (FBX in centimeters: 0.01)
};

// Skinned / animated files keep their node hierarchy as a skeleton; parts that are not skinned
// but hang under a node (a sword under a hand) follow that node rigidly.
bool importModel(const std::filesystem::path& source, const ImportSettings& settings, ModelImport& out, std::string* error);
// Writes <id>.mesh (+ .skel and .anim, or removes stale ones).
bool writeModelImport(const AssetDatabase& assets, AssetId id, const ModelImport& model, std::string* error);

// Imports every model whose .mesh is missing, older than the source / its .meta, or written by an
// older importer. Returns the ids that were (re)imported.
std::vector<AssetId> importOutdatedModels(AssetDatabase& assets, bool force = false);

}  // namespace me::editor
