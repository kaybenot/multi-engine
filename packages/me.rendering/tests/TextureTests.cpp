// Texture data (me/assets/Texture.h) and its compression (editor/TextureCompression.h, docs/design/texture-compression.md): the
// numbers of HDR formats, files of this version and the first one, mips, how close compressed pictures stay to the original,
// and what a device without compressed textures gets.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "LightProfile.h"
#include "TextureCompression.h"
#include "me/assets/TextureFile.h"
#include "me/testing/Check.h"

using namespace me;

namespace {
namespace fs = std::filesystem;

fs::path workFolder() {
    const fs::path dir = fs::temp_directory_path() / "me_texture_tests";
    static const bool cleared = fs::remove_all(dir) != static_cast<std::uintmax_t>(-1);
    (void)cleared;
    return dir;
}

float noise(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 374761393u + y * 668265263u + seed * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

// Gradients, hard edges and grain.
TextureData picture(uint32_t w, uint32_t h, bool alpha, uint32_t layers = 1) {
    TextureData t;
    t.width = w;
    t.height = h;
    t.layers = layers;
    t.mips.emplace_back();
    for (uint32_t l = 0; l < layers; ++l)
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const float fx = static_cast<float>(x), fy = static_cast<float>(y), grain = noise(x, y, l) * 10.0f;
                const bool brick = (x / 13 + y / 7) % 2 == 0;
                const float c[3] = {(brick ? 170.0f : 60.0f) + 40.0f * std::sin(fx * 0.05f) + grain, (brick ? 90.0f : 70.0f) + 50.0f * std::cos(fy * 0.04f) + grain,
                                    100.0f + 60.0f * std::sin((fx + fy) * 0.03f + static_cast<float>(l)) + grain};
                for (float v : c) t.mips[0].push_back(static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f)));
                t.mips[0].push_back(alpha ? static_cast<uint8_t>(127.0f + 120.0f * std::sin(fx * 0.1f)) : 255);
            }
    return t;
}

// A sky with a small sun, dark ground with colored lamps: 0.01 to 40000.
TextureData panorama(uint32_t w, uint32_t h) {
    TextureData t;
    t.width = w;
    t.height = h;
    t.format = TextureFormat::RGBA16F;
    t.srgb = false;
    t.mips.emplace_back(size_t{w} * h * 8);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const float v = static_cast<float>(y) / static_cast<float>(h);
            float c[4] = {0.3f + v, 0.6f + v, 1.6f - v, 1.0f};
            if (v > 0.5f)
                for (int k = 0; k < 3; ++k) c[k] = 0.02f * (1.0f + noise(x, y, static_cast<uint32_t>(k)));
            const float dx = static_cast<float>(x) - static_cast<float>(w) * 0.3f, dy = static_cast<float>(y) - static_cast<float>(h) * 0.25f;
            if (dx * dx + dy * dy < 9.0f)
                for (int k = 0; k < 3; ++k) c[k] = 40000.0f - 5000.0f * static_cast<float>(k);
            if (y == h * 3 / 4 && x % 16 == 0) c[x / 16 % 3] = 300.0f;
            for (int k = 0; k < 4; ++k) {
                const uint16_t half = floatToHalf(c[k]);
                std::memcpy(&t.mips[0][(size_t{y} * w + x) * 8 + static_cast<size_t>(k) * 2], &half, 2);
            }
        }
    return t;
}

double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int channels) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); i += 4)
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c) sum += (double(a[i + c]) - b[i + c]) * (double(a[i + c]) - b[i + c]);
    const double mse = sum / (static_cast<double>(a.size() / 4) * channels);
    return mse > 0.0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
}

void testNumbers() {
    int wrong = 0;
    for (uint32_t h = 0; h < 0x10000; ++h) {
        if ((h & 0x7C00) == 0x7C00) continue;  // infinity, NaN
        const uint16_t back = floatToHalf(halfToFloat(static_cast<uint16_t>(h)));
        if (back != h) ++wrong;
    }
    CHECK(wrong == 0);
    CHECK(floatToHalf(1.0f) == 0x3C00 && floatToHalf(-2.0f) == 0xC000 && floatToHalf(65504.0f) == 0x7BFF);
    CHECK(floatToHalf(1e9f) == 0x7BFF && floatToHalf(NAN) == 0);
    CHECK(floatToHalf(1.0f + 1.0f / 4096.0f) == 0x3C00 && floatToHalf(1.0f + 3.0f / 2048.0f) == 0x3C02);  // to the nearest, ties to even
    float worst = 0.0f;
    for (float v = 1e-3f; v < 65000.0f; v *= 1.0137f) {
        const auto [r, g, b] = unpackRgb9e5(packRgb9e5(v, v * 0.5f, 0.0f));
        worst = std::max(worst, std::abs(r / v - 1.0f));
        CHECK(std::abs(g / v - 0.5f) < 0.003f && b == 0.0f);
    }
    CHECK(worst <= 1.0f / 512.0f);
    CHECK(unpackRgb9e5(packRgb9e5(1e9f, -1.0f, NAN))[0] == 65408.0f && unpackRgb9e5(packRgb9e5(1e9f, -1.0f, NAN))[1] == 0.0f);
}

bool same(const TextureData& a, const TextureData& b) {
    return a.width == b.width && a.height == b.height && a.layers == b.layers && a.cube == b.cube && a.format == b.format && a.srgb == b.srgb && a.mips == b.mips;
}

void testFiles() {
    const fs::path dir = workFolder();
    std::string error;
    for (uint32_t f = 0; f < kTextureFormats; ++f) {  // odd sizes, layers, a cube
        const auto format = static_cast<TextureFormat>(f);
        TextureData t;
        t.width = 13;
        t.height = f % 2 ? 13 : 6;
        t.layers = f % 2 ? 6 : 3;
        t.cube = f % 2 == 1;
        t.format = format;
        t.srgb = f == 0;
        for (uint32_t w = t.width, h = t.height;; w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
            t.mips.emplace_back(static_cast<size_t>(textureLevelBytes(format, w, h) * t.layers), static_cast<uint8_t>(40 + t.mips.size()));
            if (w == 1 && h == 1) break;
        }
        const fs::path file = dir / (std::string(textureFormatName(format)) + ".tex");
        CHECK(writeTexture(file, t, &error));
        TextureData r;
        CHECK(readTexture(file, r, &error));
        CHECK(same(t, r) && !r.flat() && r.bytes() == t.bytes());
        CHECK(textureFileIsCurrent(file));
        fs::resize_file(file, fs::file_size(file) - 1);
        CHECK(!readTexture(file, r, &error) && r.mips.empty());
    }
    // a file of version 1: magic, version, width, height, sRGB, mips, then size and texels of each
    const fs::path old = dir / "old.tex";
    {
        std::ofstream out(old, std::ios::binary);
        const uint32_t head[] = {0x5845544D, 1, 2, 1, 1, 2, 8};
        out.write(reinterpret_cast<const char*>(head), sizeof head);
        const uint8_t full[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        out.write(reinterpret_cast<const char*>(full), 8);
        const uint32_t four = 4;
        out.write(reinterpret_cast<const char*>(&four), 4);
        out.write(reinterpret_cast<const char*>(full), 4);
    }
    TextureData t;
    CHECK(readTexture(old, t, &error));
    CHECK(t.width == 2 && t.height == 1 && t.srgb && t.flat() && t.format == TextureFormat::RGBA8 && t.mips.size() == 2 && t.mips[0][7] == 8 && t.mips[1][3] == 4);
    CHECK(!textureFileIsCurrent(old) && !textureFileIsCurrent(dir / "missing.tex"));
}

void testMips() {
    TextureData t = panorama(64, 32);
    generateMips(t);
    CHECK(t.mips.size() == 7 && t.mips.back().size() == 8);
    double sum = 0.0;
    for (size_t i = 0; i < t.mips[0].size(); i += 8) {
        uint16_t h;
        std::memcpy(&h, &t.mips[0][i], 2);
        sum += halfToFloat(h);
    }
    uint16_t last;
    std::memcpy(&last, t.mips.back().data(), 2);
    CHECK(std::abs(halfToFloat(last) / (sum / (64 * 32)) - 1.0) < 0.01);  // the sun's light is still there

    TextureData layers;  // each layer by itself
    layers.width = layers.height = 2;
    layers.layers = 2;
    layers.srgb = false;
    layers.mips.emplace_back(16, uint8_t{10});
    layers.mips[0].insert(layers.mips[0].end(), 16, uint8_t{200});
    generateMips(layers);
    CHECK(layers.mips.size() == 2 && layers.mips[1].size() == 8 && layers.mips[1][0] == 10 && layers.mips[1][4] == 200);
}

void testCompression() {
    std::string error;
    struct Case {
        TextureFormat format;
        TextureQuality quality;
        bool alpha;
        int channels;
        double least;  // dB
    };
    const Case cases[] = {{TextureFormat::BC1, TextureQuality::Normal, false, 3, 33.0},
                          {TextureFormat::BC7, TextureQuality::Normal, false, 4, 42.0},
                          {TextureFormat::BC7, TextureQuality::High, false, 4, 42.0},
                          {TextureFormat::BC7, TextureQuality::Normal, true, 4, 37.0},
                          {TextureFormat::BC5, TextureQuality::Normal, false, 2, 42.0}};
    for (const Case& c : cases) {
        TextureData t = picture(125, 90, c.alpha, 2);  // (the last blocks are partly used)
        generateMips(t);
        TextureData packed = t;
        CHECK(compressTexture(packed, c.format, c.quality, &error));
        CHECK(packed.format == c.format && packed.mips.size() == t.mips.size());
        CHECK(packed.mips[0].size() == textureLevelBytes(c.format, 125, 90) * 2);
        const std::vector<uint8_t> first = texturePixels(packed, 1);
        CHECK(first.size() == size_t{62} * 45 * 4);
        TextureData back = packed;
        CHECK(decompressTexture(back) && back.format == TextureFormat::RGBA8);
        CHECK(back.mips[1].size() == t.mips[1].size() && std::equal(first.begin(), first.end(), back.mips[1].begin()));
        const double full = psnr(t.mips[0], back.mips[0], c.channels), small = psnr(t.mips[2], back.mips[2], c.channels);
        std::printf("  %s%s%s: %.1f dB, mip 2 %.1f dB\n", textureFormatName(c.format), c.alpha ? " with alpha" : "", c.quality == TextureQuality::High ? " high" : "", full, small);
        CHECK(full > c.least && small > c.least - 6.0);
    }
    TextureData t = picture(8, 8, false);
    CHECK(!compressTexture(t, TextureFormat::BC6H, TextureQuality::Normal, &error) && !compressTexture(t, TextureFormat::RGB9E5, TextureQuality::Normal, &error));
    CHECK(t.format == TextureFormat::RGBA8);

    // a normal map: z comes back from x and y
    TextureData normals;
    normals.width = normals.height = 64;
    normals.srgb = false;
    normals.mips.emplace_back();
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const float nx = 0.6f * std::sin(static_cast<float>(x) * 0.2f), ny = 0.5f * std::cos(static_cast<float>(y) * 0.15f);
            for (float v : {nx, ny, std::sqrt(1.0f - nx * nx - ny * ny)}) normals.mips[0].push_back(static_cast<uint8_t>((v + 1.0f) * 127.5f + 0.5f));
            normals.mips[0].push_back(255);
        }
    TextureData packed = normals;
    CHECK(compressTexture(packed, TextureFormat::BC5));
    CHECK(psnr(normals.mips[0], texturePixels(packed, 0), 3) > 45.0);
}

// How far two HDR pictures are apart, in stops (powers of two; differences below 0.001 do not count), and their mean brightness.
struct HdrError {
    double stops = 0.0, brightness = 0.0;
};
HdrError hdrError(const TextureData& half, const TextureData& packed) {
    double sum = 0.0, a = 0.0, b = 0.0;
    const size_t n = half.mips[0].size() / 8;
    for (size_t i = 0; i < n; ++i) {
        uint16_t h[4];
        uint32_t p;
        std::memcpy(h, &half.mips[0][i * 8], 8);
        std::memcpy(&p, &packed.mips[0][i * 4], 4);
        const auto c = unpackRgb9e5(p);
        for (size_t k = 0; k < 3; ++k) {
            const double from = halfToFloat(h[k]), to = c[k];
            const double d = std::log2((to + 0.001) / (from + 0.001));
            sum += d * d;
            a += from;
            b += to;
        }
    }
    return {std::sqrt(sum / static_cast<double>(n * 3)), b / a};
}

void testHdr() {
    double before = 1e9;
    for (const TextureQuality quality : {TextureQuality::Normal, TextureQuality::High}) {
        const TextureData t = panorama(256, 128);
        TextureData packed = t;
        CHECK(compressTexture(packed, TextureFormat::BC6H, quality));
        CHECK(packed.bytes() * 8 == t.bytes());
        TextureData back = packed;
        CHECK(decompressTexture(back) && back.format == TextureFormat::RGB9E5);
        const HdrError e = hdrError(t, back);
        std::printf("  BC6H%s: %.3f stops, brightness x %.4f\n", quality == TextureQuality::High ? " high" : "", e.stops, e.brightness);
        CHECK(e.stops < 0.15 && std::abs(e.brightness - 1.0) < 0.01);
        CHECK(e.stops <= before * 1.001);
        before = e.stops;
        // the sun in its middle: far brighter than a 1 cut to 8 bits
        uint32_t sun;
        std::memcpy(&sun, &back.mips[0][(size_t{32} * 256 + 76) * 4], 4);
        CHECK(std::abs(unpackRgb9e5(sun)[0] / 40000.0f - 1.0f) < 0.02f);
    }
    // one color per block: as good as exact, from the smallest to the largest
    for (float v = 1e-4f; v < 60000.0f; v *= 3.7f) {
        TextureData t;
        t.width = t.height = 4;
        t.format = TextureFormat::RGBA16F;
        t.srgb = false;
        t.mips.emplace_back(128);
        const uint16_t c[4] = {floatToHalf(v), floatToHalf(v * 0.3f), floatToHalf(std::min(v * 2.0f, 65000.0f)), 0x3C00};
        for (size_t i = 0; i < 16; ++i) std::memcpy(&t.mips[0][i * 8], c, 8);
        TextureData packed = t;
        CHECK(compressTexture(packed, TextureFormat::BC6H) && decompressTexture(packed));
        const double stops = hdrError(t, packed).stops;
        if (stops >= 0.02) std::printf("  %g: %.4f stops\n", v, stops);
        CHECK(stops < 0.02);
    }
    // uncompressed HDR
    TextureData t = panorama(64, 32), packed = t;
    CHECK(packHdr(packed) && packed.format == TextureFormat::RGB9E5 && packed.bytes() * 2 == t.bytes());
    CHECK(hdrError(t, packed).stops < 0.2);  // (a red lamp: its weak channels share the exponent)
    // looked at as a picture: cut at white
    const std::vector<uint8_t> shown = texturePixels(packed, 0);
    CHECK(shown.size() == 64 * 32 * 4 && shown[(size_t{8} * 64 + 19) * 4] == 255 && shown[(size_t{31} * 64) * 4] < 60);
}

void testDevices() {
    const fs::path file = workFolder() / "device.tex";
    TextureData t = picture(30, 20, false);
    CHECK(compressTexture(t, TextureFormat::BC7) && writeTexture(file, t));
    TextureData r;
    CHECK(blockSupport() == BlockSupport::Any);
    CHECK(readTextureForDevice(file, r) && r.format == TextureFormat::BC7);
    setBlockSupport(BlockSupport::Multiples);  // 30 is no multiple of 4
    CHECK(readTextureForDevice(file, r) && r.format == TextureFormat::RGBA8 && r.mips[0].size() == 30 * 20 * 4 && r.srgb);
    t = picture(32, 20, false);
    CHECK(compressTexture(t, TextureFormat::BC7) && writeTexture(file, t));
    CHECK(readTextureForDevice(file, r) && r.format == TextureFormat::BC7);
    setBlockSupport(BlockSupport::None);
    CHECK(readTextureForDevice(file, r) && r.format == TextureFormat::RGBA8);
    t = panorama(32, 16);
    CHECK(compressTexture(t, TextureFormat::BC6H) && writeTexture(file, t));
    CHECK(readTextureForDevice(file, r) && r.format == TextureFormat::RGB9E5 && !r.srgb);
    setBlockSupport(BlockSupport::Any);
}

// ---- light profiles (.ies)
// A lamp measured in one plane: bright to 30 degrees, dark past 40.
const char* const kNarrowLamp =
    "IESNA:LM-63-2002\r\n[TEST] none\r\nTILT=NONE\r\n1 1000 1 5 1 1 2 0 0 0\r\n1 1 10\r\n0 30 40 90 180\r\n0\r\n500 500 0 0 0\r\n";
// One that shines to one side: four planes, all around.
const char* const kSideLamp =
    "IESNA91\nTILT=INCLUDE\n1\n2\n0 90\n1.0 0.5\n1 1000 1.0 3 5 1 1 0.1, 0.1, 0\n1 1 50\n0 90 180\n0 90 180 270 360\n"
    "100 100 100\n10 10 10\n10 10 10\n10 10 10\n100 100 100\n";

void testLightProfiles() {
    LightProfile p;
    std::string error;
    CHECK(readLightProfile(kNarrowLamp, p, &error));
    CHECK(p.vertical.size() == 5 && p.horizontal.size() == 1 && p.most == 500.0f);
    CHECK(p.at(0, 0) == 500.0f && p.at(20, 123) == 500.0f && std::abs(p.at(35, 77) - 250.0f) < 0.1f && p.at(120, 0) == 0.0f);
    CHECK(readLightProfile(kSideLamp, p, &error));
    CHECK(p.horizontal.size() == 5 && p.at(45, 0) == 100.0f && std::abs(p.at(45, 45) - 55.0f) < 0.1f && p.at(45, 180) == 10.0f && std::abs(p.at(45, -45) - 55.0f) < 0.1f);
    // measured in a quarter, a half, the other half: the rest is its mirror image
    const auto lamp = [](const std::string& planes, const std::string& values) {
        const auto count = std::count(planes.begin(), planes.end(), ' ') + 1;
        return "TILT=NONE\n1 -1 1 2 " + std::to_string(count) + " 1 1 0 0 0\n1 1 1\n0 90\n" + planes + "\n" + values + "\n";
    };
    CHECK(readLightProfile(lamp("0 90", "10 10 20 20"), p) && p.at(10, 180) == 10.0f && p.at(10, 270) == 20.0f && std::abs(p.at(10, 135) - 15.0f) < 0.01f);
    CHECK(p.at(100, 0) == 0.0f);  // (nothing was measured upwards)
    CHECK(readLightProfile(lamp("0 90 180", "10 10 20 20 30 30"), p) && p.at(10, 270) == 20.0f && p.at(10, 180) == 30.0f);
    CHECK(readLightProfile(lamp("90 180 270", "10 10 20 20 30 30"), p) && p.at(10, 0) == 20.0f && p.at(10, 90) == 10.0f && p.at(10, 270) == 30.0f);
    // broken files say so
    for (const std::string& bad : {std::string(""), std::string("a picture"), std::string("TILT=NONE"), std::string("TILT=NONE\n1 2 3"), std::string(kNarrowLamp).substr(0, 95),
                                   std::string("TILT=NONE\n1 1 1 2 1 2 1 0 0 0\n1 1 1\n0 90\n0\n1 1\n"),    // type B
                                   std::string("TILT=NONE\n1 1 1 2 1 1 1 0 0 0\n1 1 1\n90 0\n0\n1 1\n"),    // angles that go back
                                   std::string("TILT=NONE\n1 1 1 2 1 1 1 0 0 0\n1 1 1\n0 90\n0\n0 0\n"),    // no light
                                   std::string("TILT=NONE\n1 1 1 1e9 1e9 1 1 0 0 0\n1 1 1\n0 90\n0\n0 0\n")}) {
        error.clear();
        CHECK(!readLightProfile(bad, p, &error) && !error.empty());
    }
    // the texture: the lower edge is the axis; written and read back it is still a light profile
    CHECK(readLightProfile(kNarrowLamp, p));
    TextureData t = lightProfileTexture(p), back;
    generateMips(t);
    CHECK(t.lightProfile && !t.srgb && t.height == 256 && t.mips.size() == 9);
    const auto row = [&](size_t y) {
        uint16_t v = 0;
        std::memcpy(&v, &t.mips[0][y * t.width * 8], 2);
        return halfToFloat(v);
    };
    CHECK(row(255) == 1.0f && row(220) == 1.0f && std::abs(row(206) - 0.52f) < 0.05f && row(190) == 0.0f && row(0) == 0.0f);
    const fs::path file = workFolder() / "lamp.tex";
    CHECK(writeTexture(file, t) && readTexture(file, back) && back.lightProfile && back.mips == t.mips);
    CHECK(packHdr(t) && t.lightProfile);
}

// A file read level by level (texture streaming): what the whole file gives, whatever the device can sample.
void testLevels() {
    std::printf("levels of a file\n");
    std::string error;
    const auto compare = [&](const fs::path& path, uint32_t tail) {
        TextureFile f;
        TextureData whole, levels;
        CHECK(readTextureFile(path, f, &error) && readTextureForDevice(path, whole, &error));
        CHECK(f.levels == whole.mips.size() && f.tailLevel == tail && f.format == whole.format && f.width == whole.width && f.height == whole.height);
        CHECK(f.tail.mips.size() == f.levels - f.tailLevel && f.canStart(f.tailLevel) && f.canStart(0));
        uint64_t bytes = 0;
        for (uint32_t l = f.levels; l-- > 0;) {
            CHECK(f.levelBytes(l) == whole.mips[l].size() && f.bytesFrom(l) == (bytes += whole.mips[l].size()));
            std::vector<uint8_t> one(whole.mips[l].size()), rows(whole.mips[l].size());
            CHECK(readTextureLevel(f, l, one.data(), &error) && one == whole.mips[l]);
            for (uint32_t r = 0; r < f.levelRows(l); r += 7) CHECK(readTextureRows(f, l, r, std::min(7u, f.levelRows(l) - r), rows.data(), &error));
            CHECK(rows == whole.mips[l]);
            if (l >= f.tailLevel) CHECK(f.tail.mips[l - f.tailLevel] == whole.mips[l]);
        }
        CHECK(readTextureLevels(f, levels, &error) && levels.mips == whole.mips && levels.srgb == whole.srgb);
    };
    const fs::path plain = workFolder() / "levels.tex", packed = workFolder() / "levels_bc7.tex", odd = workFolder() / "levels_odd.tex", small = workFolder() / "levels_small.tex";
    TextureData t = picture(512, 256, false);
    generateMips(t);
    CHECK(writeTexture(plain, t));
    compare(plain, 2);
    CHECK(compressTexture(t, TextureFormat::BC7) && writeTexture(packed, t));
    compare(packed, 2);
    t = picture(500, 300, false);  // 250 x 150 has no whole blocks: WebGPU cannot start with it
    generateMips(t);
    CHECK(compressTexture(t, TextureFormat::BC1) && writeTexture(odd, t));
    compare(odd, 0);  // (at most kSmallBytes: nothing but tail)
    t = picture(1000, 600, false);
    generateMips(t);
    CHECK(compressTexture(t, TextureFormat::BC7) && writeTexture(odd, t));
    TextureFile f;
    CHECK(readTextureFile(odd, f, &error) && f.canStart(1) && f.canStart(3));
    setBlockSupport(BlockSupport::Multiples);
    CHECK(readTextureFile(odd, f, &error) && f.canStart(0) && f.canStart(1) && !f.canStart(2) && f.canStart(f.tailLevel));
    compare(packed, 2);
    setBlockSupport(BlockSupport::None);  // unpacked while it is read
    compare(packed, 2);
    setBlockSupport(BlockSupport::Any);
    t = picture(64, 64, false);
    generateMips(t);
    t.whole = true;
    CHECK(writeTexture(small, t));
    compare(small, 0);
    TextureData back;
    CHECK(readTexture(small, back) && back.whole);
    // layers are not read level by level; a file cut short is an error, not a crash
    t = picture(64, 64, false, 3);
    CHECK(writeTexture(small, t) && readTextureFile(small, f, &error) && f.levels == 0);
    fs::resize_file(plain, fs::file_size(plain) / 2);
    CHECK(!readTextureFile(plain, f, &error) && !error.empty());
    CHECK(!readTextureFile(workFolder() / "nothing.tex", f, &error));
}

}  // namespace

int main() {
    testLevels();
    testNumbers();
    testFiles();
    testMips();
    testCompression();
    testHdr();
    testDevices();
    testLightProfiles();
    return me::testing::report("texture_tests");
}
