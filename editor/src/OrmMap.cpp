#include "me/editor/OrmMap.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include <SDL3/SDL_surface.h>

#include "me/editor/Platform.h"

// stb_image comes with assimp (contrib/stb). Static: its symbols stay private to this file.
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

namespace me::editor {
namespace fs = std::filesystem;

namespace {
struct Channel {
    int width = 0, height = 0;
    std::vector<uint8_t> values;

    // The value at a place of the picture (0..1), between the pixels around it.
    float at(float u, float v) const {
        const float x = std::clamp(u * static_cast<float>(width) - 0.5f, 0.0f, static_cast<float>(width - 1));
        const float y = std::clamp(v * static_cast<float>(height) - 0.5f, 0.0f, static_cast<float>(height - 1));
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y), x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        const auto value = [&](int px, int py) { return static_cast<float>(values[static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px)]); };
        return std::lerp(std::lerp(value(x0, y0), value(x1, y0), fx), std::lerp(value(x0, y1), value(x1, y1), fx), fy);
    }
};

bool readChannel(const OrmSource& source, Channel& out, std::string* error) {
    std::vector<uint8_t> bytes = source.data;
    if (bytes.empty()) {
        std::ifstream in(source.file, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    int channels = 0;
    stbi_uc* pixels = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &out.width, &out.height, &channels, 4);
    if (!pixels) {
        if (error) *error = "cannot read the image " + pathToUtf8(source.file.filename()) + (bytes.empty() ? "" : std::string(": ") + stbi_failure_reason());
        return false;
    }
    const size_t count = static_cast<size_t>(out.width) * static_cast<size_t>(out.height);
    const auto channel = static_cast<size_t>(std::clamp(source.channel, 0, 3));
    out.values.resize(count);
    for (size_t i = 0; i < count; ++i) out.values[i] = source.invert ? static_cast<uint8_t>(255 - pixels[i * 4 + channel]) : pixels[i * 4 + channel];
    stbi_image_free(pixels);
    return true;
}
}  // namespace

bool writeOrmMap(const OrmSources& sources, const fs::path& target, std::string* error) {
    const OrmSource* const from[4] = {&sources.occlusion, &sources.roughness, &sources.metallic, &sources.height};
    Channel channels[4];
    int width = 1, height = 1;
    for (int c = 0; c < 4; ++c) {
        if (from[c]->empty()) continue;
        if (!readChannel(*from[c], channels[c], error)) return false;
        width = std::max(width, channels[c].width);
        height = std::max(height, channels[c].height);
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 255);
    for (size_t c = 0; c < 4; ++c) {
        const Channel& in = channels[c];
        if (in.values.empty()) continue;
        if (in.width == width && in.height == height) {
            for (size_t i = 0; i < in.values.size(); ++i) rgba[i * 4 + c] = in.values[i];
            continue;
        }
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                rgba[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4 + c] = static_cast<uint8_t>(
                    in.at((static_cast<float>(x) + 0.5f) / static_cast<float>(width), (static_cast<float>(y) + 0.5f) / static_cast<float>(height)) + 0.5f);
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, rgba.data(), width * 4);
    const bool ok = surface && SDL_SavePNG(surface, pathToUtf8(target).c_str());
    if (!ok && error) *error = "cannot write " + pathToUtf8(target) + ": " + SDL_GetError();
    if (surface) SDL_DestroySurface(surface);
    return ok;
}

}  // namespace me::editor
