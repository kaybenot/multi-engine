#pragma once
// Taking the noise out of baked light: a map of texels (a lightmap page) goes in, one of the same size comes out.
// The work is done by a denoiser that some library brings: the editor has Open Image Denoise (editor/OidnDenoiser.h), games
// have none, because they do not bake lightmaps.
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "me/core/Export.h"

namespace me::lightbaking {

enum class DenoiseKind : uint32_t {
    Light,      // linear RGB light, any brightness (never negative)
    Direction,  // directional values from -1 to 1 for each color: the L1 harmonics divided by L0
};

struct DenoiseImage {
    DenoiseKind kind = DenoiseKind::Light;
    uint32_t width = 0, height = 0;
    std::span<const float> pixels;   // width * height * 3
    /// width * height, 0: no surface there. Such texels take the light around them, so that they do not darken their
    /// neighbours. Empty: every texel counts. Texels that are not finite are treated the same way.
    std::span<const uint8_t> valid;
};

/// pixels: width * height * 3, all finite; out has the same size. Called from any thread, one call at a time.
using Denoiser = std::function<bool(DenoiseKind kind, uint32_t width, uint32_t height, const float* pixels, float* out, std::string* error)>;

/// Whoever brings a denoiser sets it (empty: takes it away, after a call that is running has ended).
void setDenoiser(Denoiser denoiser);
bool hasDenoiser();

/// False with an error when there is no denoiser or it fails; out is then the image with its invalid texels filled, so a
/// bake can go on without denoising. False and an empty out: the sizes do not match. Blocks: call it from a worker thread.
/// Texels of different surfaces that touch in the image mix: keep some empty texels between them.
bool denoise(const DenoiseImage& image, std::vector<float>& out, std::string* error = nullptr);

/// Gives every texel with valid == 0 the average of the valid ones nearest to it (over ever larger blocks).
/// Nothing is valid: all zero.
void fillInvalidTexels(uint32_t width, uint32_t height, std::span<float> rgb, std::span<const uint8_t> valid);

}  // namespace me::lightbaking
