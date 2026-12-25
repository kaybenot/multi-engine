#include "NavLive.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

#include <DetourAlloc.h>
#include <DetourNavMesh.h>

#include "me/assets/GeneratedAssets.h"
#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/physics/LiveHeightFields.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::nav {

namespace {

constexpr uint64_t kScanEvery = 4;       // ticks between looks at the world's terrains and players
constexpr size_t kTilesPerJob = 4;       // tiles next to each other share what is gathered for them
constexpr uint32_t kFirstTiles = 1024;  // room in a mesh beyond the baked tiles; doubled when it is full

// The fields of a Terrain this needs, by name (package me.terrain may be missing).
struct TerrainFields {
    ComponentId terrain, world, anchor, transform, collider;
    uint32_t data = UINT32_MAX, collision = UINT32_MAX;
    explicit TerrainFields(const ComponentRegistry& reg)
        : terrain(reg.idOf("MultiEngine.Terrain")), world(reg.idOf("MultiEngine.TerrainWorld")), anchor(reg.idOf("MultiEngine.TerrainAnchor")),
          transform(reg.idOf(kTransformName)), collider(reg.idOf(kColliderName)) {
        if (terrain == kInvalidComponent) return;
        for (const FieldDesc& f : reg.get(terrain).fields) {
            if (f.name == "data" && f.size == 8) data = f.offset;
            if (f.name == "collision" && f.size == 4) collision = f.offset;
        }
    }
    uint64_t asset(const void* component) const {
        uint64_t id = 0;
        uint32_t collides = 1;
        if (data != UINT32_MAX) std::memcpy(&id, static_cast<const uint8_t*>(component) + data, 8);
        if (collision != UINT32_MAX) std::memcpy(&collides, static_cast<const uint8_t*>(component) + collision, 4);
        return collides ? id : 0;
    }
};

float distanceTo(const WorldPosition& p, double x0, double z0, double x1, double z1) {
    const double x = p.exactX(), z = p.exactZ();
    const double dx = std::max({x0 - x, x - x1, 0.0}), dz = std::max({z0 - z, z - z1, 0.0});
    return static_cast<float>(std::sqrt(dx * dx + dz * dz));
}

}  // namespace

void registerGroundLoaders(AssetManager& manager) {
    AssetLoaderOptions options;
    options.importedExtension = ".hcol";
    options.optional = true;
    options.label = "navigation";
    options.budget = 32u << 20;  // the terrains around a few players: tiles are made from the same ones for a while
    manager.registerLoader<HeightFieldCollision>(
        [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<HeightFieldCollision> {
            auto field = std::make_shared<HeightFieldCollision>();
            return readHeightFieldCollision(file, *field, error) ? field : nullptr;
        },
        [](const HeightFieldCollision& f) { return sizeof(f) + f.heights.size() * sizeof(float); }, options);
    options.budget = 1u << 20;
    manager.registerLoader<GroundInfo>(
        [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<GroundInfo> {
            HeightFieldCollision field;
            if (!readHeightFieldCollision(file, field, error, true)) return nullptr;
            return std::make_shared<GroundInfo>(GroundInfo{field.samples, field.cellSize, field.minHeight, field.maxHeight});
        },
        [](const GroundInfo& i) { return sizeof(i); }, options);
}

void unregisterGroundLoaders(AssetManager& manager) {
    manager.unregisterLoader<HeightFieldCollision>();
    manager.unregisterLoader<GroundInfo>();
}

// ================================================================================ a few tiles in the background

struct LiveNavMesh::Job {
    // Heights that may change while the job runs are read when it starts; whatever changes after that queues the tile again.
    struct Changed {
        uint64_t asset = 0;
        WorldPosition origin;
        float cellSize = 1.0f;
        uint32_t x = 0, z = 0, samples = 0;  // a square
    };
    BakeInput input;
    std::vector<Changed> changed;
    struct Place {
        int32_t x = 0, z = 0;
        std::vector<std::shared_ptr<const TileData>> made;  // per agent type; empty: it did not work
    };
    std::vector<Place> places;
    float ms = 0.0f;
    std::atomic<bool> cancel{false}, done{false};
    bool collected = false;  // collect() took its tiles (the instance's thread only)
    JobSystem::Handle handle;

    void run() {
        ME_PROFILE_SCOPE("Navigation: tiles while playing");
        const auto start = std::chrono::steady_clock::now();
        if (readChanged())
            for (Place& p : places)
                for (uint32_t type = 0; type < input.settings.agentTypes.size() && !cancel; ++type) {
                    auto tile = std::make_shared<TileData>();
                    std::string error;
                    if (!buildNavTile(input, type, p.x, p.z, *tile, &error))
                        logWarn("navigation: tile {},{} of {}: {}", p.x, p.z, input.settings.agentTypes[type].name, error);
                    p.made.push_back(std::move(tile));
                }
        ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
        done.store(true, std::memory_order_release);
    }
    bool readChanged() {
        const LiveHeightFields* fields = liveHeightFields();
        for (const Changed& c : changed) {
            HeightFieldPatch patch{c.x, c.z, c.samples, c.samples, {}};
            if (!fields || !fields->read(c.asset, patch)) return false;
            auto field = std::make_shared<HeightFieldCollision>();
            field->samples = c.samples;
            field->cellSize = c.cellSize;
            field->heights = std::move(patch.heights);
            HeightFieldSource source;
            source.origin = c.origin + Vec3{static_cast<float>(c.x) * c.cellSize, 0.0f, static_cast<float>(c.z) * c.cellSize};
            const float size = static_cast<float>(c.samples - 1) * c.cellSize;
            for (const float h : field->heights)
                if (h != kHeightFieldHole) {
                    source.bounds.add(source.origin + Vec3{0.0f, h, 0.0f});
                    source.bounds.add(source.origin + Vec3{size, h, size});
                }
            source.field = std::move(field);
            input.bounds.add(source.bounds);
            input.heightFields.push_back(std::move(source));
        }
        return true;
    }
};

// ================================================================================ the meshes

LiveNavMesh::LiveNavMesh(const NavigationSettings& settings, std::shared_ptr<const NavMeshSet> baked, const AssetDatabase* assets)
    : settings_(settings), baked_(std::move(baked)), assets_(assets), set_(std::make_shared<NavMeshSet>()) {
    tileSize_ = bakedTileSize(settings_);
    if (baked_ && std::abs(baked_->tileSize - tileSize_) > 1e-3f) {
        logWarn("navigation: the map was baked with tiles of {} m, the settings say {} m now: ground that is generated or changed gets no navigation mesh until it is baked again",
                baked_->tileSize, tileSize_);
        settings_.agentTypes.clear();
    }
    for (uint32_t i = 0; i < settings_.agentTypes.size(); ++i) border_ = std::max<double>(border_, tileBorder(settings_, i));
    if (baked_) set_->folder = baked_->folder;
    set_->tileSize = static_cast<float>(tileSize_);
    set_->cellSize = settings_.bake.cellSize;
    set_->cellHeight = settings_.bake.cellHeight;
    set_->mapCellSize = baked_ ? baked_->mapCellSize : 0.0f;
    for (const NavAgentType& type : settings.agentTypes) {
        LoadedAgentMesh mesh;
        mesh.type = type;
        const LoadedAgentMesh* from = baked_ ? baked_->find(type.name) : nullptr;
        if (from && from->mesh) {
            mesh.settingsHash = from->settingsHash;
            mesh.mesh = copyNavMesh(*from->mesh, from->mesh->getMaxTiles() + static_cast<int>(kFirstTiles));
            mesh.tiles = from->tiles;
            mesh.polygons = from->polygons;
            mesh.bytes = from->bytes;
            mesh.maxPolys = from->maxPolys;
        } else {
            AgentMesh none;
            none.type = type;
            mesh.mesh = createNavMesh(none, set_->tileSize, kFirstTiles);
        }
        if (!mesh.mesh) logError("navigation: out of memory for the mesh of {}", type.name);
        set_->agents.push_back(std::move(mesh));
    }
}

LiveNavMesh::~LiveNavMesh() {
    for (const auto& job : jobs_) job->cancel = true;
    for (const auto& job : jobs_) JobSystem::instance().wait(job->handle);
}

bool LiveNavMesh::needed(const World& world, bool baked) {
    const TerrainFields fields(world.registry());
    if (fields.world != kInvalidComponent && !world.entitiesWith(fields.world).empty()) return true;
    const LiveHeightFields* changed = baked ? liveHeightFields() : nullptr;
    if (!changed || fields.terrain == kInvalidComponent) return false;
    LiveHeightField live;
    for (const EntityId e : world.entitiesWith(fields.terrain))
        if (const uint64_t asset = fields.asset(world.get(fields.terrain, e)); asset && changed->find(asset, live)) return true;
    return false;
}

void LiveNavMesh::update(const World& world, const std::vector<Vec3>& players, std::vector<std::vector<uint64_t>>& changed) {
    ME_PROFILE_SCOPE("Navigation: ground made while playing");
    changed.resize(set_->agents.size());
    if (settings_.agentTypes.empty()) return;
    if (clock_++ % kScanEvery == 0) scan(world, players);
    collect(changed);
    const size_t most = std::clamp<size_t>(JobSystem::instance().workers() / 2, 1, 4);  // others load things too
    while (jobs_.size() < most && start(world)) {}
    stats_.tiles = stats_.waiting = 0;
    for (const auto& [key, t] : tiles_) {
        stats_.tiles += t.built ? 1 : 0;
        stats_.waiting += t.queued || t.building ? 1 : 0;
    }
    for (const auto& [e, g] : grounds_)  // (its size is being read: which tiles it needs is not known yet)
        if (g.size == 0.0f && g.info.state() == AssetState::Loading) ++stats_.waiting;
}

LiveNavMesh::Tile& LiveNavMesh::tileAt(int32_t x, int32_t z) {
    Tile& t = tiles_[tileKey(x, z)];
    t.x = x;
    t.z = z;
    return t;
}

uint64_t LiveNavMesh::groundsOf(const Tile& t) const {
    const double x0 = static_cast<double>(t.x) * tileSize_ - border_, z0 = static_cast<double>(t.z) * tileSize_ - border_;
    const double side = tileSize_ + 2.0f * border_;
    uint64_t sum = 0;  // (the same in any order)
    for (const auto& [e, g] : grounds_)
        if (g.touches(x0, z0, x0 + side, z0 + side)) {
            uint64_t h = hashCombine(hashCombine(0x67726F756E64ull, e), g.original);
            for (const double v : {g.origin.exactX(), g.origin.exactY(), g.origin.exactZ()}) {
                uint64_t bits;
                std::memcpy(&bits, &v, 8);
                h = hashCombine(h, bits);
            }
            sum += h;
        }
    return sum;
}

void LiveNavMesh::mark(const Ground& g, uint32_t x, uint32_t z, uint32_t width, uint32_t height, bool onlyTouched) {
    // the triangles between a changed sample and its neighbors, and the tiles that look at them
    const double gx = g.origin.exactX(), gz = g.origin.exactZ();
    const double x0 = gx + (static_cast<float>(x) - 1.0f) * g.cellSize - border_, x1 = gx + static_cast<float>(x + width) * g.cellSize + border_;
    const double z0 = gz + (static_cast<float>(z) - 1.0f) * g.cellSize - border_, z1 = gz + static_cast<float>(z + height) * g.cellSize + border_;
    const LiveHeightFields* fields = liveHeightFields();
    const auto tx1 = static_cast<int32_t>(std::floor(x1 / tileSize_)), tz1 = static_cast<int32_t>(std::floor(z1 / tileSize_));
    for (auto tz = static_cast<int32_t>(std::floor(z0 / tileSize_)); tz <= tz1; ++tz)
        for (auto tx = static_cast<int32_t>(std::floor(x0 / tileSize_)); tx <= tx1; ++tx) {
            const auto it = tiles_.find(tileKey(tx, tz));
            if (g.generated && (it == tiles_.end() || !(it->second.generated || it->second.kept))) continue;  // made when a player is near
            if (onlyTouched && fields) {
                const auto sample = [&](int32_t tile, double origin, double edge) {
                    return static_cast<uint32_t>(std::clamp((static_cast<double>(tile) * tileSize_ + edge - origin) / g.cellSize, 0.0, static_cast<double>(g.samples - 1)));
                };
                const double far = tileSize_ + border_ + g.cellSize;
                const uint32_t sx = sample(tx, gx, -border_ - g.cellSize), sz = sample(tz, gz, -border_ - g.cellSize);
                if (!fields->touched(g.asset, sx, sz, sample(tx, gx, far) - sx + 1, sample(tz, gz, far) - sz + 1)) continue;
            }
            Tile& t = it == tiles_.end() ? tileAt(tx, tz) : it->second;
            t.queued = true;
            if (!t.generated) t.kept = true;
        }
}

void LiveNavMesh::rebuild(const WorldPosition& center, float radius) {
    if (settings_.agentTypes.empty()) return;
    const double reach = std::max(radius, 0.0f) + border_, cx = center.exactX(), cz = center.exactZ();
    const auto x1 = static_cast<int32_t>(std::floor((cx + reach) / tileSize_)), z1 = static_cast<int32_t>(std::floor((cz + reach) / tileSize_));
    for (auto z = static_cast<int32_t>(std::floor((cz - reach) / tileSize_)); z <= z1; ++z)
        for (auto x = static_cast<int32_t>(std::floor((cx - reach) / tileSize_)); x <= x1; ++x) {
            const double tx = static_cast<double>(x) * tileSize_, tz = static_cast<double>(z) * tileSize_;
            if (distanceTo(center, tx, tz, tx + tileSize_, tz + tileSize_) > reach) continue;
            const auto it = tiles_.find(tileKey(x, z));
            if (it == tiles_.end())  // on generated ground far from everyone there is nothing to keep up to date
                if (std::any_of(grounds_.begin(), grounds_.end(), [&](const auto& g) { return g.second.generated && g.second.touches(tx, tz, tx + tileSize_, tz + tileSize_); }))
                    continue;
            Tile& t = it == tiles_.end() ? tileAt(x, z) : it->second;
            t.queued = true;
            if (!t.generated) t.kept = true;
        }
}

// ================================================================================ what is needed

void LiveNavMesh::scan(const World& world, const std::vector<Vec3>& players) {
    const TerrainFields fields(world.registry());
    const LiveHeightFields* live = liveHeightFields();
    points_.assign(players.begin(), players.end());
    if (fields.anchor != kInvalidComponent && fields.transform != kInvalidComponent)
        for (const EntityId e : world.entitiesWith(fields.anchor))
            if (const auto* t = static_cast<const Transform*>(world.get(fields.transform, e))) points_.push_back(t->position);

    // ---- the terrains
    bool groundsChanged = false;
    for (auto& [e, g] : grounds_) g.seen = false;
    if (fields.terrain != kInvalidComponent && fields.transform != kInvalidComponent)
        for (const EntityId e : world.entitiesWith(fields.terrain)) {
            const uint64_t asset = fields.asset(world.get(fields.terrain, e));
            const auto* t = static_cast<const Transform*>(world.get(fields.transform, e));
            if (!asset || !t || (fields.collider != kInvalidComponent && world.has(fields.collider, e))) continue;  // (its own collider counts, as in physics)
            LiveHeightField now;
            const bool isLive = live && live->find(asset, now);
            const uint64_t original = isLive ? now.original : asset;
            Ground& g = grounds_[e];
            g.seen = true;
            if (g.original != original) {
                g = Ground{};
                g.entity = e;
                g.original = original;
                g.seen = true;
                g.generated = GeneratedAssets::instance().contains(original);
                g.info = AssetManager::instance().load<GroundInfo>(original);
            }
            if (const WorldPosition& p = t->position; p.exactX() != g.origin.exactX() || p.exactY() != g.origin.exactY() || p.exactZ() != g.origin.exactZ()) {
                g.origin = p;
                groundsChanged = groundsChanged || g.size > 0.0f;
            }
            if (g.size == 0.0f)
                if (const std::shared_ptr<const GroundInfo> info = g.info.get()) {
                    g.samples = info->samples;
                    g.cellSize = info->cellSize;
                    g.size = static_cast<float>(info->samples - 1) * info->cellSize;
                    g.minHeight = info->minHeight;
                    g.maxHeight = info->maxHeight;
                    groundsChanged = true;
                }
            g.asset = asset;
            if (g.size == 0.0f) continue;
            if (isLive && now.version != g.version) {
                HeightFieldPatch patch;
                live->changes(asset, g.version, 1, patch);
                if (patch.width && patch.height) mark(g, patch.x, patch.z, patch.width, patch.height, g.version == 0);
                g.version = now.version;
            } else if (!isLive && g.version) {  // as it was
                g.version = 0;
                for (auto& [key, tile] : tiles_) {
                    const double x = static_cast<double>(tile.x) * tileSize_ - border_, z = static_cast<double>(tile.z) * tileSize_ - border_;
                    if (g.touches(x, z, x + tileSize_ + 2.0f * border_, z + tileSize_ + 2.0f * border_)) tile.queued = true;
                }
            }
        }
    groundsChanged = std::erase_if(grounds_, [](const auto& g) { return !g.second.seen; }) > 0 || groundsChanged;

    // ---- the tiles around players, on generated ground
    const float reach = std::max(settings_.runtime.liveDistance, 0.0f);
    for (auto& [key, t] : tiles_) t.near = false;
    std::vector<const Ground*> generated;
    for (const auto& [e, g] : grounds_)
        if (g.generated && g.size > 0.0f) generated.push_back(&g);
    for (const WorldPosition& p : points_) {
        if (generated.empty() || !std::isfinite(p.x) || !std::isfinite(p.z)) continue;
        const double edge = reach + tileSize_ * 0.5, px = p.exactX(), pz = p.exactZ();  // a tile that is there stays a little longer
        const auto x1 = static_cast<int32_t>(std::floor((px + edge) / tileSize_)), z1 = static_cast<int32_t>(std::floor((pz + edge) / tileSize_));
        for (auto z = static_cast<int32_t>(std::floor((pz - edge) / tileSize_)); z <= z1; ++z)
            for (auto x = static_cast<int32_t>(std::floor((px - edge) / tileSize_)); x <= x1; ++x) {
                const double tx = static_cast<double>(x) * tileSize_, tz = static_cast<double>(z) * tileSize_;
                const float distance = distanceTo(p, tx, tz, tx + tileSize_, tz + tileSize_);
                if (distance > edge) continue;
                const auto it = tiles_.find(tileKey(x, z));
                if (it == tiles_.end() && distance > reach) continue;
                if (!std::any_of(generated.begin(), generated.end(), [&](const Ground* g) { return g->touches(tx, tz, tx + tileSize_, tz + tileSize_); })) continue;
                Tile& t = it == tiles_.end() ? tileAt(x, z) : it->second;
                if (!t.generated && !t.kept) t.queued = true;
                t.generated = t.near = true;
            }
    }
    for (auto& [key, t] : tiles_) {
        t.distance = 1e30f;
        const double tx = static_cast<double>(t.x) * tileSize_, tz = static_cast<double>(t.z) * tileSize_;
        for (const WorldPosition& p : points_) t.distance = std::min(t.distance, distanceTo(p, tx, tz, tx + tileSize_, tz + tileSize_));
        if (groundsChanged && !t.queued && t.grounds != groundsOf(t)) t.queued = true;
        if (t.generated && !t.near) {
            t.generated = false;
            if (!t.kept) t.queued = false;  // collect() takes it out
        }
    }
}

bool LiveNavMesh::pending(const WorldPosition& p) const {
    const double px = p.exactX(), pz = p.exactZ();
    const auto x = static_cast<int32_t>(std::floor(px / tileSize_)), z = static_cast<int32_t>(std::floor(pz / tileSize_));
    if (const auto it = tiles_.find(tileKey(x, z)); it != tiles_.end()) return !it->second.built;
    // The ground itself may still be on its way.
    if (std::any_of(grounds_.begin(), grounds_.end(), [&](const auto& g) { return !g.second.generated && g.second.touches(px, pz, px, pz); })) return false;
    return std::any_of(points_.begin(), points_.end(), [&](const WorldPosition& near) { return distanceTo(near, px, pz, px, pz) <= settings_.runtime.liveDistance; });
}

// ================================================================================ making tiles

// Hands the most urgent tiles whose ground is in memory to a job. False: there is nothing to do (yet).
bool LiveNavMesh::start(const World& world) {
    std::vector<Tile*> queue;
    for (auto& [key, t] : tiles_)
        if (t.queued && !t.building && (t.generated || t.kept)) queue.push_back(&t);
    if (queue.empty()) {
        if (jobs_.empty())
            for (auto& [e, g] : grounds_) g.field = {};  // may go from memory
        return false;
    }
    const size_t first = std::min<size_t>(queue.size(), 16);
    std::partial_sort(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(first), queue.end(), [](const Tile* a, const Tile* b) {
        return a->distance != b->distance ? a->distance < b->distance : std::pair(a->z, a->x) < std::pair(b->z, b->x);
    });
    // The heights a tile needs: false while they are being read.
    const auto ready = [&](const Tile& t) {
        const double x = static_cast<double>(t.x) * tileSize_ - border_, z = static_cast<double>(t.z) * tileSize_ - border_, side = tileSize_ + 2.0f * border_;
        bool all = true;
        for (auto& [e, g] : grounds_) {
            if (!g.touches(x, z, x + side, z + side) || g.version) continue;
            if (!g.field) g.field = AssetManager::instance().load<HeightFieldCollision>(g.original);
            if (g.field.state() == AssetState::Loading) all = false;
        }
        return all;
    };
    std::vector<Tile*> batch;
    for (size_t i = 0; i < first && batch.size() < kTilesPerJob; ++i) {
        Tile* t = queue[i];
        if (!batch.empty() && (std::abs(t->x - batch[0]->x) > 2 || std::abs(t->z - batch[0]->z) > 2)) continue;
        if (ready(*t)) batch.push_back(t);
    }
    if (batch.empty()) return false;
    ME_PROFILE_SCOPE("Navigation: gather around tiles");

    Bounds area;
    for (const Tile* t : batch) {
        area.add(static_cast<double>(t->x) * tileSize_ - border_, 0.0, static_cast<double>(t->z) * tileSize_ - border_);
        area.add(static_cast<double>(t->x + 1) * tileSize_ + border_, 0.0, static_cast<double>(t->z + 1) * tileSize_ + border_);
    }
    auto job = std::make_shared<Job>();
    GatherOptions options;
    options.area = &area;
    options.meshes = &collisions_;
    options.terrains = false;
    options.playing = true;
    job->input = gatherBakeInput(world, settings_, assets_, options);
    for (const auto& [e, g] : grounds_) {
        if (!g.touches(area.min[0], area.min[2], area.max[0], area.max[2])) continue;
        if (g.version) {
            const auto sample = [&](double at, double origin) { return std::clamp((at - origin) / g.cellSize, 0.0, static_cast<double>(g.samples - 1)); };
            Job::Changed c;
            c.asset = g.asset;
            c.origin = g.origin;
            c.cellSize = g.cellSize;
            c.x = static_cast<uint32_t>(std::floor(sample(area.min[0], g.origin.exactX())));
            c.z = static_cast<uint32_t>(std::floor(sample(area.min[2], g.origin.exactZ())));
            c.samples = 1 + std::max(static_cast<uint32_t>(std::ceil(sample(area.max[0], g.origin.exactX()))) - c.x, static_cast<uint32_t>(std::ceil(sample(area.max[2], g.origin.exactZ()))) - c.z);
            if (c.samples >= 2) job->changed.push_back(c);
            continue;
        }
        const std::shared_ptr<const HeightFieldCollision> field = g.field.get();
        if (!field) continue;  // it has no collision file
        HeightFieldSource source;
        source.origin = g.origin;
        source.bounds.add(g.origin + Vec3{0.0f, field->minHeight, 0.0f});
        source.bounds.add(g.origin + Vec3{g.size, field->maxHeight, g.size});
        source.field = field;
        job->input.bounds.add(source.bounds);
        job->input.heightFields.push_back(std::move(source));
    }
    for (Tile* t : batch) {
        t->queued = false;
        t->building = true;
        t->grounds = groundsOf(*t);
        job->places.push_back({t->x, t->z, {}});
    }
    job->handle = JobSystem::instance().run([job] { job->run(); }, JobSystem::Priority::Background);
    jobs_.push_back(std::move(job));
    return true;
}

// Puts what is finished into the meshes, takes out what nobody needs any more.
void LiveNavMesh::collect(std::vector<std::vector<uint64_t>>& changed) {
    for (const auto& job : jobs_) {
        if (!job->done.load(std::memory_order_acquire)) continue;
        job->collected = true;
        for (Job::Place& p : job->places) {
            const auto it = tiles_.find(tileKey(p.x, p.z));
            if (it == tiles_.end()) continue;
            Tile& t = it->second;
            t.building = false;
            if (p.made.size() != settings_.agentTypes.size()) {  // the ground went away meanwhile: the next scan says what is there
                t.queued = true;
                continue;
            }
            for (uint32_t type = 0; type < p.made.size(); ++type) {
                const bool same = t.built && type < t.made.size() && t.made[type] && t.made[type]->mesh == p.made[type]->mesh;
                if (same) p.made[type] = t.made[type];
                else put(type, t, p.made[type].get(), changed[type]);
            }
            t.made = std::move(p.made);
            t.built = true;
            ++stats_.made;
            const float ms = job->ms / static_cast<float>(job->places.size());
            stats_.msPerTile = stats_.made == 1 ? ms : stats_.msPerTile * 0.95f + ms * 0.05f;
        }
    }
    std::erase_if(jobs_, [](const auto& job) { return job->collected; });  // (not `done`: another may have ended since)
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        Tile& t = it->second;
        if (t.generated || t.kept || t.building) {
            ++it;
            continue;
        }
        if (t.built)
            for (uint32_t type = 0; type < settings_.agentTypes.size(); ++type) put(type, t, nullptr, changed[type]);
        it = tiles_.erase(it);
    }
}

// data: what is at the tile from now on (null: what was baked there, or nothing).
void LiveNavMesh::put(uint32_t agentType, const Tile& t, const TileData* data, std::vector<uint64_t>& changed) {
    LoadedAgentMesh& m = set_->agents[agentType];
    if (!m.mesh) return;
    dtMeshTile const* old[32];
    const int count = static_cast<const dtNavMesh&>(*m.mesh).getTilesAt(t.x, t.z, old, 32);
    const dtMeshTile* baked = nullptr;
    if (!data && baked_)
        if (const LoadedAgentMesh* from = baked_->find(m.type.name); from && from->mesh) baked = static_cast<const dtNavMesh&>(*from->mesh).getTileAt(t.x, t.z, 0);
    if (count == 0 && !baked && (!data || data->mesh.empty())) return;
    changed.push_back(tileKey(t.x, t.z));
    for (int i = 0; i < count; ++i) {
        m.polygons -= static_cast<uint64_t>(old[i]->header->polyCount);
        m.bytes -= static_cast<uint64_t>(old[i]->dataSize);
        --m.tiles;
        m.mesh->removeTile(m.mesh->getTileRef(old[i]), nullptr, nullptr);
    }
    const unsigned char* bytes = baked ? baked->data : data && !data->mesh.empty() ? data->mesh.data() : nullptr;
    if (!bytes) return;
    const int size = baked ? baked->dataSize : static_cast<int>(data->mesh.size());
    if (m.tiles >= static_cast<uint32_t>(m.mesh->getMaxTiles())) {
        NavMeshPtr larger = copyNavMesh(*m.mesh, m.mesh->getMaxTiles() * 2);
        if (larger) m.mesh = std::move(larger);
    }
    auto* copy = static_cast<unsigned char*>(dtAlloc(size, DT_ALLOC_PERM));
    if (!copy) return;
    std::memcpy(copy, bytes, static_cast<size_t>(size));
    if (dtStatusFailed(m.mesh->addTile(copy, size, DT_TILE_FREE_DATA, 0, nullptr))) {
        dtFree(copy);
        logWarn("navigation: tile {},{} of {} could not be added", t.x, t.z, m.type.name);
        return;
    }
    const auto polygons = static_cast<uint32_t>(reinterpret_cast<const dtMeshHeader*>(copy)->polyCount);
    ++m.tiles;
    m.polygons += polygons;
    m.bytes += static_cast<uint64_t>(size);
    m.maxPolys = std::max(m.maxPolys, polygons);
}

std::shared_ptr<const TileData> LiveNavMesh::tile(uint32_t agentType, uint64_t key) const {
    const auto it = tiles_.find(key);
    return it != tiles_.end() && it->second.built && agentType < it->second.made.size() ? it->second.made[agentType] : nullptr;
}

std::shared_ptr<const std::vector<TileData>> LiveNavMesh::layers(uint32_t agentType) const {
    auto all = std::make_shared<std::vector<TileData>>();
    const auto add = [&](const TileData& t) {
        TileData copy;
        copy.x = t.x;
        copy.z = t.z;
        copy.layers = t.layers;
        all->push_back(std::move(copy));
    };
    if (baked_ && agentType < set_->agents.size())
        if (const auto baked = baked_->layersOf(set_->agents[agentType].type.name))
            for (const TileData& t : *baked)
                if (!tile(agentType, tileKey(t.x, t.z))) add(t);
    for (const auto& [key, t] : tiles_)
        if (t.built && agentType < t.made.size() && t.made[agentType]) add(*t.made[agentType]);
    return all;
}

}  // namespace me::nav
