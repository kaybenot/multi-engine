#include "me/lightprobes/ProbeFile.h"

#include <bit>
#include <cstring>
#include <fstream>

#include "me/assets/AssetManager.h"
#include "me/core/VirtualFiles.h"

namespace me::lightprobes {
namespace {

using render::ProbeGrid;

// "MEPROBES", uint32 version (1); then little endian: floats corner, size, center (3 each), spacing of the volume; uint32
// placement, samples, probes in walls; floats spacing, scale; uint32 bricks x, y, z, bricks stored, those with maps, maps; per
// brick 6 x uint32 (x, y, z, level, guarded, probes); corners (uint32 map,
// 3 floats each); the light and the maps (half floats). (Content packages compress it.)
constexpr char kMagic[8] = {'M', 'E', 'P', 'R', 'O', 'B', 'E', 'S'};
constexpr uint32_t kVersion = 1;
static_assert(sizeof(ProbeGrid::Corner) == 16);
static_assert(std::endian::native == std::endian::little);

template <class T>
void put(std::string& out, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    out.append(reinterpret_cast<const char*>(&v), sizeof v);
}

struct Reader {
    const std::string& in;
    size_t at = 0;
    bool ok = true;
    bool read(void* to, size_t bytes) {
        ok = ok && in.size() - at >= bytes;
        if (!ok) return false;
        if (bytes) std::memcpy(to, in.data() + at, bytes);
        at += bytes;
        return true;
    }
    template <class T>
    T get() {
        T v{};
        read(&v, sizeof v);
        return v;
    }
};

AssetLoaderSet& loaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.kind = AssetType::LightProbes;
            options.label = "light probes";
            manager.registerLoader<BakedProbes>([](const std::filesystem::path& file, std::string* error) { return loadProbes(file, error); },
                                                [](const BakedProbes& p) { return p.bytes(); }, options);
        },
        [](AssetManager& manager) { manager.unregisterLoader<BakedProbes>(); });
    return set;
}

}  // namespace

std::string writeProbes(const BakedProbes& p) {
    const ProbeGrid empty;
    const ProbeGrid& g = p.grid ? *p.grid : empty;
    std::string out(kMagic, sizeof kMagic);
    out.reserve(256 + static_cast<size_t>(g.bytes()));
    put(out, kVersion);
    for (const Vec3 v : {p.corner, p.size, p.center}) put(out, v);
    put(out, p.spacing);
    for (const uint32_t v : {p.placement, p.samples, p.probes, p.inWalls}) put(out, v);
    for (const float v : {g.spacing, g.scale}) put(out, v);
    for (const uint32_t v : {g.bricksX, g.bricksY, g.bricksZ, static_cast<uint32_t>(g.bricks.size()), static_cast<uint32_t>(g.corners.size() / ProbeGrid::kBrickProbes),
                             static_cast<uint32_t>(g.visibility.size() / ProbeGrid::kMapTexels)}) put(out, v);
    for (const ProbeGrid::Brick& b : g.bricks)
        for (const uint32_t v : {b.x, b.y, b.z, b.level, b.guarded, b.probes}) put(out, v);
    out.append(reinterpret_cast<const char*>(g.corners.data()), g.corners.size() * sizeof(ProbeGrid::Corner));
    out.append(reinterpret_cast<const char*>(g.light.data()), g.light.size() * sizeof(uint16_t));
    out.append(reinterpret_cast<const char*>(g.visibility.data()), g.visibility.size() * sizeof(uint16_t));
    return out;
}

std::shared_ptr<BakedProbes> readProbes(const std::string& bytes, std::string* error) {
    const auto no = [&](const char* why) {
        if (error) *error = why;
        return nullptr;
    };
    if (bytes.size() < sizeof kMagic || std::memcmp(bytes.data(), kMagic, sizeof kMagic) != 0) return no("no .lightprobes file");
    Reader r{bytes, sizeof kMagic};
    const uint32_t version = r.get<uint32_t>();
    if (version != kVersion) return no(version > kVersion ? "light probes of a newer engine: update the engine or bake them again" : "damaged light probes: bake them again");
    auto out = std::make_shared<BakedProbes>();
    auto grid = std::make_shared<ProbeGrid>();
    out->corner = r.get<Vec3>();
    out->size = r.get<Vec3>();
    out->center = r.get<Vec3>();
    out->spacing = r.get<float>();
    out->placement = r.get<uint32_t>();
    out->samples = r.get<uint32_t>();
    out->probes = r.get<uint32_t>();
    out->inWalls = r.get<uint32_t>();
    grid->spacing = r.get<float>();
    grid->scale = r.get<float>();
    grid->bricksX = r.get<uint32_t>();
    grid->bricksY = r.get<uint32_t>();
    grid->bricksZ = r.get<uint32_t>();
    const uint64_t bricks = r.get<uint32_t>(), lists = r.get<uint32_t>(), maps = r.get<uint32_t>();
    // (before anything is allocated: the file must be as long as it says)
    if (!r.ok || bytes.size() - r.at != bricks * (6 * 4 + ProbeGrid::kLightValues * 2) + lists * ProbeGrid::kBrickProbes * sizeof(ProbeGrid::Corner) + maps * ProbeGrid::kMapTexels * 2) return no("damaged light probes: bake them again");
    grid->bricks.resize(static_cast<size_t>(bricks));
    for (ProbeGrid::Brick& b : grid->bricks)
        for (uint32_t* v : {&b.x, &b.y, &b.z, &b.level, &b.guarded, &b.probes}) *v = r.get<uint32_t>();
    grid->corners.resize(static_cast<size_t>(lists) * ProbeGrid::kBrickProbes);
    r.read(grid->corners.data(), grid->corners.size() * sizeof(ProbeGrid::Corner));
    grid->light.resize(static_cast<size_t>(bricks) * ProbeGrid::kLightValues);
    r.read(grid->light.data(), grid->light.size() * 2);
    grid->visibility.resize(static_cast<size_t>(maps) * ProbeGrid::kMapTexels);
    r.read(grid->visibility.data(), grid->visibility.size() * 2);
    if (!r.ok || !grid->valid()) return no("damaged light probes: bake them again");
    out->grid = std::move(grid);
    return out;
}

bool saveProbes(const BakedProbes& probes, const std::filesystem::path& file, std::string* error) {
    const std::string bytes = writeProbes(probes);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    // (written beside it first: a full disk leaves the old light)
    std::filesystem::path beside = file;
    beside += ".tmp";
    {
        std::ofstream f(beside, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.close();
        if (!f) ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec) std::filesystem::rename(beside, file, ec);
    if (!ec) return true;
    std::error_code ignored;
    std::filesystem::remove(beside, ignored);
    if (error) *error = "cannot write " + file.string() + ": " + ec.message();
    return false;
}

std::shared_ptr<BakedProbes> loadProbes(const std::filesystem::path& file, std::string* error) {
    std::string bytes;
    if (!vfs::read(file, bytes, error)) return nullptr;
    return readProbes(bytes, error);
}

std::shared_ptr<const BakedProbes> probesOf(uint64_t asset, bool wait) {
    if (!asset) return nullptr;
    loaders().ensure();
    AssetManager& manager = AssetManager::instance();
    return (wait ? manager.loadNow<BakedProbes>(asset) : manager.load<BakedProbes>(asset)).get();
}

void putProbes(uint64_t asset, std::shared_ptr<BakedProbes> probes) {
    loaders().ensure();
    AssetManager::instance().put<BakedProbes>(asset, std::move(probes));
}

void probesChanged(uint64_t asset) { AssetManager::instance().invalidate<BakedProbes>(asset); }

void unregisterProbeLoader() { loaders().remove(); }

}  // namespace me::lightprobes
