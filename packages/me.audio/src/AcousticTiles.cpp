#include "me/audio/AcousticTiles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "me/core/VirtualFiles.h"

namespace me::audio {

namespace {

constexpr uint32_t kTiledVersion = 2;
constexpr size_t kHeader = 4 + 4 * 4 + 14 * 4;
constexpr size_t kTableEntry = 14 * 4 + 4 + 8 + 8;

float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

void put(std::vector<uint8_t>& out, const void* data, size_t size) {
    out.insert(out.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
}

void putVolume(std::vector<uint8_t>& out, const AcousticProbeVolume& v) {
    const float f[14] = {v.center.x,  v.center.y,  v.center.z,  v.axes[0].x, v.axes[0].y, v.axes[0].z, v.axes[1].x,
                         v.axes[1].y, v.axes[1].z, v.axes[2].x, v.axes[2].y, v.axes[2].z, v.spacing,   v.height};
    put(out, f, sizeof(f));
}

AcousticProbeVolume getVolume(const uint8_t* at) {
    float f[14];
    std::memcpy(f, at, sizeof(f));
    AcousticProbeVolume v;
    v.center = {f[0], f[1], f[2]};
    for (int i = 0; i < 3; ++i) v.axes[i] = {f[3 + i * 3], f[4 + i * 3], f[5 + i * 3]};
    v.spacing = f[12];
    v.height = f[13];
    return v;
}

constexpr char kDetailsMark[4] = {'M', 'E', 'A', 'D'};
constexpr size_t kDetailsEnd = 8;  // their size and the mark

bool parseDetails(const uint8_t* at, size_t size, AcousticProbeDetails& out) {
    out = {};
    const uint8_t* const end = at + size;
    auto take = [&](void* to, size_t n) {
        if (static_cast<size_t>(end - at) < n) return false;
        std::memcpy(to, at, n);
        at += n;
        return true;
    };
    float f[4];
    uint32_t count = 0;
    if (!take(&count, 4) || count > static_cast<size_t>(end - at) / 16) return false;
    out.probes.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        take(f, 16);
        out.probes.push_back({{f[0], f[1], f[2]}, f[3]});
    }
    if (!take(&count, 4) || count != static_cast<size_t>(end - at) / 20 || static_cast<size_t>(end - at) % 20 != 0) {
        out = {};
        return false;
    }
    out.sounds.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t order = 0;
        take(f, 16);
        take(&order, 4);
        AcousticProbeDetails::Sound s;
        s.position = {f[0], f[1], f[2]};
        s.radius = f[3];
        s.order = static_cast<int>(order);
        out.sounds.push_back(s);
    }
    return true;
}

// The size of the details by the last bytes of a file or tile (0: it has none).
size_t detailsSize(const uint8_t (&last)[kDetailsEnd], uint64_t dataSize) {
    uint32_t size = 0;
    std::memcpy(&size, last, 4);
    return std::memcmp(last + 4, kDetailsMark, 4) == 0 && dataSize >= kHeader + kDetailsEnd && size <= dataSize - kHeader - kDetailsEnd ? size : 0;
}

}  // namespace

void appendAcousticProbeDetails(std::vector<uint8_t>& data, const AcousticProbeDetails& details) {
    const size_t start = data.size();
    const auto probes = static_cast<uint32_t>(details.probes.size()), sounds = static_cast<uint32_t>(details.sounds.size());
    put(data, &probes, 4);
    for (const AcousticProbePoint& p : details.probes) {
        const float f[4] = {p.position.x, p.position.y, p.position.z, p.radius};
        put(data, f, sizeof(f));
    }
    put(data, &sounds, 4);
    for (const AcousticProbeDetails::Sound& s : details.sounds) {
        const float f[4] = {s.position.x, s.position.y, s.position.z, s.radius};
        const auto order = static_cast<uint32_t>(s.order);
        put(data, f, sizeof(f));
        put(data, &order, 4);
    }
    const auto size = static_cast<uint32_t>(data.size() - start);
    put(data, &size, 4);
    put(data, kDetailsMark, 4);
}

bool readAcousticProbeDetails(const std::vector<uint8_t>& data, AcousticProbeDetails& out) {
    out = {};
    if (data.size() < kDetailsEnd) return false;
    uint8_t last[kDetailsEnd];
    std::memcpy(last, data.data() + data.size() - kDetailsEnd, kDetailsEnd);
    const size_t size = detailsSize(last, data.size());
    return size > 0 && parseDetails(data.data() + data.size() - kDetailsEnd - size, size, out);
}

bool readAcousticProbeDetails(vfs::File& file, uint64_t offset, uint64_t size, AcousticProbeDetails& out) {
    out = {};
    uint8_t last[kDetailsEnd];
    if (size < kDetailsEnd || file.read(offset + size - kDetailsEnd, last, kDetailsEnd) != kDetailsEnd) return false;
    std::vector<uint8_t> block(detailsSize(last, size));
    return !block.empty() && file.read(offset + size - kDetailsEnd - block.size(), block.data(), block.size()) == block.size() &&
           parseDetails(block.data(), block.size(), out);
}

bool readAcousticProbeFile(vfs::File& file, AcousticProbeFile& out) {
    out = {};
    std::vector<uint8_t> header(kHeader);
    if (file.read(0, header.data(), kHeader) != kHeader || !readAcousticProbeInfo(header, out.info)) return false;
    const uint64_t size = file.size();
    if (out.info.version < kTiledVersion) {
        out.tiles.push_back({out.info.volume, out.info.probes, 0, size});
        return true;
    }
    if (out.info.version > kTiledVersion) return false;
    uint32_t count = 0;
    if (file.read(kHeader, &count, 4) != 4 || count > (size - kHeader - 4) / kTableEntry) return false;
    std::vector<uint8_t> table(count * kTableEntry);
    if (file.read(kHeader + 4, table.data(), table.size()) != table.size()) return false;
    out.tiles.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* at = table.data() + i * kTableEntry;
        AcousticTile t;
        t.volume = getVolume(at);
        uint32_t probes = 0;
        std::memcpy(&probes, at + 56, 4);
        std::memcpy(&t.offset, at + 60, 8);
        std::memcpy(&t.size, at + 68, 8);
        t.probes = static_cast<int>(probes);
        if (t.size > size || t.offset > size - t.size) return false;
        out.tiles.push_back(t);
    }
    return true;
}

std::string acousticBakeContents(const AcousticBakeSettings& settings, size_t sounds, size_t bytes) {
    std::string s;
    if (settings.reverb || settings.pathing) s += settings.reverb && settings.pathing ? ", reverb + pathing" : settings.reverb ? ", reverb" : ", pathing";
    if (sounds > 0) s += ", reflections of " + std::to_string(sounds) + (sounds == 1 ? " sound" : " sounds");
    char size[32];
    std::snprintf(size, sizeof(size), ", %.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return s + size;
}

std::vector<AcousticProbeVolume> splitAcousticVolume(const AcousticProbeVolume& volume, float tileSize, float overlap) {
    int count[2] = {1, 1};
    float length[2];
    for (int a = 0; a < 2; ++a) {
        length[a] = 2.0f * std::sqrt(lengthSq(volume.axes[a * 2]));
        // (a hair of tolerance: 128 m in tiles of 64 m are 2, whatever the rotation did to the last digit)
        if (tileSize > 0.0f && length[a] > tileSize) count[a] = std::max(1, static_cast<int>(std::ceil(length[a] / tileSize - 1e-3f)));
    }
    if (count[0] * count[1] <= 1) return {volume};
    std::vector<AcousticProbeVolume> out;
    for (int z = 0; z < count[1]; ++z)
        for (int x = 0; x < count[0]; ++x) {
            AcousticProbeVolume v = volume;
            const int cell[2] = {x, z};
            for (int a = 0; a < 2; ++a) {
                // from..to along the axis, -1..1 over the whole volume
                const float grow = length[a] > 0.0f ? 2.0f * std::max(0.0f, overlap) / length[a] : 0.0f;
                const float n = static_cast<float>(count[a]);
                const float from = std::max(-1.0f, -1.0f + 2.0f * static_cast<float>(cell[a]) / n - grow);
                const float to = std::min(1.0f, -1.0f + 2.0f * static_cast<float>(cell[a] + 1) / n + grow);
                v.center = v.center + volume.axes[a * 2] * (0.5f * (from + to));
                v.axes[a * 2] = volume.axes[a * 2] * (0.5f * (to - from));
            }
            out.push_back(v);
        }
    return out;
}

float distanceToVolume(const AcousticProbeVolume& volume, Vec3 point) {
    const Vec3 d = point - volume.center;
    float sq = 0.0f;
    for (const Vec3& axis : volume.axes) {
        const float half = std::sqrt(lengthSq(axis));
        const float along = half > 1e-6f ? std::fabs(dot(d, axis)) / half : 0.0f;
        const float outside = std::max(0.0f, along - half);
        sq += outside * outside;
    }
    return std::sqrt(sq);
}

bool bakeAcousticTiles(const AcousticBaker& bake, const AcousticBakeInput& input, float tileSize, float overlap, AcousticBakeResult& out,
                       const std::function<bool(float)>& progress, std::string* error) {
    const std::vector<AcousticProbeVolume> volumes = splitAcousticVolume(input.volume, tileSize, overlap);
    if (volumes.size() == 1) return bake(input, out, progress, error);
    out = {};
    std::vector<uint8_t> data;
    std::vector<AcousticTile> tiles;
    int order = 0;
    std::string why;
    std::vector<Vec3> sounds;  // baked in any tile (one near a border is in several)
    AcousticBakeInput part = input;  // (the geometry is the whole one: sound comes back from beyond a tile's border)
    for (size_t i = 0; i < volumes.size(); ++i) {
        part.volume = volumes[i];
        AcousticBakeResult r;
        std::string tileError;
        const float from = static_cast<float>(i) / static_cast<float>(volumes.size());
        const bool ok = bake(
            part, r, [&](float p) { return !progress || progress(from + p / static_cast<float>(volumes.size())); }, &tileError);
        AcousticProbeInfo info;
        if (!ok && r.empty) {  // no floor here: a lake, the sky beside a cliff
            why = tileError;
            continue;
        }
        if (!ok || !readAcousticProbeInfo(r.data, info)) {
            if (error) *error = ok ? "the baked probes could not be read back" : tileError;
            return false;
        }
        order = std::max(order, info.order);
        AcousticProbeDetails details;
        readAcousticProbeDetails(r.data, details);
        for (const AcousticProbeDetails::Sound& s : details.sounds)
            if (std::none_of(sounds.begin(), sounds.end(), [&](Vec3 p) { return lengthSq(p - s.position) == 0.0f; })) sounds.push_back(s.position);
        tiles.push_back({info.volume, r.probes, data.size(), r.data.size()});
        out.probes += r.probes;
        data.insert(data.end(), r.data.begin(), r.data.end());
    }
    if (tiles.empty()) {
        out.empty = true;
        if (error) *error = why;
        return false;
    }
    const uint64_t first = kHeader + 4 + tiles.size() * kTableEntry;
    out.data.reserve(static_cast<size_t>(first) + data.size());
    put(out.data, "MEAC", 4);
    const uint32_t header[4] = {kTiledVersion, (input.settings.reverb ? 1u : 0u) | (input.settings.pathing ? 2u : 0u) | static_cast<uint32_t>(sounds.size()) << 8,
                                static_cast<uint32_t>(order), static_cast<uint32_t>(out.probes)};
    put(out.data, header, sizeof(header));
    putVolume(out.data, input.volume);
    const auto count = static_cast<uint32_t>(tiles.size());
    put(out.data, &count, 4);
    for (const AcousticTile& t : tiles) {
        putVolume(out.data, t.volume);
        const auto probes = static_cast<uint32_t>(t.probes);
        const uint64_t offset = first + t.offset;
        put(out.data, &probes, 4);
        put(out.data, &offset, 8);
        put(out.data, &t.size, 8);
    }
    out.data.insert(out.data.end(), data.begin(), data.end());
    out.summary = std::to_string(out.probes) + " probes in " + std::to_string(count) + " tiles" + acousticBakeContents(input.settings, sounds.size(), out.data.size());
    if (progress) progress(1.0f);
    return true;
}

}  // namespace me::audio
