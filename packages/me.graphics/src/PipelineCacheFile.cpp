// The persistent pipeline cache file (me/rhi/PipelineCacheFile.h).
#include "me/rhi/PipelineCacheFile.h"

#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <system_error>

namespace me::rhi::pipeline_cache {

namespace fs = std::filesystem;

namespace {

constexpr char kMagic[8] = {'M', 'E', 'P', 'I', 'P', 'E', 'C', '\0'};

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{p[i]} << (8 * i);
    return v;
}
uint64_t get64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t{p[i]} << (8 * i);
    return v;
}

}  // namespace

const char* verdictText(Verdict v) {
    switch (v) {
        case Verdict::Ok: return "loaded";
        case Verdict::Missing: return "no file";
        case Verdict::Damaged: return "damaged";
        case Verdict::OtherFormat: return "other cache format";
        case Verdict::OtherDevice: return "other GPU";
        case Verdict::OtherDriver: return "other driver";
        case Verdict::OtherVersion: return "other game or engine version";
    }
    return "?";
}

uint64_t hashData(std::span<const uint8_t> data) {
    uint64_t h = 14695981039346656037ull;
    for (uint8_t b : data) {
        h ^= b;
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<uint8_t> pack(const Identity& id, std::span<const uint8_t> data) {
    std::vector<uint8_t> out(kHeaderBytes + data.size());
    uint8_t* p = out.data();
    std::memcpy(p, kMagic, 8);
    put32(p + 8, kFormatVersion);
    put32(p + 12, kHeaderBytes);
    put32(p + 16, uint32_t{id.backend} | (uint32_t{id.tier} << 8));
    put32(p + 20, id.vendorId);
    put32(p + 24, id.deviceId);
    put32(p + 28, id.driverVersion);
    std::memcpy(p + 32, id.uuid.data(), 16);
    put64(p + 48, id.engineHash);
    put64(p + 56, id.contentHash);
    put64(p + 64, data.size());
    put64(p + 72, hashData(data));
    if (!data.empty()) std::memcpy(p + kHeaderBytes, data.data(), data.size());
    return out;
}

Verdict unpack(std::span<const uint8_t> file, const Identity& expected, std::span<const uint8_t>& data) {
    data = {};
    if (file.empty()) return Verdict::Missing;
    if (file.size() < 16 || std::memcmp(file.data(), kMagic, 8) != 0) return Verdict::Damaged;
    const uint8_t* p = file.data();
    if (get32(p + 8) != kFormatVersion || get32(p + 12) != kHeaderBytes) return Verdict::OtherFormat;
    if (file.size() < kHeaderBytes) return Verdict::Damaged;
    const uint32_t backendTier = get32(p + 16);
    if ((backendTier & 0xFF) != expected.backend) return Verdict::OtherDevice;
    if (get32(p + 20) != expected.vendorId || get32(p + 24) != expected.deviceId) return Verdict::OtherDevice;
    if (get32(p + 28) != expected.driverVersion || std::memcmp(p + 32, expected.uuid.data(), 16) != 0) return Verdict::OtherDriver;
    if (((backendTier >> 8) & 0xFF) != expected.tier || get64(p + 48) != expected.engineHash || get64(p + 56) != expected.contentHash)
        return Verdict::OtherVersion;
    const uint64_t size = get64(p + 64);
    if (size != file.size() - kHeaderBytes) return Verdict::Damaged;
    const std::span<const uint8_t> body = file.subspan(kHeaderBytes);
    if (hashData(body) != get64(p + 72)) return Verdict::Damaged;
    data = body;
    return Verdict::Ok;
}

std::string fileName(const Identity& id) {
    uint32_t uuid = 0;
    for (int i = 0; i < 16; ++i) uuid = uuid * 31 + id.uuid[i];
    return std::format("{}-{:04x}-{:04x}-{:08x}-{}.pcache", id.backend == 0 ? "vulkan" : "webgpu", id.vendorId, id.deviceId, uuid,
                       id.tier == 0 ? "full" : "compat");
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream in(utf8Path(path), std::ios::binary | std::ios::ate);
    if (!in) return {};
    const std::streamoff size = in.tellg();
    if (size <= 0) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

bool writeAtomic(const std::string& path, std::span<const uint8_t> bytes, std::string* error) {
    const fs::path target = utf8Path(path);
    std::error_code ec;
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    fs::path temp = target;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) || !out.flush()) {
            if (error) *error = "cannot write " + temp.string();
            out.close();
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, target, ec);  // replaces the old file (atomic on the same volume)
    if (ec) {
        if (error) *error = "cannot replace " + target.string() + ": " + ec.message();
        fs::remove(temp, ec);
        return false;
    }
    return true;
}

}  // namespace me::rhi::pipeline_cache
