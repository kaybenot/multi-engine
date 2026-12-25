#pragma once
// The picture of a reflection probe as the editor bakes it (.reflectionprobe files; docs/design/reflection-probes.md): a cube
// of RGBA half floats, prefiltered. rgb = luminance in nits x kReflectionProbeScale, alpha = how much of it something stands
// in front of the sky (0: the sky, which is added while drawing, so it follows the time of day). Along the probe's own axes, so
// a baked room can be placed and turned anywhere. Sides in the order +X -X +Y -Y +Z -Z.
//
// Every mip is half the size of the one before, down to 4 x 4 pixels a side, which holds roughness 1. What roughness a mip
// holds depends on its size alone (reflectionProbeRoughness), so a cube of another resolution has the same mips and more or
// fewer sharp ones before them.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace me {

inline constexpr float kReflectionProbeScale = 0.001f;
inline constexpr uint32_t kReflectionProbeMinResolution = 16;

/// The mips of a cube of this resolution (a power of two): down to 4 pixels a side.
uint32_t reflectionProbeMips(uint32_t resolution);
/// The perceptual roughness a mip of `size` pixels a side holds (meReflectionProbeMip in me_reflectionprobes.slang is the inverse).
float reflectionProbeRoughness(uint32_t size);

/// A .reflectionprobe file in memory.
struct ReflectionProbeAsset {
    uint32_t resolution = 0;                   // pixels along a side of mip 0, a power of two
    std::vector<std::vector<uint16_t>> mips;  // per mip: 6 sides x size x size x RGBA, half floats
    /// Bytes of a mip.
    static size_t mipBytes(uint32_t size) { return size_t{6} * size * size * 8; }
};

bool readReflectionProbe(const std::filesystem::path& file, ReflectionProbeAsset& out, std::string* error = nullptr);
bool writeReflectionProbe(const std::filesystem::path& file, const ReflectionProbeAsset& asset, std::string* error = nullptr);
/// The same picture for cubes of another resolution: sharp mips left out, or made from the first one there is.
void resizeReflectionProbe(ReflectionProbeAsset& asset, uint32_t resolution);
/// The asset `id`: read at first use, again when the file changes. Null when there is none or it cannot be read.
std::shared_ptr<const ReflectionProbeAsset> reflectionProbeAsset(uint64_t id);

}  // namespace me
