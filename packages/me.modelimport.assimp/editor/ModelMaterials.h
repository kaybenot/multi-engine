#pragma once
// The materials of a model file: which textures it uses for what, and writing them as assets of the project
// (docs/design/material-maps.md). Part of ModelImporter.
#include <filesystem>
#include <string>

#include "ModelImporter.h"

struct aiScene;

namespace me::editor {

// Fills out.textures and out.materials (one per aiMaterial) when a material has a texture or, in glTF files, glows or has a type of its own (glass, ...).
// Otherwise the model keeps its colors in the vertices and needs no materials: false.
bool collectMaterials(const aiScene& scene, const std::filesystem::path& source, ModelImport& out);

// The model's textures and materials as assets: "<model> Materials/" next to the model. Existing files are kept, except
// materials that still are what an earlier engine's import wrote: they get the maps it did not know. Textures already
// under Assets/ are used where they are. `created` is set to true when it wrote something.
bool writeMaterials(AssetDatabase& assets, const std::filesystem::path& modelFile, ModelImport& model, std::string* error, bool* created);

}  // namespace me::editor
