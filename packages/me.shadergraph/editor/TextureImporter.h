#pragma once
// Texture import (editor only): PNG / JPG / TGA / BMP / HDR -> Library/Imported/<id>.tex (RGBA8 +
// mipmaps). Settings live in the texture's .meta file.
#include <filesystem>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"
#include "me/editor/OrmMap.h"

namespace me::shadergraph {

enum class TextureKind : int { Color, NormalMap, Data };  // Color = sRGB; the others are linear

struct TextureSettings {
    TextureKind kind = TextureKind::Color;
    bool mipmaps = true;
    int maxSize = 4096;
};

TextureSettings readTextureSettings(const std::filesystem::path& file);
void writeTextureSettings(const std::filesystem::path& file, const TextureSettings& settings);
bool importTexture(const std::filesystem::path& file, const TextureSettings& settings, TextureData& out, std::string* error = nullptr);
// Packs separate maps into an ORM map (me/editor/OrmMap.h) and makes it a linear texture of the project. 0: failed.
AssetId createOrmMap(AssetDatabase& assets, const editor::OrmSources& sources, const std::filesystem::path& target, std::string* error);
std::vector<AssetId> importOutdatedTextures(AssetDatabase& assets, bool force);

}  // namespace me::shadergraph
