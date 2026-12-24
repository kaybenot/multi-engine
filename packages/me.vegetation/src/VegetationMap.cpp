#include "me/vegetation/VegetationMap.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/core/VirtualFiles.h"

namespace me {
namespace {

// "MEVEGMAP", uint32 version (1), uint32 resolution, uint32 plants; per plant: uint32 id, uint32 bytes, then runs of
// equal values: a length (7 bits per byte, the lowest first, the top bit: more follows) and the value. Little endian.
constexpr char kMagic[8] = {'M', 'E', 'V', 'E', 'G', 'M', 'A', 'P'};
constexpr size_t kChanges = 256;

void put32(std::string& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (i * 8)));
}
bool get32(const std::string& in, size_t& at, uint32_t& v) {
    if (in.size() - at < 4) return false;
    v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(static_cast<uint8_t>(in[at++])) << (i * 8);
    return true;
}

}  // namespace

void VegetationMap::create(uint32_t resolution) {
    resolution_ = std::clamp(resolution, kMinResolution, kMaxResolution);
    values_.clear();
    changes_.clear();
    oldestKnown_ = ++version_;
}

const std::vector<uint8_t>* VegetationMap::values(uint32_t plant) const {
    const auto it = values_.find(plant);
    return it == values_.end() ? nullptr : &it->second;
}

std::vector<uint8_t>& VegetationMap::paint(uint32_t plant) {
    std::vector<uint8_t>& v = values_[plant];
    if (v.empty()) v.assign(static_cast<size_t>(resolution_) * resolution_, kNeutral);
    return v;
}

void VegetationMap::remove(uint32_t plant) {
    if (values_.erase(plant)) changed({0, 0, static_cast<int>(resolution_), static_cast<int>(resolution_)});
}

std::vector<uint32_t> VegetationMap::plants() const {
    std::vector<uint32_t> ids;
    for (const auto& [id, v] : values_) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    return ids;
}

float VegetationMap::value(uint32_t plant, float u, float v) const {
    const auto it = values_.find(plant);
    if (it == values_.end()) return 0.0f;
    const float n = static_cast<float>(resolution_);
    const float x = std::clamp(u * n - 0.5f, 0.0f, n - 1.0f), z = std::clamp(v * n - 0.5f, 0.0f, n - 1.0f);
    const uint32_t x0 = static_cast<uint32_t>(x), z0 = static_cast<uint32_t>(z), x1 = std::min(x0 + 1, resolution_ - 1), z1 = std::min(z0 + 1, resolution_ - 1);
    const float fx = x - static_cast<float>(x0), fz = z - static_cast<float>(z0);
    auto at = [&](uint32_t px, uint32_t pz) {
        const float s = static_cast<float>(it->second[static_cast<size_t>(pz) * resolution_ + px]) - kNeutral;
        return s < 0.0f ? s / 128.0f : s / 127.0f;
    };
    const float a = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * fx, b = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * fx;
    return a + (b - a) * fz;
}

void VegetationMap::changed(const TerrainRect& texels) {
    if (texels.empty()) return;
    changes_.push_back({++version_, texels});
    while (changes_.size() > kChanges) {
        oldestKnown_ = changes_.front().version;
        changes_.pop_front();
    }
}

bool VegetationMap::changesSince(uint64_t version, TerrainRect& texels) const {
    texels = {};
    if (version < oldestKnown_) return false;
    for (const Change& c : changes_)
        if (c.version > version) texels.merge(c.texels);
    return true;
}

bool VegetationMap::save(const std::filesystem::path& file, std::string* error) const {
    std::string out(kMagic, sizeof(kMagic));
    put32(out, 1);
    put32(out, resolution_);
    const std::vector<uint32_t> ids = plants();
    std::vector<std::pair<uint32_t, std::string>> packed;
    for (const uint32_t id : ids) {
        const std::vector<uint8_t>& v = *values(id);
        if (std::all_of(v.begin(), v.end(), [](uint8_t x) { return x == kNeutral; })) continue;
        std::string runs;
        for (size_t i = 0; i < v.size();) {
            size_t end = i + 1;
            while (end < v.size() && v[end] == v[i]) ++end;
            size_t length = end - i;
            do {
                runs.push_back(static_cast<char>((length & 127) | (length > 127 ? 128 : 0)));
                length >>= 7;
            } while (length);
            runs.push_back(static_cast<char>(v[i]));
            i = end;
        }
        packed.emplace_back(id, std::move(runs));
    }
    put32(out, static_cast<uint32_t>(packed.size()));
    for (const auto& [id, runs] : packed) {
        put32(out, id);
        put32(out, static_cast<uint32_t>(runs.size()));
        out += runs;
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f.write(out.data(), static_cast<std::streamsize>(out.size()));
    if (!f && error) *error = "cannot write " + file.string();
    return static_cast<bool>(f);
}

bool VegetationMap::load(const std::filesystem::path& file, std::string* error) {
    std::string in;
    if (!vfs::read(file, in, error)) return false;
    auto bad = [&] {
        if (error) *error = "not a valid .vegmap file: " + file.string();
        return false;
    };
    uint32_t version = 0, resolution = 0, count = 0;
    size_t at = sizeof(kMagic);
    if (in.size() < at || std::memcmp(in.data(), kMagic, sizeof(kMagic)) != 0 || !get32(in, at, version) || version != 1 || !get32(in, at, resolution) ||
        resolution < kMinResolution || resolution > kMaxResolution || !get32(in, at, count))
        return bad();
    const size_t texels = static_cast<size_t>(resolution) * resolution;
    std::unordered_map<uint32_t, std::vector<uint8_t>> values;
    for (uint32_t p = 0; p < count; ++p) {
        uint32_t id = 0, bytes = 0;
        if (!get32(in, at, id) || !get32(in, at, bytes) || in.size() - at < bytes) return bad();
        const size_t end = at + bytes;
        std::vector<uint8_t>& v = values[id];
        v.clear();
        v.reserve(texels);
        while (at < end) {
            uint64_t length = 0;
            for (int shift = 0;; shift += 7) {
                if (at >= end || shift > 35) return bad();
                const uint8_t b = static_cast<uint8_t>(in[at++]);
                length |= uint64_t{b & 127u} << shift;
                if (!(b & 128)) break;
            }
            if (at >= end || length == 0 || length > texels - v.size()) return bad();
            v.insert(v.end(), static_cast<size_t>(length), static_cast<uint8_t>(in[at++]));
        }
        if (v.size() != texels) return bad();
    }
    resolution_ = resolution;
    values_ = std::move(values);
    changes_.clear();
    oldestKnown_ = ++version_;
    return true;
}

size_t VegetationMap::bytes() const {
    size_t n = sizeof(*this);
    for (const auto& [id, v] : values_) n += v.size();
    return n;
}

}  // namespace me
