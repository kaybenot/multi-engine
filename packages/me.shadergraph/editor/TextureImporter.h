#pragma once
// Texture import (editor only): PNG / JPG / TGA / BMP / HDR -> Library/Imported/<id>.tex (compressed blocks +
// mipmaps, docs/design/texture-compression.md). Settings live in the texture's .meta file.
#include <filesystem>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"
#include "me/editor/OrmMap.h"

namespace me::shadergraph {

enum class TextureKind : int { Color, NormalMap, Data };  // Color = sRGB; the others are linear

// How a texture is stored. Normal maps are BC5 and HDR pictures BC6H with any of them but None.
enum class TextureCompression : int {
    None,    // 4 bytes per texel, exact
    Low,     // BC1, half a byte per texel (with alpha: as Standard)
    Standard,  // BC7, 1 byte per texel
    High,    // BC7 and BC6H, searched longer
};

struct TextureSettings {
    TextureKind kind = TextureKind::Color;  // (HDR pictures are always linear color)
    TextureCompression compression = TextureCompression::Standard;
    bool mipmaps = true;
    int maxSize = 4096;
    bool alwaysSharp = false;  // not streamed (TextureData::whole)
};

TextureSettings readTextureSettings(const std::filesystem::path& file);
void writeTextureSettings(const std::filesystem::path& file, const TextureSettings& settings);
bool importTexture(const std::filesystem::path& file, const TextureSettings& settings, TextureData& out, std::string* error = nullptr);
// Packs separate maps into an ORM map (me/editor/OrmMap.h) and makes it a linear texture of the project. 0: failed.
AssetId createOrmMap(AssetDatabase& assets, const editor::OrmSources& sources, const std::filesystem::path& target, std::string* error);
std::vector<AssetId> importOutdatedTextures(AssetDatabase& assets, bool force);

}  // namespace me::shadergraph
