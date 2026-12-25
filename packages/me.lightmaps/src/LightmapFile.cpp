#include "me/lightmaps/LightmapFile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace me::lightmaps {
namespace fs = std::filesystem;

struct LightmapWriterStream {
    std::ofstream out;
};

namespace {

constexpr char kMagic[4] = {'M', 'E', 'L', 'M'};
constexpr uint32_t kVersion = 1;
// What a broken file may ask for at most (a header is read before anything is known about it).
constexpr uint64_t kMaxHeader = 1ull << 30;
constexpr uint32_t kMaxPageSize = 16384;

class Writer {
public:
    std::vector<uint8_t> bytes;
    template <class T>
    void put(const T& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        bytes.insert(bytes.end(), p, p + sizeof(T));
    }
    void put(const WorldPosition& p) { put(p.exactX()), put(p.exactY()), put(p.exactZ()); }
    void put(const Vec3& p) { put(p.x), put(p.y), put(p.z); }
};

class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}
    bool ok = true;
    template <class T>
    void get(T& v) {
        if (bytes_.size() - at_ < sizeof(T)) {
            ok = false;
            return;
        }
        std::memcpy(&v, bytes_.data() + at_, sizeof(T));
        at_ += sizeof(T);
    }
    void get(WorldPosition& p) {
        double x = 0, y = 0, z = 0;
        get(x), get(y), get(z);
        p = WorldPosition::at(x, y, z);
    }
    void get(Vec3& p) { get(p.x), get(p.y), get(p.z); }
    // A count of things that take at least `least` bytes each.
    size_t count(size_t least) {
        uint32_t n = 0;
        get(n);
        if (!ok || n > (bytes_.size() - at_) / least) ok = false;
        return ok ? n : 0;
    }
    std::string text() {
        const size_t n = count(1);
        std::string s(reinterpret_cast<const char*>(bytes_.data() + at_), n);
        at_ += n;
        return s;
    }

private:
    const std::vector<uint8_t>& bytes_;
    size_t at_ = 0;
};

std::vector<uint8_t> headerBytes(const LightmapHeader& h) {
    Writer w;
    w.put(h.pageSize);
    for (bool has : h.has) w.put(static_cast<uint8_t>(has));
    w.put(static_cast<uint32_t>(h.name.size()));
    w.bytes.insert(w.bytes.end(), h.name.begin(), h.name.end());
    w.put(static_cast<uint32_t>(h.pages.size()));
    for (const LightmapPage& p : h.pages) w.put(p.min), w.put(p.max);
    w.put(static_cast<uint32_t>(h.objects.size()));
    for (const LightmapObject& o : h.objects) {
        w.put(o.mesh);
        w.put(o.position);
        for (float a : o.axes) w.put(a);
        w.put(o.rect.page), w.put(o.rect.x), w.put(o.rect.y), w.put(o.rect.width), w.put(o.rect.height);
    }
    w.put(static_cast<uint32_t>(h.lights.size()));
    for (const LightmapLight& l : h.lights) w.put(l.type), w.put(l.position), w.put(l.direction), w.put(l.channel);
    w.put(static_cast<uint32_t>(h.blobs.size()));
    for (const LightmapHeader::Blob& b : h.blobs) w.put(b.offset), w.put(b.bytes);
    return std::move(w.bytes);
}

bool fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

std::string shown(const fs::path& file) {
    const std::u8string s = file.generic_u8string();
    return {s.begin(), s.end()};
}

bool finite(const WorldPosition& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

}  // namespace

TextureFormat lightmapFormat(LightmapLayer layer) { return layer == LightmapLayer::Light ? TextureFormat::BC6H : TextureFormat::BC7; }

LightmapTransform lightmapTransform(const LightmapRect& r, uint32_t pageSize, bool low) {
    const float inverse = 1.0f / static_cast<float>(pageSize);
    float x = r.x, y = r.y, w = r.width, h = r.height;
    if (low) {
        const uint32_t cell = r.page % kLowsPerLayer, size = pageSize / kLowScale;
        x = static_cast<float>(cell % kLowScale * size + r.x / kLowScale);
        y = static_cast<float>(cell / kLowScale * size + r.y / kLowScale);
        w = static_cast<float>(r.width / kLowScale);
        h = static_cast<float>(r.height / kLowScale);
    }
    return {{(w - 1.0f) * inverse, (h - 1.0f) * inverse}, {(x + 0.5f) * inverse, (y + 0.5f) * inverse}};
}

uint64_t LightmapHeader::textureFileBytes() const {
    uint64_t bytes = 0;
    for (uint32_t k = 0; k < kLightmapLayers; ++k)
        if (has[k]) bytes += textureLevelBytes(lightmapFormat(static_cast<LightmapLayer>(k)), pageSize, pageSize);
    return bytes;
}

// ================================================================================== writing

LightmapWriter::LightmapWriter() = default;
LightmapWriter::~LightmapWriter() {
    if (!stream_) return;
    stream_.reset();
    std::error_code ec;
    fs::remove(temporary_, ec);
}

bool LightmapWriter::begin(const fs::path& file, LightmapHeader header, std::string* error) {
    if (header.pageSize < 64 || header.pageSize % (kLowScale * 4) != 0 || header.pageSize > kMaxPageSize) return fail(error, "a lightmap page of a size that cannot be stored");
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    file_ = file;
    temporary_ = file;
    temporary_ += ".writing";
    stream_ = std::make_unique<LightmapWriterStream>();
    stream_->out.open(temporary_, std::ios::binary | std::ios::trunc);
    header_ = std::move(header);
    header_.blobs.assign(size_t{header_.textures()} * kLightmapLayers, {});
    // where everything will be: every texture has the same size
    const std::vector<uint8_t> table = headerBytes(header_);
    uint64_t at = sizeof(kMagic) + sizeof(uint32_t) + sizeof(uint64_t) + table.size();
    missing_ = 0;
    for (uint32_t t = 0; t < header_.textures(); ++t)
        for (uint32_t k = 0; k < kLightmapLayers; ++k) {
            if (!header_.has[k]) continue;
            LightmapHeader::Blob& b = header_.blobs[size_t{t} * kLightmapLayers + k];
            b.offset = at;
            b.bytes = textureLevelBytes(lightmapFormat(static_cast<LightmapLayer>(k)), header_.pageSize, header_.pageSize);
            at += b.bytes;
            ++missing_;
        }
    const std::vector<uint8_t> bytes = headerBytes(header_);
    const uint64_t size = bytes.size();
    std::ofstream& out = stream_->out;
    out.write(kMagic, sizeof(kMagic));
    out.write(reinterpret_cast<const char*>(&kVersion), sizeof(kVersion));
    out.write(reinterpret_cast<const char*>(&size), sizeof(size));
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return out ? true : fail(error, "cannot write " + shown(temporary_));
}

bool LightmapWriter::add(uint32_t texture, LightmapLayer layer, const std::vector<uint8_t>& blocks, std::string* error) {
    const size_t index = size_t{texture} * kLightmapLayers + static_cast<size_t>(layer);
    if (!stream_ || index >= header_.blobs.size() || header_.blobs[index].bytes != blocks.size() || blocks.empty() || !missing_)
        return fail(error, "a lightmap texture that does not belong into the file");
    stream_->out.seekp(static_cast<std::streamoff>(header_.blobs[index].offset));
    stream_->out.write(reinterpret_cast<const char*>(blocks.data()), static_cast<std::streamsize>(blocks.size()));
    --missing_;
    return stream_->out ? true : fail(error, "cannot write " + shown(temporary_) + " (is the disk full?)");
}

bool LightmapWriter::finish(std::string* error) {
    if (!stream_) return fail(error, "nothing was written");
    if (missing_) return fail(error, std::to_string(missing_) + " textures of the lightmap are missing");
    stream_->out.close();
    const bool written = !stream_->out.fail();
    stream_.reset();
    std::error_code ec;
    if (written) {
        fs::rename(temporary_, file_, ec);
        if (!ec) return true;
    }
    std::error_code ignored;
    fs::remove(temporary_, ignored);
    return fail(error, "cannot write " + shown(file_) + (ec ? ": " + ec.message() : std::string()));
}

// ================================================================================== reading

bool readLightmapHeader(vfs::File& file, LightmapHeader& out, std::string* error) {
    char magic[4] = {};
    uint32_t version = 0;
    uint64_t size = 0;
    if (file.read(0, magic, 4) != 4 || std::memcmp(magic, kMagic, 4) != 0) return fail(error, "not a lightmap");
    if (file.read(4, &version, 4) != 4 || version != kVersion) return fail(error, "a lightmap of another version of the engine: bake it again");
    if (file.read(8, &size, 8) != 8 || size > kMaxHeader || size > file.size()) return fail(error, "the lightmap is damaged");
    std::vector<uint8_t> bytes(size);
    if (file.read(16, bytes.data(), bytes.size()) != bytes.size()) return fail(error, "the lightmap is damaged");
    Reader r(bytes);
    LightmapHeader h;
    r.get(h.pageSize);
    for (bool& has : h.has) {
        uint8_t v = 0;
        r.get(v);
        has = v != 0;
    }
    h.name = r.text();
    h.pages.resize(r.count(48));
    for (LightmapPage& p : h.pages) {
        r.get(p.min), r.get(p.max);
        r.ok = r.ok && finite(p.min) && finite(p.max);
    }
    h.objects.resize(r.count(80));
    for (LightmapObject& o : h.objects) {
        r.get(o.mesh);
        r.get(o.position);
        for (float& a : o.axes) r.get(a);
        r.get(o.rect.page), r.get(o.rect.x), r.get(o.rect.y), r.get(o.rect.width), r.get(o.rect.height);
        r.ok = r.ok && finite(o.position) && o.rect.page < h.pages.size() && uint32_t{o.rect.x} + o.rect.width <= h.pageSize &&
               uint32_t{o.rect.y} + o.rect.height <= h.pageSize && o.rect.width >= 4 && o.rect.height >= 4;
    }
    h.lights.resize(r.count(44));
    for (LightmapLight& l : h.lights) {
        r.get(l.type), r.get(l.position), r.get(l.direction), r.get(l.channel);
        r.ok = r.ok && finite(l.position) && l.channel < 4;
    }
    h.blobs.resize(r.count(16));
    for (LightmapHeader::Blob& b : h.blobs) r.get(b.offset), r.get(b.bytes);
    if (!r.ok || h.pageSize < 64 || h.pageSize > kMaxPageSize || h.pageSize % (kLowScale * 4) != 0 || h.blobs.size() != size_t{h.textures()} * kLightmapLayers)
        return fail(error, "the lightmap is damaged");
    for (size_t i = 0; i < h.blobs.size(); ++i) {
        const uint32_t k = static_cast<uint32_t>(i % kLightmapLayers);
        const uint64_t bytesOf = h.has[k] ? textureLevelBytes(lightmapFormat(static_cast<LightmapLayer>(k)), h.pageSize, h.pageSize) : 0;
        if (h.blobs[i].bytes != bytesOf || h.blobs[i].offset > file.size() || bytesOf > file.size() - h.blobs[i].offset) return fail(error, "the lightmap is damaged");
    }
    out = std::move(h);
    return true;
}

bool readLightmapTexture(vfs::File& file, const LightmapHeader& header, uint32_t texture, LightmapLayer layer, TextureData& out) {
    const size_t index = size_t{texture} * kLightmapLayers + static_cast<size_t>(layer);
    if (index >= header.blobs.size() || !header.blobs[index].bytes) return false;
    const LightmapHeader::Blob& b = header.blobs[index];
    out = {};
    out.width = out.height = header.pageSize;
    out.format = lightmapFormat(layer);
    out.srgb = false;
    out.mips.resize(1);
    out.mips[0].resize(b.bytes);
    return file.read(b.offset, out.mips[0].data(), out.mips[0].size()) == b.bytes;
}

}  // namespace me::lightmaps
