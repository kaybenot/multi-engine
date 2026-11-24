#pragma once
// The file of the persistent pipeline cache (docs/design/pipeline-cache.md, "Format pliku"): our
// header, then the driver's data (Vulkan: vkGetPipelineCacheData). Independent of the graphics API so
// tests can check it without a GPU.
//
//   offset  size  field
//   0       8     magic "MEPIPEC\0"
//   8       4     format version (kFormatVersion)
//   12      4     header size in bytes (kHeaderBytes)
//   16      4     backend (0 Vulkan, 1 WebGPU) | tier << 8
//   20      4     vendor id
//   24      4     device id
//   28      4     driver version
//   32      16    pipeline cache UUID (Vulkan: VkPhysicalDeviceProperties::pipelineCacheUUID)
//   48      8     engine hash (engine version + cache format of the backend)
//   56      8     content hash (the game's version, ContextSettings::pipelineCache.contentVersion)
//   64      8     data size
//   72      8     data hash (FNV-1a 64): a file cut short or damaged is noticed
//   80      ...   data
//
// Little-endian. Anything that does not match is not an error: the cache starts empty (a "first
// launch"), and the next write replaces the file.
#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me::rhi::pipeline_cache {

inline constexpr uint32_t kFormatVersion = 1;
inline constexpr uint32_t kHeaderBytes = 80;

/// What a cache file belongs to: a GPU, its driver, the engine and the game.
struct Identity {
    uint8_t backend = 0;  ///< 0 Vulkan, 1 WebGPU
    uint8_t tier = 0;     ///< rhi::Tier
    uint32_t vendorId = 0, deviceId = 0, driverVersion = 0;
    std::array<uint8_t, 16> uuid{};
    uint64_t engineHash = 0;
    uint64_t contentHash = 0;
};

/// Why a file was (not) used.
enum class Verdict : uint8_t {
    Ok,
    Missing,       ///< no file (never run on this GPU, or cleared)
    Damaged,       ///< too short, wrong magic, data hash differs
    OtherFormat,   ///< written by another format version of the engine
    OtherDevice,   ///< another GPU (vendor / device id)
    OtherDriver,   ///< the same GPU, another driver (version or cache UUID)
    OtherVersion,  ///< another engine or game version, or another tier
};
/// "loaded", "no file", "damaged", "other GPU", "other driver", "other game or engine version".
const char* verdictText(Verdict v);

uint64_t hashData(std::span<const uint8_t> data);
/// Header + data.
std::vector<uint8_t> pack(const Identity& id, std::span<const uint8_t> data);
/// Checks a file's bytes against what is expected; `data` points into `file` when Ok.
Verdict unpack(std::span<const uint8_t> file, const Identity& expected, std::span<const uint8_t>& data);
/// The file name of an identity in the cache directory, one per GPU and tier, e.g.
/// "vulkan-10de-2484-1a2b3c4d-full.pcache" (a laptop with two GPUs keeps two files).
std::string fileName(const Identity& id);

/// UTF-8 text <-> paths.
inline std::filesystem::path utf8Path(std::string_view text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }
inline std::string pathText(const std::filesystem::path& path) {
    const std::u8string u = path.u8string();
    return std::string(u.begin(), u.end());
}

/// Reads a whole file (empty when missing).
std::vector<uint8_t> readFile(const std::string& path);
/// Writes atomically: a temporary file next to it, then a rename over the old one, so a game killed
/// mid-write never leaves a half-written cache. Creates the directory.
bool writeAtomic(const std::string& path, std::span<const uint8_t> bytes, std::string* error = nullptr);

}  // namespace me::rhi::pipeline_cache
