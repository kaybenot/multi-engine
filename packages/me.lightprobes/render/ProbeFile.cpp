#include "me/lightprobes/ProbeFile.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string_view>
#include <utility>

#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me::lightprobes {
namespace {

using render::ProbeGrid;
using render::ProbeTile;

// "MEPROBES", uint32 version (3; 2: the response in 6 bytes a probe, L0 by the square roots of its shares); then little endian: uint32 bytes of the head, stamp (every tile starts with it: the two belong
// together); floats corner, size, center (3 each), spacing, widest of the volume; uint32 placement, follows the day,
// samples, probes, probes in walls; float spacing; uint32 bricks x, y, z, bricks a tile's side, suns, tiles; the suns (3 floats
// each); per tile uint32 index (rising), its bytes, uint64 where it begins. Then the tiles, each: uint32 stamp; float scale;
// uint32 bricks, those with maps, maps, 1 when it follows the day; per brick 6 x uint32 (x, y, z, level, guarded, probes);
// corners (uint32 map, 3 floats each); the light and the maps (half floats); then for the day the light of the lamps (half
// floats), the scales (floats) and the bytes of the response.
constexpr char kMagic[8] = {'M', 'E', 'P', 'R', 'O', 'B', 'E', 'S'};
constexpr uint32_t kVersion = 3, kOldest = 2;
constexpr size_t kStart = sizeof kMagic + 3 * 4;  // up to the stamp
constexpr const char* kDamaged = "damaged light probes: bake them again";
static_assert(sizeof(ProbeTile::Corner) == 16);
static_assert(std::endian::native == std::endian::little);

struct Entry {  // of the directory
    uint32_t index = 0, bytes = 0;
    uint64_t at = 0;
};

template <class T>
void put(std::string& out, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    out.append(reinterpret_cast<const char*>(&v), sizeof v);
}

template <class T>
void putAll(std::string& out, const std::vector<T>& v) {
    out.append(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T));
}

struct Reader {
    std::string_view in;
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
    template <class T>
    void all(std::vector<T>& v, uint64_t count) {
        v.resize(static_cast<size_t>(count));
        read(v.data(), v.size() * sizeof(T));
    }
};

std::string writeTile(const ProbeTile& t, uint32_t stamp) {
    std::string out;
    out.reserve(64 + static_cast<size_t>(t.bytes()));
    put(out, stamp);
    put(out, t.scale);
    for (const size_t v : {t.bricks.size(), t.corners.size() / ProbeTile::kBrickProbes, t.visibility.size() / ProbeTile::kMapTexels}) put(out, static_cast<uint32_t>(v));
    put(out, uint32_t{t.followsDay()});
    for (const ProbeTile::Brick& b : t.bricks)
        for (const uint32_t v : {b.x, b.y, b.z, b.level, b.guarded, b.probes}) put(out, v);
    putAll(out, t.corners);
    putAll(out, t.light);
    putAll(out, t.visibility);
    if (t.followsDay()) {
        putAll(out, t.lamps);
        putAll(out, t.responseScale);
        putAll(out, t.response);
    }
    return out;
}

// None: it is damaged, or not of this head.
std::shared_ptr<const ProbeTile> readTile(std::string_view bytes, uint32_t version, uint32_t stamp, uint32_t tileBricks, size_t suns) {
    Reader r{bytes};
    if (r.get<uint32_t>() != stamp) return nullptr;
    auto t = std::make_shared<ProbeTile>();
    t->scale = r.get<float>();
    const uint64_t bricks = r.get<uint32_t>(), lists = r.get<uint32_t>(), maps = r.get<uint32_t>();
    const uint32_t day = r.get<uint32_t>();
    const uint64_t sources = day ? 3 + suns : 0, response = version < 3 ? ProbeTile::kBrickProbes * 6 : ProbeTile::kResponseBytes;
    // (before anything is allocated: it must be as long as it says)
    const uint64_t brick = 6 * 4 + ProbeTile::kLightValues * 2 + (day ? ProbeTile::kLightValues * 2 + sources * (4 + response) : 0);
    if (!r.ok || day > 1 || bytes.size() - r.at != bricks * brick + lists * ProbeTile::kBrickProbes * sizeof(ProbeTile::Corner) + maps * ProbeTile::kMapTexels * 2) return nullptr;
    t->bricks.resize(static_cast<size_t>(bricks));
    for (ProbeTile::Brick& b : t->bricks)
        for (uint32_t* v : {&b.x, &b.y, &b.z, &b.level, &b.guarded, &b.probes}) *v = r.get<uint32_t>();
    r.all(t->corners, lists * ProbeTile::kBrickProbes);
    r.all(t->light, bricks * ProbeTile::kLightValues);
    r.all(t->visibility, maps * ProbeTile::kMapTexels);
    if (day) {
        r.all(t->lamps, bricks * ProbeTile::kLightValues);
        r.all(t->responseScale, bricks * sources);
        r.all(t->response, bricks * sources * response);
        if (version < 3) {
            std::vector<uint8_t> now(t->response.size() / 6 * 7);
            for (size_t i = 0; i < t->response.size() / 6; ++i) {
                const uint8_t* from = &t->response[i * 6];
                float share[3];
                for (int c = 0; c < 3; ++c) share[c] = static_cast<float>(from[c]) * static_cast<float>(from[c]) / (255.0f * 255.0f);
                render::packShare(share, &now[i * 7]);
                std::copy_n(from + 3, 3, &now[i * 7 + 4]);
            }
            t->response = std::move(now);
        }
    }
    if (!r.ok || std::any_of(t->bricks.begin(), t->bricks.end(), [](const ProbeTile::Brick& b) { return b.level > 9; })) return nullptr;
    t->index(tileBricks);  // (what does not fit is left out of it, and found right after)
    return t->valid(tileBricks, suns) ? t : nullptr;
}

struct Head {
    std::shared_ptr<BakedProbes> probes;
    std::shared_ptr<ProbeGrid> grid;  // probes->grid, still to be filled
    uint32_t version = 0, stamp = 0;
    std::vector<Entry> entries;
};

// How long the head is, from the first kStart bytes; 0 (and `error`): no file of ours.
uint32_t headBytes(std::string_view start, std::string* error) {
    const auto no = [&](const char* why) {
        if (error) *error = why;
        return 0u;
    };
    if (start.size() < sizeof kMagic || std::memcmp(start.data(), kMagic, sizeof kMagic) != 0) return no("no .lightprobes file");
    Reader r{start, sizeof kMagic};
    const uint32_t version = r.get<uint32_t>(), bytes = r.get<uint32_t>();
    if (r.ok && version > kVersion) return no("light probes of a newer engine: update the engine or bake them again");
    if (r.ok && version < kOldest && version > 0) return no("light probes of an older engine: bake them again");
    if (!r.ok || version < kOldest || bytes < kStart) return no(kDamaged);
    return bytes;
}

bool readHead(std::string_view bytes, uint64_t fileBytes, Head& head, std::string* error) {
    const auto no = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    const uint32_t length = headBytes(bytes, error);
    if (!length) return false;
    if (bytes.size() < length) return no(kDamaged);
    head.version = Reader{bytes, sizeof kMagic}.get<uint32_t>();
    Reader r{bytes.substr(0, length), kStart - 4};
    head.stamp = r.get<uint32_t>();
    head.probes = std::make_shared<BakedProbes>();
    head.grid = std::make_shared<ProbeGrid>();
    BakedProbes& p = *head.probes;
    ProbeGrid& g = *head.grid;
    for (Vec3* v : {&p.corner, &p.size, &p.center}) *v = r.get<Vec3>();
    for (float* v : {&p.spacing, &p.widest}) *v = r.get<float>();
    for (uint32_t* v : {&p.placement, &p.followDay, &p.samples, &p.probes, &p.inWalls}) *v = r.get<uint32_t>();
    g.spacing = r.get<float>();
    for (uint32_t* v : {&g.bricksX, &g.bricksY, &g.bricksZ, &g.tileBricks}) *v = r.get<uint32_t>();
    const uint64_t suns = r.get<uint32_t>(), tiles = r.get<uint32_t>();
    if (!r.ok || length - r.at != suns * sizeof(Vec3) + tiles * sizeof(Entry)) return no(kDamaged);
    r.all(g.suns, suns);
    r.all(head.entries, tiles);
    if (!r.ok || !g.valid()) return no(kDamaged);
    for (size_t i = 0; i < head.entries.size(); ++i) {
        const Entry& e = head.entries[i];
        if (e.index >= g.tileCount() || (i && e.index <= head.entries[i - 1].index) || e.at < length || e.at > fileBytes || e.bytes > fileBytes - e.at) return no(kDamaged);
        p.tileBytes += e.bytes;
    }
    p.grid = head.grid;
    return true;
}

// The tiles of a file, read in the background as they are asked for.
class FileTiles final : public render::ProbeTileSource {
public:
    FileTiles(std::filesystem::path file, Head head) : state_(std::make_shared<State>()) {
        state_->file = std::move(file);
        state_->version = head.version;
        state_->stamp = head.stamp;
        state_->tileBricks = head.grid->tileBricks;
        state_->suns = head.grid->suns.size();
        state_->entries = std::move(head.entries);
        state_->tiles.resize(state_->entries.size());
    }
    std::shared_ptr<const ProbeTile> tile(uint32_t index) override {
        const size_t i = find(index);
        if (i == SIZE_MAX) return nullptr;
        const std::scoped_lock lock(state_->mutex);
        State::Tile& t = state_->tiles[i];
        if (auto here = t.tile.lock()) return here;
        // (few at a time: who asks begins with those it wants most, and asks again)
        if (t.loading || t.broken || state_->loading >= kAtOnce) return nullptr;
        t.loading = true;
        ++state_->loading;
        JobSystem::instance().run([state = state_, i] { state->load(i); }, JobSystem::Priority::Background);
        return t.tile.lock();  // (without threads it is here already)
    }
    bool has(uint32_t index) const override {
        const size_t i = find(index);
        if (i == SIZE_MAX) return false;
        const std::scoped_lock lock(state_->mutex);
        return !state_->tiles[i].broken;
    }

private:
    static constexpr uint32_t kAtOnce = 4;
    static constexpr size_t kRecent = 16;  // tiles that stay although nobody took them yet
    struct State {
        std::filesystem::path file;
        uint32_t version = 0, stamp = 0, tileBricks = 0;
        size_t suns = 0;
        std::vector<Entry> entries;
        struct Tile {
            std::weak_ptr<const ProbeTile> tile;
            bool loading = false, broken = false;
        };
        std::recursive_mutex mutex;  // (recursive: without threads a job runs inside of tile())
        std::vector<Tile> tiles;     // per entry
        std::deque<std::shared_ptr<const ProbeTile>> recent;
        uint32_t loading = 0;

        void load(size_t i) {
            const Entry& e = entries[i];
            std::shared_ptr<const ProbeTile> made;
            std::string bytes(e.bytes, '\0');
            // (opened every time: a file that is held open could not be replaced by a new bake)
            if (const auto f = vfs::open(file); f && f->read(e.at, bytes.data(), bytes.size()) == bytes.size()) made = readTile(bytes, version, stamp, tileBricks, suns);
            const std::scoped_lock lock(mutex);
            Tile& t = tiles[i];
            t.loading = false;
            --loading;
            if (!made) {
                if (!std::exchange(broken, true)) logWarn("light probes: {}: a tile cannot be read (its file was replaced or is damaged)", file.filename().string());
                t.broken = true;
                return;
            }
            t.tile = made;
            recent.push_back(std::move(made));
            if (recent.size() > kRecent) recent.pop_front();
        }
        bool broken = false;  // said so
    };
    size_t find(uint32_t index) const {
        const auto& all = state_->entries;
        const auto it = std::lower_bound(all.begin(), all.end(), index, [](const Entry& e, uint32_t v) { return e.index < v; });
        return it == all.end() || it->index != index ? SIZE_MAX : static_cast<size_t>(it - all.begin());
    }
    std::shared_ptr<State> state_;  // shared with the jobs
};

AssetLoaderSet& loaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.kind = AssetType::LightProbes;
            options.label = "light probes";
            manager.registerLoader<BakedProbes>([](const std::filesystem::path& file, std::string* error) { return openProbes(file, error); },
                                                [](const BakedProbes& p) { return p.bytes(); }, options);
        },
        [](AssetManager& manager) { manager.unregisterLoader<BakedProbes>(); });
    return set;
}

}  // namespace

std::string writeProbes(const BakedProbes& p) {
    const ProbeGrid empty;
    const ProbeGrid& g = p.grid ? *p.grid : empty;
    std::vector<uint32_t> which;
    for (uint32_t i = 0; i < g.tiles.size(); ++i)
        if (g.tiles[i] && !g.tiles[i]->bricks.empty()) which.push_back(i);
    std::string head;
    for (const Vec3 v : {p.corner, p.size, p.center}) put(head, v);
    for (const float v : {p.spacing, p.widest}) put(head, v);
    for (const uint32_t v : {p.placement, p.followDay, p.samples, p.probes, p.inWalls}) put(head, v);
    put(head, g.spacing);
    for (const uint32_t v : {g.bricksX, g.bricksY, g.bricksZ, g.tileBricks, static_cast<uint32_t>(g.suns.size()), static_cast<uint32_t>(which.size())}) put(head, v);
    putAll(head, g.suns);
    // The stamp: of what the tiles hold, so that a tile of another bake is never taken for one of this.
    uint64_t hash = 0xCBF29CE484222325ull;
    const auto mix = [&](const void* data, size_t bytes) {
        for (size_t i = 0; i < bytes; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 0x100000001B3ull;
    };
    mix(head.data(), head.size());
    for (const uint32_t i : which) mix(&i, 4), mix(g.tiles[i]->light.data(), g.tiles[i]->light.size() * 2);
    const auto stamp = static_cast<uint32_t>(hash ^ (hash >> 32));

    const auto length = static_cast<uint32_t>(kStart + head.size() + which.size() * sizeof(Entry));
    std::string tiles;
    for (const uint32_t i : which) {
        const std::string bytes = writeTile(*g.tiles[i], stamp);
        put(head, Entry{i, static_cast<uint32_t>(bytes.size()), length + tiles.size()});
        tiles += bytes;
    }
    std::string out(kMagic, sizeof kMagic);
    out.reserve(length + tiles.size());
    for (const uint32_t v : {kVersion, length, stamp}) put(out, v);
    out += head;
    out += tiles;
    return out;
}

std::shared_ptr<BakedProbes> readProbes(const std::string& bytes, std::string* error) {
    Head head;
    if (!readHead(bytes, bytes.size(), head, error)) return nullptr;
    head.grid->tiles.resize(head.grid->tileCount());
    for (const Entry& e : head.entries) {
        auto tile = readTile(std::string_view(bytes).substr(static_cast<size_t>(e.at), e.bytes), head.version, head.stamp, head.grid->tileBricks, head.grid->suns.size());
        if (!tile) {
            if (error) *error = kDamaged;
            return nullptr;
        }
        head.grid->tiles[e.index] = std::move(tile);
    }
    return head.probes;
}

std::shared_ptr<BakedProbes> openProbes(const std::filesystem::path& file, std::string* error, uint64_t whole) {
    const auto f = vfs::open(file, error);
    if (!f) return nullptr;
    if (f->size() <= whole) return loadProbes(file, error);
    std::string bytes(kStart, '\0');
    bytes.resize(f->read(0, bytes.data(), bytes.size()));
    const uint32_t length = headBytes(bytes, error);
    if (!length) return nullptr;
    bytes.resize(static_cast<size_t>(std::min<uint64_t>(length, f->size())));
    bytes.resize(f->read(0, bytes.data(), bytes.size()));
    Head head;
    if (!readHead(bytes, f->size(), head, error)) return nullptr;
    const std::shared_ptr<BakedProbes> out = head.probes;
    const std::shared_ptr<ProbeGrid> grid = head.grid;
    grid->source = std::make_shared<FileTiles>(file, std::move(head));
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
