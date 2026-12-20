#pragma once
// Rig files of Animation Studio and the models that use them: a model names its rig in its .meta ("rig"), and its
// imported skeleton (.skel v2) carries the rig's joint limits, which is what posing and run-time IK read. These
// functions keep the two in step without a reimport (the Studio window and the animation_rig tool use them).
#include <cstdint>
#include <filesystem>
#include <string>

#include "me/animation/Rig.h"
#include "me/assets/AssetDatabase.h"

namespace me::editor {

// The rig a model's .meta names (0: none).
uint64_t modelRig(const AssetInfo& model);
// The model's settings (humanoid, chains, rig) baked into its imported skeleton now. False when it has none.
bool rebakeModel(AssetDatabase& assets, const AssetInfo& model, std::string* error = nullptr);
// Names `rig` (an asset id; 0: none) as the model's rig in its .meta and re-bakes its skeleton.
bool assignRig(AssetDatabase& assets, const AssetInfo& model, uint64_t rig, std::string* error = nullptr);
// Re-bakes every model whose .meta names `rig` (after the rig was saved). Returns how many.
int rebakeModelsUsing(AssetDatabase& assets, uint64_t rig);
// A new .rig from a template for a model, next to it ("<Model> Rig.rig", numbered when taken), assigned to the
// model. Returns its path (empty, and why, on failure).
std::filesystem::path createRigForModel(AssetDatabase& assets, const AssetInfo& model, anim::RigTemplate kind, std::string* error = nullptr);
// A file name in `folder` that is not taken yet: "<stem><extension>", "<stem> 2<extension>", ...
std::filesystem::path uniqueFile(const std::filesystem::path& folder, const std::string& stem, const char* extension);

}  // namespace me::editor
