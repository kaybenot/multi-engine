#pragma once
// What a texture is for, told from its file name: "Bricks_Roughness.png", "brick_wall_nor_gl_4k.jpg",
// "Bricks001_4K-JPG_AmbientOcclusion.jpg". Texture packs have no other description of their files.
#include <filesystem>
#include <string>

namespace me::editor {

enum class TextureRole {
    Unknown,
    Color,
    Normal,         // green up (OpenGL, glTF): what the engine uses
    NormalDirectX,  // green down: said so by the name
    Occlusion,
    Roughness,
    Smoothness,  // or glossiness: roughness the other way round
    Metallic,
    MetallicSmoothness,  // metallic in red, smoothness in alpha
    Orm,                 // occlusion in red, roughness in green, metallic in blue
    Emission,
};

struct TextureName {
    TextureRole role = TextureRole::Unknown;
    std::string set;             // the name without what says the role: equal for the textures of one surface (lower case)
    bool guess = false;          // the word means other things too ("metal.png", "_n"): needs more than the name to be sure
};

TextureName parseTextureName(const std::filesystem::path& file);

}  // namespace me::editor
