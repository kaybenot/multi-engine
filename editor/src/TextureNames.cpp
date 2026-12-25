#include "me/editor/TextureNames.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>
#include <vector>

#include "me/editor/Platform.h"

namespace me::editor {

namespace {
bool isUpper(char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; }
bool isLower(char c) { return std::islower(static_cast<unsigned char>(c)) != 0; }

// "Bricks001_4K-JPG_NormalGL" -> bricks001, 4k, jpg, normal, gl. Bytes of other alphabets are letters.
std::vector<std::string> words(const std::string& name) {
    std::vector<std::string> out(1);
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 128 && !std::isalnum(byte)) {
            out.emplace_back();
            continue;
        }
        const bool afterWord = i > 0 && isLower(name[i - 1]);
        const bool lastOfCapitals = i > 0 && isUpper(name[i - 1]) && i + 1 < name.size() && isLower(name[i + 1]);  // ORMMap
        if (isUpper(c) && (afterWord || lastOfCapitals)) out.emplace_back();
        out.back().push_back(static_cast<char>(std::tolower(byte)));
    }
    std::erase(out, std::string());
    return out;
}

// Words that say how large or in which format a picture is, after or before its role.
bool describesFile(const std::string& word) {
    if (word == "jpg" || word == "png" || word == "tga" || word == "exr") return true;
    if (word == "512" || word == "1024" || word == "2048" || word == "4096" || word == "8192") return true;
    return word.size() >= 2 && word.size() <= 3 && word.back() == 'k' && std::all_of(word.begin(), word.end() - 1, [](unsigned char c) { return std::isdigit(c) != 0; });
}

TextureRole roleOf(std::string_view text) {
    static constexpr std::pair<std::string_view, TextureRole> kNames[] = {
        {"basecolor", TextureRole::Color}, {"basecolour", TextureRole::Color}, {"albedo", TextureRole::Color}, {"diffuse", TextureRole::Color},
        {"diff", TextureRole::Color}, {"color", TextureRole::Color}, {"colour", TextureRole::Color}, {"col", TextureRole::Color}, {"bc", TextureRole::Color},
        {"albedotransparency", TextureRole::Color}, {"basemap", TextureRole::Color},
        {"normal", TextureRole::Normal}, {"normals", TextureRole::Normal}, {"normalmap", TextureRole::Normal}, {"norm", TextureRole::Normal},
        {"nrm", TextureRole::Normal}, {"nor", TextureRole::Normal}, {"normalgl", TextureRole::Normal}, {"norgl", TextureRole::Normal},
        {"normalopengl", TextureRole::Normal},
        {"normaldx", TextureRole::NormalDirectX}, {"nordx", TextureRole::NormalDirectX}, {"normaldirectx", TextureRole::NormalDirectX},
        {"ambientocclusion", TextureRole::Occlusion}, {"occlusion", TextureRole::Occlusion}, {"ao", TextureRole::Occlusion}, {"occ", TextureRole::Occlusion},
        {"mixedao", TextureRole::Occlusion},
        {"roughness", TextureRole::Roughness}, {"rough", TextureRole::Roughness}, {"rgh", TextureRole::Roughness},
        {"smoothness", TextureRole::Smoothness}, {"smooth", TextureRole::Smoothness}, {"glossiness", TextureRole::Smoothness}, {"gloss", TextureRole::Smoothness},
        {"metallic", TextureRole::Metallic}, {"metalness", TextureRole::Metallic}, {"metal", TextureRole::Metallic}, {"mtl", TextureRole::Metallic},
        {"metallicsmoothness", TextureRole::MetallicSmoothness},
        {"orm", TextureRole::Orm}, {"arm", TextureRole::Orm}, {"occlusionroughnessmetallic", TextureRole::Orm},
        {"emission", TextureRole::Emission}, {"emissive", TextureRole::Emission}, {"emit", TextureRole::Emission}, {"emis", TextureRole::Emission},
    };
    for (const auto& [name, role] : kNames)
        if (name == text) return role;
    return TextureRole::Unknown;
}

TextureRole roleOfLetter(const std::string& word) {
    if (word.size() != 1) return TextureRole::Unknown;
    switch (word[0]) {
        case 'd':
        case 'c': return TextureRole::Color;
        case 'n': return TextureRole::Normal;
        case 'r': return TextureRole::Roughness;
        case 'm': return TextureRole::Metallic;
        case 'e': return TextureRole::Emission;
        default: return TextureRole::Unknown;
    }
}
}  // namespace

TextureName parseTextureName(const std::filesystem::path& file) {
    TextureName out;
    std::vector<std::string> parts = words(pathToUtf8(file.stem()));
    std::erase_if(parts, describesFile);
    if (parts.size() > 1 && (parts.back() == "map" || parts.back() == "texture" || parts.back() == "tex")) parts.pop_back();
    size_t used = 0;
    for (size_t count = std::min<size_t>(3, parts.size()); count > 0 && used == 0; --count) {
        std::string joined;
        for (size_t i = parts.size() - count; i < parts.size(); ++i) joined += parts[i];
        out.role = roleOf(joined);
        if (out.role != TextureRole::Unknown) {
            used = count;
            out.guess = joined == "metal" || joined == "rough" || joined == "smooth" || joined == "color" || joined == "norm";
        }
    }
    if (used == 0 && parts.size() > 1) {
        out.role = roleOfLetter(parts.back());
        if (out.role != TextureRole::Unknown) {
            out.guess = true;
            used = 1;
        }
    }
    for (size_t i = 0; i + used < parts.size(); ++i) out.set += (i ? "_" : "") + parts[i];
    return out;
}

}  // namespace me::editor
