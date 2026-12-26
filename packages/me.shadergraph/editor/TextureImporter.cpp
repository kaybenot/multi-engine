#include "TextureImporter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>

#include <nlohmann/json.hpp>

#include "LightProfile.h"
#include "TextureCompression.h"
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

// Averaging normals makes them shorter: the smaller mips point as far as the full size again.
void normalizeMips(TextureData& t) {
    for (size_t m = 1; m < t.mips.size(); ++m)
        for (size_t i = 0; i + 3 < t.mips[m].size(); i += 4) {
            uint8_t* p = &t.mips[m][i];
            float n[3];
            for (int c = 0; c < 3; ++c) n[c] = static_cast<float>(p[c]) / 127.5f - 1.0f;
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length < 1e-3f) continue;
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(std::clamp((n[c] / length + 1.0f) * 127.5f + 0.5f, 0.0f, 255.0f));
        }
}

constexpr const char* kKinds[] = {"color", "normal", "data"};
constexpr const char* kCompressions[] = {"none", "low", "standard", "high"};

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
        const std::string compression = t.value("compression", "standard");
        for (int i = 0; i < 4; ++i)
            if (compression == kCompressions[i]) s.compression = static_cast<TextureCompression>(i);
        s.mipmaps = t.value("mipmaps", true);
        s.maxSize = std::clamp(t.value("maxSize", 4096), 1, 16384);
        s.alwaysSharp = t.value("alwaysSharp", false);
    }
    return s;
}

void writeTextureSettings(const fs::path& file, const TextureSettings& s) {
    nlohmann::json j;
    scene::readJson(metaOf(file), j);  // keep the guid
    j["texture"] = {{"kind", kKinds[static_cast<int>(s.kind)]},
                    {"compression", kCompressions[static_cast<int>(s.compression)]},
                    {"mipmaps", s.mipmaps},
                    {"maxSize", s.maxSize},
                    {"alwaysSharp", s.alwaysSharp}};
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
    if (file.extension() == ".ies" || file.extension() == ".IES") {
        LightProfile profile;
        if (!readLightProfile(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), profile, error)) return false;
        out = lightProfileTexture(profile);
        generateMips(out);
        return packHdr(out);
    }
    int w = 0, h = 0, channels = 0;
    const int size = static_cast<int>(bytes.size());
    const bool hdr = stbi_is_hdr_from_memory(bytes.data(), size) != 0;
    void* pixels = hdr ? static_cast<void*>(stbi_loadf_from_memory(bytes.data(), size, &w, &h, &channels, 4))
                       : static_cast<void*>(stbi_load_from_memory(bytes.data(), size, &w, &h, &channels, 4));
    if (!pixels) {
        if (error) *error = std::string("cannot decode the image: ") + stbi_failure_reason();
        return false;
    }
    out = TextureData{};
    out.width = static_cast<uint32_t>(w);
    out.height = static_cast<uint32_t>(h);
    out.srgb = !hdr && settings.kind == TextureKind::Color;
    out.whole = settings.alwaysSharp;
    const size_t values = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    if (hdr) {  // half floats from here on
        out.format = TextureFormat::RGBA16F;
        std::vector<uint8_t> halves(values * 2);
        for (size_t i = 0; i < values; ++i) {
            const uint16_t v = floatToHalf(std::max(static_cast<const float*>(pixels)[i], 0.0f));
            std::memcpy(&halves[i * 2], &v, 2);
        }
        out.mips.push_back(std::move(halves));
    } else {
        out.mips.emplace_back(static_cast<const uint8_t*>(pixels), static_cast<const uint8_t*>(pixels) + values);
    }
    stbi_image_free(pixels);

    // too big: the mips above the largest size allowed are left out
    const uint32_t most = static_cast<uint32_t>(settings.maxSize);
    if (settings.mipmaps || out.width > most || out.height > most) generateMips(out);
    while (out.mips.size() > 1 && (out.width > most || out.height > most)) {
        out.mips.erase(out.mips.begin());
        out.width = std::max(1u, out.width / 2);
        out.height = std::max(1u, out.height / 2);
    }
    if (!settings.mipmaps) out.mips.resize(1);

    const bool compress = settings.compression != TextureCompression::None && out.width >= 4 && out.height >= 4;  // (tiny ones: gradients, single colors)
    const TextureQuality quality = settings.compression == TextureCompression::High ? TextureQuality::High : TextureQuality::Normal;
    if (hdr) return compress ? compressTexture(out, TextureFormat::BC6H, quality, error) : packHdr(out);
    if (settings.kind == TextureKind::NormalMap) normalizeMips(out);
    if (!compress) return true;
    TextureFormat format = settings.kind == TextureKind::NormalMap ? TextureFormat::BC5 : TextureFormat::BC7;
    if (format == TextureFormat::BC7 && settings.compression == TextureCompression::Low) {
        bool opaque = true;  // BC1 has no alpha
        for (size_t i = 3; opaque && i < out.mips[0].size(); i += 4) opaque = out.mips[0][i] == 255;
        if (opaque) format = TextureFormat::BC1;
    }
    return compressTexture(out, format, quality, error);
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
        bool outdated = force || !textureFileIsCurrent(target);  // missing, or made by an earlier engine
        if (!outdated) {
            const auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || fs::last_write_time(metaOf(info->path), ec) > built;
        }
        if (!outdated) continue;
        TextureData texture;
        std::string error;
        if (importTexture(info->path, readTextureSettings(info->path), texture, &error) && writeTexture(target, texture, &error)) {
            logInfo("import: {} ({}x{}, {} mips, {}, {} KB)", info->relative, texture.width, texture.height, texture.mips.size(),
                    textureFormatName(texture.format), (texture.bytes() + 1023) / 1024);
            changed.push_back(info->id);
        } else {
            logError("import: {}: {}", info->relative, error);
        }
    }
    return changed;
}

}  // namespace me::shadergraph
