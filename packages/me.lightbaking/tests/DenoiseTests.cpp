// Tests of the denoiser: empty texels, a noisy gradient with Open Image Denoise, and what happens without a denoiser.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>

#include "OidnDenoiser.h"
#include "me/packages/Package.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::lightbaking;

namespace {

void testFill() {
    std::printf("empty texels\n");
    constexpr uint32_t W = 7, H = 5;  // no powers of two
    std::vector<float> rgb(W * H * 3, 99.0f);
    std::vector<uint8_t> valid(W * H, 0);
    valid[0] = valid[W * H - 1] = 1;
    for (size_t c = 0; c < 3; ++c) rgb[c] = 1.0f, rgb[(W * H - 1) * 3 + c] = 3.0f;
    fillInvalidTexels(W, H, rgb, valid);
    CHECK(rgb[0] == 1.0f && rgb[3] == 1.0f && rgb[W * 3] == 1.0f);  // next to the first
    CHECK(rgb[(W * H - 2) * 3] == 3.0f);
    for (const float v : rgb) CHECK(v >= 1.0f && v <= 3.0f);
    std::fill(valid.begin(), valid.end(), uint8_t{0});
    fillInvalidTexels(W, H, rgb, valid);
    CHECK(rgb[10] == 0.0f);
}

void testWithout() {
    std::printf("no denoiser\n");
    const std::vector<float> in{1, 2, 3, std::numeric_limits<float>::quiet_NaN(), 0, 0};
    std::vector<float> out;
    std::string error;
    CHECK(!hasDenoiser() && !denoise({.width = 2, .height = 1, .pixels = in}, out, &error) && !error.empty());
    CHECK(out == (std::vector<float>{1, 2, 3, 1, 2, 3}));  // the bake can go on with this
    CHECK(!denoise({.width = 3, .height = 1, .pixels = in}, out, &error) && out.empty());
    CHECK(!oidnDenoiser("no such folder"));
}

// Root of the mean squared error against `truth`.
double errorOf(const std::vector<float>& image, const std::vector<float>& truth, const std::vector<uint8_t>& valid) {
    double sum = 0;
    size_t n = 0;
    for (size_t i = 0; i < truth.size(); ++i)
        if (valid[i / 3]) sum += (image[i] - truth[i]) * (image[i] - truth[i]), ++n;
    return std::sqrt(sum / static_cast<double>(n));
}

void testOidn() {
    std::printf("Open Image Denoise\n");
    Denoiser oidn = oidnDenoiser(native::executableDirectory() / "oidn" / "lib");
    CHECK(static_cast<bool>(oidn));
    setDenoiser(std::move(oidn));
    constexpr uint32_t W = 200, H = 120;
    std::mt19937 random(7);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    for (const DenoiseKind kind : {DenoiseKind::Light, DenoiseKind::Direction}) {
        const bool light = kind == DenoiseKind::Light;
        std::vector<float> truth, in;
        std::vector<uint8_t> valid;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const float u = static_cast<float>(x) / W, v = static_cast<float>(y) / H;
                const bool shadow = u > 0.6f && v > 0.5f;  // an edge that has to stay
                const float t[3] = {light ? (shadow ? 100.0f : 1000.0f) * (0.3f + u) : (shadow ? -0.4f : 0.4f) * u, light ? 500.0f * (0.2f + v) : 0.3f * v, light ? 200.0f : -0.2f};
                valid.push_back(x < 90 || x > 96);  // a gap between two surfaces
                for (const float c : t) {
                    truth.push_back(c);
                    const float n = noise(random);
                    in.push_back(!valid.back() ? 1e9f : light ? std::max(0.0f, c * (1.0f + 0.4f * n)) : std::clamp(c + 0.2f * n, -1.0f, 1.0f));
                }
            }
        std::vector<float> out;
        std::string error;
        const bool ok = denoise({kind, W, H, in, valid}, out, &error);
        CHECK(ok && out.size() == in.size());
        if (!ok) {
            std::printf("  %s\n", error.c_str());
            continue;
        }
        const double before = errorOf(in, truth, valid), after = errorOf(out, truth, valid);
        std::printf("  %s: error %.4g before, %.4g after\n", light ? "light" : "direction", before, after);
        CHECK(after < before * 0.25);
    }
    setDenoiser({});
    CHECK(!hasDenoiser());
}

// --measure: how long a page of a lightmap takes.
int measure() {
    setDenoiser(oidnDenoiser(native::executableDirectory() / "oidn" / "lib"));
    std::mt19937 random(3);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    for (const uint32_t side : {512u, 1024u, 2048u}) {
        std::vector<float> in(size_t{side} * side * 3), out;
        for (size_t i = 0; i < in.size(); ++i) in[i] = std::max(0.0f, 100.0f * (1.0f + 0.4f * noise(random)));
        for (int run = 0; run < 2; ++run) {
            const auto start = std::chrono::steady_clock::now();
            std::string error;
            const bool ok = denoise({DenoiseKind::Light, side, side, in, {}}, out, &error);
            std::printf("  %u x %u: %.0f ms %s\n", side, side, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), ok ? "" : error.c_str());
        }
    }
    setDenoiser({});
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--measure") == 0) return measure();
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    testFill();
    testWithout();
    testOidn();
    return me::testing::report("denoise_tests");
}
