#include "me/terrain/TerrainWorldSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#include <nlohmann/json.hpp>

#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/rendering/RenderComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/world/World.h"

namespace me {

namespace {

constexpr float kUnderPlayer = 8.0f;    // m around a player whose ground is waited for
constexpr double kProbeInterval = 1.0;  // s between looks at the source file

std::mutex g_partsMutex;
std::vector<std::string>& parts() {
    static std::vector<std::string> names;
    return names;
}

struct Components {
    Components() = default;
    explicit Components(const ComponentRegistry& r)
        : ground(r, kTerrainWorldName), terrain(r, kTerrainName), anchor(r, kTerrainAnchorName), transform(r, kTransformName), camera(r, "MultiEngine.Camera") {}
    ComponentHandle<TerrainWorld> ground;
    ComponentHandle<Terrain> terrain;
    ComponentHandle<TerrainAnchor> anchor;
    ComponentHandle<Transform> transform;
    ComponentHandle<Camera> camera;
};

uint64_t tileKey(int32_t x, int32_t z) { return (uint64_t{static_cast<uint32_t>(x)} << 32) | static_cast<uint32_t>(z); }

bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Whether terrains made with one are also right for the other.
bool sameRecipe(const TerrainWorld& a, const TerrainWorld& b, const Terrain& la, const Terrain& lb, Vec3 oa, Vec3 ob) {
    return a.size == b.size && a.resolution == b.resolution && a.minHeight == b.minHeight && a.maxHeight == b.maxHeight && oa.x == ob.x && oa.y == ob.y &&
           oa.z == ob.z && std::strncmp(la.generator, lb.generator, sizeof(la.generator)) == 0 && la.generatorAsset == lb.generatorAsset &&
           la.generatorSeed == lb.generatorSeed && la.material == lb.material;
}

bool sameLook(const Terrain& a, const Terrain& b) {
    return a.material == b.material && a.detail == b.detail && a.castShadows == b.castShadows && a.collision == b.collision && a.friction == b.friction && a.layers == b.layers;
}

}  // namespace

void addTerrainWorldPart(const char* component) {
    std::lock_guard lock(g_partsMutex);
    if (std::find(parts().begin(), parts().end(), component) == parts().end()) parts().push_back(component);
}

void removeTerrainWorldPart(const char* component) {
    std::lock_guard lock(g_partsMutex);
    std::erase(parts(), std::string(component));
}

TerrainWorldSystem::~TerrainWorldSystem() {
    // the generator's package may go away next: no job may still be inside it
    for (const auto& job : jobs_)
        while (job->result.load(std::memory_order_acquire) == Made::No) std::this_thread::sleep_for(std::chrono::microseconds(500));
    for (auto& [owner, g] : grounds_)
        for (auto& [key, t] : g.tiles) {
            if (t.shown) forgetGeneratedTerrain(t.shown);
            if (t.wanted) forgetGeneratedTerrain(t.wanted);
        }
}

TerrainRecipe TerrainWorldSystem::recipe(const Ground& g, int32_t x, int32_t z) const {
    TerrainRecipe r;
    r.generator.assign(g.look.generator, strnlen(g.look.generator, sizeof(g.look.generator)));
    r.source = g.look.generatorAsset;
    r.seed = g.look.generatorSeed;
    r.origin = {g.origin.x + static_cast<float>(x) * g.settings.size, g.origin.y, g.origin.z + static_cast<float>(z) * g.settings.size};
    r.size = g.settings.size;
    r.resolution = g.settings.resolution;
    r.material = g.look.material;
    r.minHeight = g.settings.minHeight;
    r.maxHeight = g.settings.maxHeight;
    return r;
}

void TerrainWorldSystem::dropTile(World& world, Tile& t) {
    if (t.entity != kInvalidEntity && world.alive(t.entity)) world.destroy(t.entity);
    if (t.shown) forgetGeneratedTerrain(t.shown);
    if (t.wanted) forgetGeneratedTerrain(t.wanted);
    if (t.job) t.job->unwanted.store(true, std::memory_order_relaxed);
    t = {};
}

void TerrainWorldSystem::clear(World& world, Ground& g) {
    for (auto& [key, t] : g.tiles) dropTile(world, t);
    g.tiles.clear();
}

void TerrainWorldSystem::show(World& world, EntityId owner, const Ground& g, Tile& t) {
    const Components& c = resolvedComponents<Components>(world.registry());
    if (t.entity == kInvalidEntity || !world.alive(t.entity)) {
        t.entity = world.create();
        if (host_.hostIsServer())
            if (const ComponentId serverOnly = world.registry().idOf("MultiEngine.ServerOnly"); serverOnly != kInvalidComponent) world.add(serverOnly, t.entity);
        Transform* transform = world.add(c.transform, t.entity);
        *transform = Transform{};
        transform->position = recipe(g, t.x, t.z).origin;
        if (const ComponentId made = world.registry().idOf(kGeneratedTerrainTileName); made != kInvalidComponent) world.add(made, t.entity);
        std::lock_guard lock(g_partsMutex);
        for (const std::string& name : parts()) {
            const ComponentId part = world.registry().idOf(name);
            const void* from = part != kInvalidComponent ? world.get(part, owner) : nullptr;
            if (!from) continue;
            void* to = world.add(part, t.entity);
            from = world.get(part, owner);  // (adding may have moved it)
            std::memcpy(to, from, world.registry().get(part).size);
        }
    }
    Terrain* terrain = world.add(c.terrain, t.entity);
    *terrain = g.look;
    terrain->data = t.wanted;
    std::memset(terrain->generator, 0, sizeof(terrain->generator));  // (an ordinary terrain, for whoever looks at it)
    terrain->generatorAsset = 0;
    if (t.shown) forgetGeneratedTerrain(t.shown);
    t.shown = t.wanted;
    t.wanted = 0;
    t.job.reset();
}

void TerrainWorldSystem::update(World& world, float dt) {
    const Components& c = resolvedComponents<Components>(world.registry());
    if (!c.ground || !c.transform || !c.terrain) return;
    std::vector<EntityId> owners;
    world.forEachWith(c.ground.id, [&](EntityId e, const void*) { owners.push_back(e); });
    if (owners.empty() && grounds_.empty()) return;
    ME_PROFILE_SCOPE("Terrain: generated world");
    std::sort(owners.begin(), owners.end());
    std::erase_if(jobs_, [](const auto& job) { return job->result.load(std::memory_order_acquire) != Made::No; });
    // some workers stay free for whatever else is to be loaded
    int slots = std::max(1, static_cast<int>(JobSystem::instance().workers()) / 2) - static_cast<int>(jobs_.size());
    probeClock_ += dt;
    const bool probe = probeClock_ >= kProbeInterval;
    if (probe) probeClock_ = 0.0;

    std::vector<Vec3> players;
    host_.hostPlayers(players);
    const bool server = host_.hostIsServer();
    for (auto& [owner, g] : grounds_) g.seen = false;
    for (const EntityId owner : owners) {
        const Transform* transform = world.get(c.transform, owner);
        if (!transform) continue;
        TerrainWorld settings = *world.get(c.ground, owner);
        const Terrain* component = world.get(c.terrain, owner);
        const Vec3 origin = transform->position;
        if (!component || !(settings.size >= 1.0f) || !std::isfinite(settings.size) || !finite(origin)) continue;
        const Terrain look = *component;  // (making and removing terrains moves components)
        settings.resolution = TerrainData::validResolution(settings.resolution);
        Ground& g = grounds_[owner];
        g.seen = true;
        const bool changed = !sameRecipe(g.settings, settings, g.look, look, g.origin, origin);
        // terrains of another size or place do not fit between the new ones
        if (g.settings.size != settings.size || g.origin.x != origin.x || g.origin.y != origin.y || g.origin.z != origin.z) clear(world, g);
        const bool relook = !sameLook(g.look, look);
        g.settings = settings;
        g.look = look;
        g.origin = origin;
        if (relook)
            for (auto& [key, t] : g.tiles)
                if (Terrain* terrain = t.entity != kInvalidEntity ? world.get(c.terrain, t.entity) : nullptr) {
                    const uint64_t data = terrain->data;
                    *terrain = g.look;
                    terrain->data = data;
                    std::memset(terrain->generator, 0, sizeof(terrain->generator));
                    terrain->generatorAsset = 0;
                }
        if (changed || probe || !g.probe) {
            std::string error;
            const uint64_t id = generatedTerrain(recipe(g, 0, 0), &error);
            if (id) forgetGeneratedTerrain(id);
            if (!id && changed) logWarn("terrain world: {}", error);
            if (id != g.probe) {  // everything is made anew; what is there stays until its replacement is ready
                g.probe = id;
                ++g.epoch;
                for (auto& [key, t] : g.tiles) {
                    if (t.wanted) forgetGeneratedTerrain(t.wanted);
                    t.wanted = 0;
                    if (t.job) t.job->unwanted.store(true, std::memory_order_relaxed);
                    t.job.reset();
                    t.failed = false;
                }
            }
        }
        std::vector<Point> points;
        const float reach = std::max(0.0f, server ? settings.serverDistance : settings.clientDistance);
        for (const Vec3 p : players) points.push_back({p, server ? reach : std::min(reach, settings.size * 0.5f), true});
        if (server && c.anchor)
            world.forEachWith(c.anchor.id, [&](EntityId e, const void* data) {
                const float radius = static_cast<const TerrainAnchor*>(data)->radius;
                if (const Transform* t = world.get(c.transform, e)) points.push_back({t->position, radius > 0.0f ? radius : reach, false});
            });
        if (!server && c.camera)
            world.forEachWith(c.camera.id, [&](EntityId e, const void*) {
                if (Transform t; host_.hostTransform(e, t)) points.push_back({t.position, reach, false});
            });
        std::erase_if(points, [](const Point& p) { return !finite(p.position); });
        if (g.probe) updateGround(world, owner, g, points, slots);
    }
    for (auto it = grounds_.begin(); it != grounds_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        clear(world, it->second);
        it = grounds_.erase(it);
    }
}

void TerrainWorldSystem::updateGround(World& world, EntityId owner, Ground& g, const std::vector<Point>& points, int& slots) {
    const float size = g.settings.size;
    // terrains beyond the extent do not exist (whole ones: the world ends at a terrain's edge)
    const bool bounded = g.settings.extent > 0.0f;
    const auto last = static_cast<int32_t>(std::clamp(std::ceil(g.settings.extent / size), 1.0f, 1e9f));
    const auto inside = [&](int32_t x, int32_t z) { return !bounded || (x >= -last && x < last && z >= -last && z < last); };
    const auto distanceTo = [&](int32_t x, int32_t z, Vec3 p) {
        const float x0 = g.origin.x + static_cast<float>(x) * size, z0 = g.origin.z + static_cast<float>(z) * size;
        const float dx = std::max({x0 - p.x, 0.0f, p.x - (x0 + size)}), dz = std::max({z0 - p.z, 0.0f, p.z - (z0 + size)});
        return std::sqrt(dx * dx + dz * dz);
    };
    for (auto& [key, t] : g.tiles) t.distance = INFINITY;
    for (const Point& p : points) {
        const auto cell = [&](float v, float o) { return static_cast<int32_t>(std::clamp(std::floor((v - o) / size), -1e9f, 1e9f)); };
        const int32_t x0 = cell(p.position.x - p.reach, g.origin.x), x1 = cell(p.position.x + p.reach, g.origin.x);
        const int32_t z0 = cell(p.position.z - p.reach, g.origin.z), z1 = cell(p.position.z + p.reach, g.origin.z);
        for (int32_t z = z0; z <= z1; ++z)
            for (int32_t x = x0; x <= x1; ++x) {
                if (!inside(x, z)) continue;
                const float d = distanceTo(x, z, p.position);
                if (d > p.reach) continue;
                Tile& t = g.tiles[tileKey(x, z)];
                t.x = x;
                t.z = z;
                t.distance = std::min(t.distance, d);
            }
    }
    // left behind: those a little further than wanted stay, so that walking to and fro does not make and drop them
    for (auto it = g.tiles.begin(); it != g.tiles.end();) {
        Tile& t = it->second;
        if (t.distance == INFINITY) {
            const bool keep = t.entity != kInvalidEntity && inside(t.x, t.z) && std::any_of(points.begin(), points.end(), [&](const Point& p) {
                return distanceTo(t.x, t.z, p.position) <= p.reach + size * 0.5f;
            });
            if (!keep) {
                dropTile(world, t);
                it = g.tiles.erase(it);
                continue;
            }
        }
        ++it;
    }
    // what is made is shown, what is missing is asked for
    std::vector<Tile*> missing;
    for (auto& [key, t] : g.tiles) {
        if (t.failed || (!t.wanted && t.epoch == g.epoch)) continue;
        if (!t.wanted) {
            t.epoch = g.epoch;
            const uint64_t id = generatedTerrain(recipe(g, t.x, t.z));
            if (id == t.shown || id == 0) {
                if (id) forgetGeneratedTerrain(id);
                continue;
            }
            t.wanted = id;
        }
        if (t.job) {
            const Made made = t.job->result.load(std::memory_order_acquire);
            if (made == Made::Yes) show(world, owner, g, t);
            else if (made == Made::Failed) {
                t.failed = true;
                t.job.reset();
            }
        }
        if (t.wanted && !t.failed && t.distance != INFINITY) missing.push_back(&t);
    }
    std::sort(missing.begin(), missing.end(), [](const Tile* a, const Tile* b) { return a->distance != b->distance ? a->distance < b->distance : tileKey(a->x, a->z) < tileKey(b->x, b->z); });
    for (Tile* t : missing) {
        const bool floor = !t->shown && std::any_of(points.begin(), points.end(), [&](const Point& p) { return p.player && distanceTo(t->x, t->z, p.position) <= kUnderPlayer; });
        if (floor) {
            ME_PROFILE_SCOPE("Terrain: wait for the ground under a player");
            ++waited_;
            std::string error;
            if (makeGeneratedTerrain(t->wanted, &error)) {
                show(world, owner, g, *t);
            } else {
                logWarn("terrain world: {}", error);
                t->failed = true;
            }
            continue;
        }
        if (t->job || slots <= 0) continue;
        --slots;
        auto job = std::make_shared<Job>();
        t->job = job;
        jobs_.push_back(job);
        JobSystem::instance().run(
            [job, id = t->wanted] {
                std::string error;
                if (job->unwanted.load(std::memory_order_relaxed)) {  // left behind before its turn came
                    job->result.store(Made::Failed, std::memory_order_release);
                    return;
                }
                const bool made = makeGeneratedTerrain(id, &error);
                if (!made && !job->unwanted.load(std::memory_order_relaxed)) logWarn("terrain world: {}", error);
                job->result.store(made ? Made::Yes : Made::Failed, std::memory_order_release);
            },
            JobSystem::Priority::Background);
    }
}

TerrainWorldSystem::Stats TerrainWorldSystem::stats() const {
    Stats s;
    s.waited = waited_;
    for (const auto& [owner, g] : grounds_)
        for (const auto& [key, t] : g.tiles) {
            if (t.shown) ++s.terrains;
            if (t.failed) ++s.failed;
            else if (t.job) ++s.making;
            else if (t.wanted) ++s.waiting;
        }
    return s;
}

void TerrainWorldSystem::describe(nlohmann::json& out) const {
    if (grounds_.empty()) return;
    const Stats s = stats();
    out["terrain"] = {{"title", "Generated terrain"},
                      {"values", nlohmann::json::array({{"terrains", s.terrains}, {"being made", s.making}, {"waiting", s.waiting}, {"waits for the ground under a player", s.waited}})}};
}

}  // namespace me
