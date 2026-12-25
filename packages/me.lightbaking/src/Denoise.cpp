#include "me/lightbaking/Denoise.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace me::lightbaking {
namespace {
struct Shared {
    std::mutex mutex;
    Denoiser denoiser;
};
Shared& shared() {
    static Shared s;
    return s;
}
}  // namespace

void setDenoiser(Denoiser denoiser) {
    std::lock_guard lock(shared().mutex);
    shared().denoiser = std::move(denoiser);
}

bool hasDenoiser() {
    std::lock_guard lock(shared().mutex);
    return static_cast<bool>(shared().denoiser);
}

void fillInvalidTexels(uint32_t width, uint32_t height, std::span<float> rgb, std::span<const uint8_t> valid) {
    const size_t count = size_t{width} * height;
    if (!count || rgb.size() != count * 3 || valid.size() != count) return;
    if (std::find(valid.begin(), valid.end(), uint8_t{0}) == valid.end()) return;
    // Averages of the valid texels in 2 x 2, 4 x 4, ... blocks; a hole reads the smallest block that has any.
    struct Level {
        uint32_t width, height;
        std::vector<float> rgbw;  // average, and 1 when the block has a valid texel
    };
    std::vector<Level> levels;
    levels.push_back({width, height, std::vector<float>(count * 4)});
    for (size_t i = 0; i < count; ++i)
        if (valid[i]) {
            for (size_t c = 0; c < 3; ++c) levels[0].rgbw[i * 4 + c] = rgb[i * 3 + c];
            levels[0].rgbw[i * 4 + 3] = 1.0f;
        }
    while (levels.back().width > 1 || levels.back().height > 1) {
        const Level& from = levels.back();
        Level to{(from.width + 1) / 2, (from.height + 1) / 2, {}};
        to.rgbw.resize(size_t{to.width} * to.height * 4);
        for (uint32_t y = 0; y < to.height; ++y)
            for (uint32_t x = 0; x < to.width; ++x) {
                float sum[4] = {};
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                        if (sx >= from.width || sy >= from.height) continue;
                        const float* t = &from.rgbw[(size_t{sy} * from.width + sx) * 4];
                        if (t[3] > 0.0f)
                            for (size_t c = 0; c < 4; ++c) sum[c] += t[c];
                    }
                float* out = &to.rgbw[(size_t{y} * to.width + x) * 4];
                if (sum[3] > 0.0f) {
                    for (size_t c = 0; c < 3; ++c) out[c] = sum[c] / sum[3];
                    out[3] = 1.0f;
                }
            }
        levels.push_back(std::move(to));
    }
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            const size_t i = size_t{y} * width + x;
            if (valid[i]) continue;
            for (size_t c = 0; c < 3; ++c) rgb[i * 3 + c] = 0.0f;
            for (size_t l = 1; l < levels.size(); ++l) {
                const float* t = &levels[l].rgbw[(size_t{y >> l} * levels[l].width + (x >> l)) * 4];
                if (t[3] <= 0.0f) continue;
                for (size_t c = 0; c < 3; ++c) rgb[i * 3 + c] = t[c];
                break;
            }
        }
}

bool denoise(const DenoiseImage& image, std::vector<float>& out, std::string* error) {
    out.clear();
    const size_t count = size_t{image.width} * image.height;
    if (!count || image.pixels.size() != count * 3 || (!image.valid.empty() && image.valid.size() != count)) {
        if (error) *error = "the image to denoise does not have the size it says";
        return false;
    }
    std::vector<float> in(image.pixels.begin(), image.pixels.end());
    std::vector<uint8_t> valid(count, 1);
    for (size_t i = 0; i < count; ++i) {
        const float* p = &in[i * 3];
        valid[i] = (image.valid.empty() || image.valid[i]) && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
    }
    fillInvalidTexels(image.width, image.height, in, valid);
    {
        std::lock_guard lock(shared().mutex);
        if (shared().denoiser) {
            out.resize(count * 3);
            if (shared().denoiser(image.kind, image.width, image.height, in.data(), out.data(), error)) return true;
        } else if (error) {
            *error = "there is no denoiser: it is part of the editor";
        }
    }
    out = std::move(in);
    return false;
}

}  // namespace me::lightbaking
