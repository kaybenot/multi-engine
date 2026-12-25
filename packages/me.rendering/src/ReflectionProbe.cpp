#include "me/rendering/ReflectionProbe.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/core/VirtualFiles.h"

namespace me {
namespace {

constexpr char kMagic[4] = {'M', 'E', 'R', 'P'};
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxResolution = 8192;

bool fail(std::string* error, const std::filesystem::path& file, const char* why) {
    if (error) *error = file.string() + ": " + why;
    return false;
}

}  // namespace

uint32_t reflectionProbeMips(uint32_t resolution) {
    const uint32_t r = std::max(resolution, kReflectionProbeMinResolution);
    return static_cast<uint32_t>(std::bit_width(r)) - 2;
}

float reflectionProbeRoughness(uint32_t size) { return std::min(std::exp2(-std::log2(static_cast<float>(std::max(size, 1u)) / 4.0f) / 1.2f), 1.0f); }

// "MERP", version, resolution, mips (little-endian uint32), then the mips' half floats.
bool readReflectionProbe(const std::filesystem::path& file, ReflectionProbeAsset& out, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!vfs::read(file, bytes, error)) return false;  // loose, or in a game build's content package
    uint32_t head[4];
    if (bytes.size() < sizeof(head)) return fail(error, file, "not a reflection probe");
    std::memcpy(head, bytes.data(), sizeof(head));
    if (std::memcmp(head, kMagic, 4) != 0) return fail(error, file, "not a reflection probe");
    if (head[1] != kVersion) return fail(error, file, "made by another version of the engine: bake the probe again");
    const uint32_t resolution = head[2];
    if (resolution < kReflectionProbeMinResolution || resolution > kMaxResolution || !std::has_single_bit(resolution) || head[3] != reflectionProbeMips(resolution))
        return fail(error, file, "damaged");
    size_t need = sizeof(head);
    for (uint32_t m = 0; m < head[3]; ++m) need += ReflectionProbeAsset::mipBytes(resolution >> m);
    if (bytes.size() != need) return fail(error, file, "damaged");
    ReflectionProbeAsset asset;
    asset.resolution = resolution;
    size_t at = sizeof(head);
    for (uint32_t m = 0; m < head[3]; ++m) {
        const size_t size = ReflectionProbeAsset::mipBytes(resolution >> m);
        std::vector<uint16_t>& mip = asset.mips.emplace_back(size / 2);
        std::memcpy(mip.data(), bytes.data() + at, size);
        at += size;
    }
    out = std::move(asset);
    return true;
}

bool writeReflectionProbe(const std::filesystem::path& file, const ReflectionProbeAsset& asset, std::string* error) {
    if (asset.resolution < kReflectionProbeMinResolution || asset.mips.size() != reflectionProbeMips(asset.resolution)) return fail(error, file, "nothing to write");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return fail(error, file, "cannot be written");
    uint32_t head[4] = {0, kVersion, asset.resolution, static_cast<uint32_t>(asset.mips.size())};
    std::memcpy(head, kMagic, 4);
    out.write(reinterpret_cast<const char*>(head), sizeof(head));
    for (const std::vector<uint16_t>& mip : asset.mips) out.write(reinterpret_cast<const char*>(mip.data()), static_cast<std::streamsize>(mip.size() * 2));
    out.close();
    return out ? true : fail(error, file, "cannot be written");
}

void resizeReflectionProbe(ReflectionProbeAsset& asset, uint32_t resolution) {
    if (asset.mips.empty() || resolution < kReflectionProbeMinResolution || !std::has_single_bit(resolution)) return;
    while (asset.resolution > resolution) {
        asset.mips.erase(asset.mips.begin());
        asset.resolution /= 2;
    }
    while (asset.resolution < resolution) {  // (each pixel four times: what is sharper than the file is not known)
        const uint32_t from = asset.resolution, to = from * 2;
        const std::vector<uint16_t>& source = asset.mips.front();
        std::vector<uint16_t> bigger(ReflectionProbeAsset::mipBytes(to) / 2);
        for (size_t side = 0; side < 6; ++side)
            for (uint32_t y = 0; y < to; ++y)
                for (uint32_t x = 0; x < to; ++x)
                    std::copy_n(source.data() + ((side * from + y / 2) * from + x / 2) * 4, 4, bigger.data() + ((side * to + y) * to + x) * 4);
        asset.mips.insert(asset.mips.begin(), std::move(bigger));
        asset.resolution = to;
    }
}

}  // namespace me
