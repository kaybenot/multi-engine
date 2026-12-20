#include "me/terrain/TerrainHeightmap.h"
#include "me/core/VirtualFiles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>

// PNG decoding only, private to this library
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace me {
namespace fs = std::filesystem;

namespace {

bool isPng(const fs::path& file) {
    std::string ext = file.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".png";
}

bool readFile(const fs::path& file, std::vector<uint8_t>& out, std::string* error) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// ---- PNG writing: the image data in stored (uncompressed) deflate blocks

uint32_t crc32(const uint8_t* data, size_t size, uint32_t crc = 0) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

void putBigEndian(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
}

void chunk(std::vector<uint8_t>& png, const char type[4], const std::vector<uint8_t>& data) {
    putBigEndian(png, static_cast<uint32_t>(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    putBigEndian(png, crc32(png.data() + start, png.size() - start));
}

std::vector<uint8_t> encodePng16(const Heightmap& map) {
    // scanlines: filter byte 0, then big endian samples
    std::vector<uint8_t> raw;
    raw.reserve((size_t{map.width} * 2 + 1) * map.height);
    for (uint32_t y = 0; y < map.height; ++y) {
        raw.push_back(0);
        for (uint32_t x = 0; x < map.width; ++x) {
            const uint16_t v = map.values[size_t{y} * map.width + x];
            raw.push_back(static_cast<uint8_t>(v >> 8));
            raw.push_back(static_cast<uint8_t>(v & 0xFFu));
        }
    }
    std::vector<uint8_t> z{0x78, 0x01};  // zlib header: deflate, no preset dictionary
    for (size_t at = 0; at < raw.size() || raw.empty();) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n & 0xFFu));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n & 0xFFu));
        z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFFu));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at), raw.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
        if (last) break;
    }
    uint32_t a = 1, b = 0;  // adler-32
    for (uint8_t c : raw) {
        a = (a + c) % 65521u;
        b = (b + a) % 65521u;
    }
    putBigEndian(z, (b << 16) | a);
    std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> header;
    putBigEndian(header, map.width);
    putBigEndian(header, map.height);
    header.insert(header.end(), {16, 0, 0, 0, 0});  // 16 bits, grayscale, deflate, adaptive filters, no interlace
    chunk(png, "IHDR", header);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return png;
}

float valueAt(const Heightmap& m, int x, int y) {
    x = std::clamp(x, 0, static_cast<int>(m.width) - 1);
    y = std::clamp(y, 0, static_cast<int>(m.height) - 1);
    return static_cast<float>(m.values[static_cast<size_t>(y) * m.width + static_cast<size_t>(x)]);
}

}  // namespace

bool readHeightmap(const fs::path& file, Heightmap& out, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!readFile(file, bytes, error)) return false;
    if (isPng(file)) {
        int w = 0, h = 0, channels = 0;
        stbi_us* pixels = stbi_load_16_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 1);
        if (!pixels) {
            if (error) *error = file.string() + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "not a PNG image");
            return false;
        }
        out.width = static_cast<uint32_t>(w);
        out.height = static_cast<uint32_t>(h);
        out.values.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h));
        stbi_image_free(pixels);
        return true;
    }
    const size_t samples = bytes.size() / 2;
    const auto side = static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(samples))));
    if (side < 2 || size_t{side} * side * 2 != bytes.size()) {
        if (error) *error = file.string() + ": not a square 16-bit raw heightmap";
        return false;
    }
    out.width = out.height = side;
    out.values.resize(samples);
    for (size_t i = 0; i < samples; ++i) out.values[i] = static_cast<uint16_t>(bytes[i * 2] | (bytes[i * 2 + 1] << 8));
    return true;
}

bool writeHeightmap(const fs::path& file, const Heightmap& map, std::string* error) {
    if (map.width == 0 || map.height == 0 || map.values.size() != size_t{map.width} * map.height) {
        if (error) *error = "empty heightmap";
        return false;
    }
    std::vector<uint8_t> bytes;
    if (isPng(file)) {
        bytes = encodePng16(map);
    } else {
        bytes.resize(map.values.size() * 2);
        for (size_t i = 0; i < map.values.size(); ++i) {
            bytes[i * 2] = static_cast<uint8_t>(map.values[i] & 0xFFu);
            bytes[i * 2 + 1] = static_cast<uint8_t>(map.values[i] >> 8);
        }
    }
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

float sampleHeightmap(const Heightmap& m, float u, float v, const HeightmapSettings& s) {
    if (m.width == 0 || m.height == 0) return s.minHeight;
    if (s.flipX) u = 1.0f - u;
    if (s.flipZ) v = 1.0f - v;
    const float x = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(m.width - 1), y = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(m.height - 1);
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const float tx = x - static_cast<float>(x0), ty = y - static_cast<float>(y0);
    const float top = valueAt(m, x0, y0) + (valueAt(m, x0 + 1, y0) - valueAt(m, x0, y0)) * tx;
    const float bottom = valueAt(m, x0, y0 + 1) + (valueAt(m, x0 + 1, y0 + 1) - valueAt(m, x0, y0 + 1)) * tx;
    return s.minHeight + (top + (bottom - top) * ty) / 65535.0f * (s.maxHeight - s.minHeight);
}

std::vector<float> heightmapToHeights(const Heightmap& map, uint32_t resolution, const HeightmapSettings& settings) {
    std::vector<float> out(size_t{resolution} * resolution);
    const float inv = resolution > 1 ? 1.0f / static_cast<float>(resolution - 1) : 0.0f;
    for (uint32_t z = 0; z < resolution; ++z)
        for (uint32_t x = 0; x < resolution; ++x)
            out[size_t{z} * resolution + x] = sampleHeightmap(map, static_cast<float>(x) * inv, static_cast<float>(z) * inv, settings);
    return out;
}

Heightmap heightsToHeightmap(const std::vector<float>& heights, uint32_t resolution, HeightmapSettings& s, bool autoRange) {
    Heightmap m;
    if (heights.size() != size_t{resolution} * resolution || heights.empty()) return m;
    if (autoRange) {
        s.minHeight = *std::min_element(heights.begin(), heights.end());
        s.maxHeight = *std::max_element(heights.begin(), heights.end());
    }
    const float range = std::max(s.maxHeight - s.minHeight, 1e-3f);
    m.width = m.height = resolution;
    m.values.resize(heights.size());
    for (uint32_t z = 0; z < resolution; ++z)
        for (uint32_t x = 0; x < resolution; ++x) {
            const uint32_t sx = s.flipX ? resolution - 1 - x : x, sz = s.flipZ ? resolution - 1 - z : z;
            const float t = std::clamp((heights[size_t{sz} * resolution + sx] - s.minHeight) / range, 0.0f, 1.0f);
            m.values[size_t{z} * resolution + x] = static_cast<uint16_t>(std::lround(t * 65535.0f));
        }
    return m;
}

}  // namespace me
