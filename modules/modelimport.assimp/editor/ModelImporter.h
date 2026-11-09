#pragma once
// Editor-only model import: FBX / glTF / OBJ / DAE / 3DS / PLY / STL via assimp, converted into
// the engine's own .mesh format in Library/Imported. Games never link assimp.
#include <filesystem>
#include <string>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Mesh.h"

namespace me::editor {

struct ImportSettings {
    float scale = 1.0f;  // stored in the model's .meta ("importScale")
};

ImportSettings readImportSettings(const std::filesystem::path& modelFile);
void writeImportSettings(const std::filesystem::path& modelFile, const ImportSettings& settings);

bool importModel(const std::filesystem::path& source, const ImportSettings& settings, MeshData& out, std::string* error);

// Imports every model whose .mesh is missing or older than the source / its .meta.
// Returns the ids that were (re)imported.
std::vector<AssetId> importOutdatedModels(AssetDatabase& assets, bool force = false);

}  // namespace me::editor
