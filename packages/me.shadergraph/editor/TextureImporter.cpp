#include "TextureImporter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/TextureNames.h"

// stb_image comes with assimp (contrib/stb). Static: its symbols stay private to this file, so
// they never clash with assimp's own copy.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_GIF
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace me::shadergraph {
namespace fs = std::filesystem;

namespace {
fs::path metaOf(const fs::path& file) {
    fs::path m = file;
    m += ".meta";
    return m;
}

// Halves an RGBA8 image (box filter) until both sides fit `maxSize`.
void shrink(std::vector<uint8_t>& pixels, uint32_t& w, uint32_t& h, uint32_t maxSize) {
    while (w > maxSize || h > maxSize) {
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        std::vector<uint8_t> out(static_cast<size_t>(nw) * nh * 4);
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x)
                for (int c = 0; c < 4; ++c) {
                    const uint32_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
                    const uint32_t y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
                    const int sum = pixels[(static_cast<size_t>(y0) * w + x0) * 4 + c] + pixels[(static_cast<size_t>(y0) * w + x1) * 4 + c] +
                                    pixels[(static_cast<size_t>(y1) * w + x0) * 4 + c] + pixels[(static_cast<size_t>(y1) * w + x1) * 4 + c];
                    out[(static_cast<size_t>(y) * nw + x) * 4 + c] = static_cast<uint8_t>((sum + 2) / 4);
                }
        pixels = std::move(out);
        w = nw;
        h = nh;
    }
}

// The kind of a new texture, by what its name says it is.
TextureKind kindOfName(const fs::path& file) {
    using editor::TextureRole;
    std::string name = file.stem().string();
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* tag : {"normal", "_nrm", "_nor"})
        if (name.find(tag) != std::string::npos) return TextureKind::NormalMap;
    if (name.size() > 2 && name.compare(name.size() - 2, 2, "_n") == 0) return TextureKind::NormalMap;
    const editor::TextureName parsed = editor::parseTextureName(file);
    if (parsed.guess) return TextureKind::Color;
    switch (parsed.role) {
        case TextureRole::Occlusion:
        case TextureRole::Roughness:
        case TextureRole::Smoothness:
        case TextureRole::Metallic:
        case TextureRole::MetallicSmoothness:
        case TextureRole::Orm: return TextureKind::Data;
        default: return TextureKind::Color;
    }
}
}  // namespace

TextureSettings readTextureSettings(const fs::path& file) {
    TextureSettings s;
    s.kind = kindOfName(file);
    nlohmann::json j;
    if (scene::readJson(metaOf(file), j) && j.contains("texture")) {
        const nlohmann::json t = j["texture"];
        const std::string kind = t.value("kind", "color");
        s.kind = kind == "normal" ? TextureKind::NormalMap : kind == "data" ? TextureKind::Data : TextureKind::Color;
        s.mipmaps = t.value("mipmaps", true);
        s.maxSize = std::clamp(t.value("maxSize", 4096), 1, 16384);
    }
    return s;
}

void writeTextureSettings(const fs::path& file, const TextureSettings& s) {
    nlohmann::json j;
    scene::readJson(metaOf(file), j);  // keep the guid
    j["texture"] = {{"kind", s.kind == TextureKind::NormalMap ? "normal" : s.kind == TextureKind::Data ? "data" : "color"},
                    {"mipmaps", s.mipmaps},
                    {"maxSize", s.maxSize}};
    scene::writeJson(metaOf(file), j);
}

bool importTexture(const fs::path& file, const TextureSettings& settings, TextureData& out, std::string* error) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) {
        if (error) *error = "cannot open the file";
        return false;
    }
    std::vector<unsigned char> bytes(static_cast<size_t>(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!pixels) {
        if (error) *error = std::string("cannot decode the image: ") + stbi_failure_reason();
        return false;
    }
    std::vector<uint8_t> rgba(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(pixels);
    uint32_t width = static_cast<uint32_t>(w), height = static_cast<uint32_t>(h);
    shrink(rgba, width, height, static_cast<uint32_t>(settings.maxSize));
    out = TextureData{};
    out.width = width;
    out.height = height;
    out.srgb = settings.kind == TextureKind::Color;
    out.mips.push_back(std::move(rgba));
    if (settings.mipmaps) generateMips(out);
    return true;
}

AssetId createOrmMap(AssetDatabase& assets, const editor::OrmSources& sources, const fs::path& target, std::string* error) {
    if (!editor::writeOrmMap(sources, target, error)) return 0;
    const AssetId id = assets.ensure(target);
    TextureSettings settings = readTextureSettings(target);
    settings.kind = TextureKind::Data;
    writeTextureSettings(target, settings);
    return id;
}

std::vector<AssetId> importOutdatedTextures(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed;
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::Texture || info->path.extension() == ".dds") continue;
        const fs::path target = assets.importedPath(info->id, ".tex");
        std::error_code ec;
        bool outdated = force || !fs::exists(target, ec);
        if (!outdated) {
            const auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || fs::last_write_time(metaOf(info->path), ec) > built;
        }
        if (!outdated) continue;
        TextureData texture;
        std::string error;
        if (importTexture(info->path, readTextureSettings(info->path), texture, &error) && writeTexture(target, texture, &error)) {
            logInfo("import: {} ({}x{}, {} mips)", info->relative, texture.width, texture.height, texture.mips.size());
            changed.push_back(info->id);
        } else {
            logError("import: {}: {}", info->relative, error);
        }
    }
    return changed;
}

}  // namespace me::shadergraph
