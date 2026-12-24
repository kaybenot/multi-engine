// CPU tests of terrains: data and files, height and normal queries, ray casts, the quadtree,
// change tracking, the material's rules and painting, volumes (embankments stay under their
// slope, roads are flat across), brushes, the collision file, the generated layer under the
// sculpting (generating again keeps the delta, paint and volumes; version 1 files), erosion
// (deterministic; thermal erosion of a part with margin matches the whole), heightmap files
// (RAW and PNG round trips, flips, resampling).
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/terrain/TerrainBrushes.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainErosion.h"
#include "me/terrain/TerrainHeightmap.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/terrain/TerrainVolumes.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

namespace {

bool near(float a, float b, float eps) { return std::abs(a - b) <= eps; }

// The steepest slope (degrees) between neighboring samples inside a rectangle of meters.
float steepest(const TerrainData& d, float x0, float z0, float x1, float z1) {
    const float cell = d.cellSize();
    float worst = 0.0f;
    for (float z = z0; z < z1; z += cell)
        for (float x = x0; x < x1; x += cell) {
            const float h = d.height(x, z), hx = d.height(x + cell, z), hz = d.height(x, z + cell);
            worst = std::max(worst, std::atan(std::max(std::abs(hx - h), std::abs(hz - h)) / cell) * 57.2958f);
        }
    return worst;
}

// Coarser copies: the same heights where they have samples, averaged paint, nothing but the final data.
void testLods(const std::filesystem::path& dir) {
    TerrainData d;
    d.create(1025, 1024.0f);
    for (uint32_t z = 0; z < 1025; ++z)
        for (uint32_t x = 0; x < 1025; ++x) d.baseHeights()[z * 1025 + x] = 40.0f * std::sin(static_cast<float>(x) * 0.013f) + 9.0f * std::cos(static_cast<float>(z) * 0.07f);
    for (size_t i = 0; i < d.basePaint()[1].size(); i += 4) d.basePaint()[1][i] = 200;  // layer 4 everywhere
    d.copyBaseToFinal({0, 0, 1025, 1025});
    d.finalPaint() = d.basePaint();
    d.finalChangedAll();
    CHECK(TerrainData::lodCount(1025) == 4 && TerrainData::lodCount(TerrainData::kMinResolution) == 1);
    const std::filesystem::path file = dir / "lods.terrain";
    CHECK(d.save(file));
    TerrainData whole;
    CHECK(whole.load(file, nullptr, true) && whole.paintPlanes() == 2 && whole.paint(true, 0) == nullptr);
    TerrainData::FileInfo info;
    CHECK(TerrainData::readInfo(file, info) && info.resolution == 1025 && info.size == 1024.0f && info.minHeight <= d.minHeight() + 0.01f && info.maxHeight >= d.maxHeight() - 0.01f);
    for (uint32_t level = 1; level < 4; ++level) {
        const std::filesystem::path to = dir / ("lods." + std::to_string(level) + ".tlod");
        CHECK(d.lod(level).saveFinal(to, d.fileMinHeight(), d.fileMaxHeight()));
        TerrainData c;
        CHECK(c.load(to, nullptr, true) && c.runtimeOnly() && c.resolution() == (1024u >> level) + 1 && c.size() == 1024.0f && c.paintPlanes() == 2);
        bool same = true;
        for (int z = 0; z < static_cast<int>(c.resolution()); ++z)
            for (int x = 0; x < static_cast<int>(c.resolution()); ++x) same &= c.heightAt(x, z) == whole.heightAt(x << level, z << level);
        CHECK(same);  // bit for bit: no cracks between copies
        CHECK(c.paintAt(true, 4, 3, 3) == 200);
    }
    // the largest paint the editor offers can be read again
    TerrainData big;
    big.create(129, 128.0f, 0.0f);
    big.resample(129, 8192);
    CHECK(big.save(dir / "big.terrain"));
    TerrainData again;
    CHECK(again.load(dir / "big.terrain") && again.paintResolution() == 8192);
}

// A world of terrains side by side: listed without loading them, sampled and hit by rays from any distance.
// Roads and rivers follow a Spline; old scenes have the points in the volume. The ground is the same to the last bit.
void testRoadsOnSplines() {
    std::printf("roads and rivers on splines\n");
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerTerrainComponents(registry);
    registry.finalize();
    World world(registry);
    const auto ground = [](const PlacedVolume& volume) {
        TerrainData data;
        data.create(257, 256.0f, 12.0f);
        composeTerrain(data, {0, 0, 0}, {volume}, {0, 0, 257, 257});
        return std::vector<float>(data.heights().begin(), data.heights().end());
    };
    const auto most = [](const std::vector<float>& a, const std::vector<float>& b) {
        float d = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) d = std::max(d, std::abs(a[i] - b[i]));
        return d;
    };
    const std::vector<Vec3> way{{-100, 5, 3}, {-37, 9, -20}, {-30, 8, 31}, {41, 14, 12}, {90, 11, -60}};
    for (const TerrainShape shape : {TerrainShape::Road, TerrainShape::River}) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = {128.3f, 2.1f, 127.6f};
        TerrainVolume* v = world.add<TerrainVolume>(e);
        *v = defaultVolume(shape);
        v->pointCount = static_cast<uint32_t>(way.size());
        std::copy(way.begin(), way.end(), v->points);
        PlacedVolume old;
        CHECK(placeVolume(world, e, old) && old.path.points.empty() && volumeSplineEntity(world, e) == kInvalidEntity);
        const std::vector<float> before = ground(old);
        CHECK(most(before, std::vector<float>(before.size(), 12.0f)) > 3.0f);

        // the same points in a Spline of the same entity
        Spline* s = world.add<Spline>(e);
        s->kind = static_cast<uint32_t>(SplineKind::UniformCatmullRom);
        s->count = static_cast<uint32_t>(way.size());
        for (size_t i = 0; i < way.size(); ++i) s->points[i] = {way[i], 0.0f};
        v = world.get<TerrainVolume>(e);
        v->pointCount = 0;
        PlacedVolume now;
        CHECK(placeVolume(world, e, now) && volumeSplineEntity(world, e) == e);
        CHECK(ground(now) == before);
        // that entity somewhere else, turned: the curve of another one
        const EntityId rails = world.create();
        const Transform place = *world.get<Transform>(e);  // (adding moves components)
        const Spline curve = *world.get<Spline>(e);
        *world.add<Transform>(rails) = place;
        *world.add<Spline>(rails) = curve;
        world.get<Spline>(e)->count = 0;
        world.get<TerrainVolume>(e)->spline = rails;
        world.get<Transform>(e)->position = {10, 0, 10};
        CHECK(placeVolume(world, e, now) && volumeSplineEntity(world, e) == rails);
        std::printf("  %s: as another entity's curve at most %.3f m apart\n", terrainShapeName(shape), most(ground(now), before));
        CHECK(most(ground(now), before) < 0.3f);  // (its edge noise and reach are its own)
        // every kind makes a road, a closed one too: the ground under the curve is at its height
        for (uint32_t kind = 0; kind < kSplineKinds; ++kind)
            for (const uint32_t closed : {0u, 1u}) {
                world.get<Spline>(rails)->kind = kind;
                world.get<Spline>(rails)->closed = closed;
                world.get<Spline>(rails)->handles[1] = {{-20, 0, 40}, {20, 0, -40}, static_cast<uint32_t>(SplineHandleMode::Aligned)};
                CHECK(placeVolume(world, e, now));
                if (shape != TerrainShape::Road) continue;
                TerrainData data;
                data.create(257, 256.0f, 0.0f);
                composeTerrain(data, {0, 0, 0}, {now}, {0, 0, 257, 257});
                const VolumeBounds bounds = volumeBounds(now, 0.0f, 20.0f);
                float off = 0.0f;
                for (const Vec3 p : volumeSpline(now, 3.0f)) {
                    CHECK(p.x > bounds.minX && p.x < bounds.maxX && p.z > bounds.minZ && p.z < bounds.maxZ);
                    off = std::max(off, std::abs(data.height(p.x, p.z) - p.y));
                }
                std::printf("  kind %u%s: at most %.2f m off\n", kind, closed ? " closed" : "", off);
                CHECK(off < (closed ? 3.0f : 0.1f));  // (the closed ones cross themselves: the ground is between the two)
            }
    }
}

void testTiles(const std::filesystem::path& dir) {
    const std::filesystem::path root = dir / "project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    TerrainStore& store = TerrainStore::instance();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerTerrainComponents(reg);
    reg.finalize();
    World world(reg);
    constexpr int kSide = 8;
    constexpr float kSize = 256.0f;
    auto ground = [](float x, float z) { return 20.0f * std::sin(x * 0.01f) + 10.0f * std::cos(z * 0.02f); };
    std::vector<uint64_t> ids;
    std::vector<EntityId> entities;
    for (int tz = 0; tz < kSide; ++tz)
        for (int tx = 0; tx < kSide; ++tx) {
            const Vec3 at{static_cast<float>(tx - 4) * kSize, 0, static_cast<float>(tz - 4) * kSize};
            TerrainData d;
            d.create(257, kSize);
            for (uint32_t z = 0; z < 257; ++z)
                for (uint32_t x = 0; x < 257; ++x) d.baseHeights()[z * 257 + x] = ground(at.x + static_cast<float>(x), at.z + static_cast<float>(z));
            d.copyBaseToFinal({0, 0, 257, 257});
            d.finalChangedAll();
            const std::filesystem::path file = root / "Assets" / ("t" + std::to_string(tz * kSide + tx) + ".terrain");
            CHECK(d.save(file, &error));
            ids.push_back(assets.ensure(file));
            const EntityId e = world.create();
            entities.push_back(e);
            world.add<Transform>(e)->position = at;
            world.add<Terrain>(e)->data = ids.back();
        }
    CHECK(terrainTiles(world).size() == kSide * kSide);
    CHECK(AssetManager::instance().typeStats<TerrainData>().assets == 0);  // nothing was loaded for it
    TerrainTile tile;
    CHECK(terrainTileAt(world, 10.0f, -300.0f, tile) && tile.entity == entities[2 * kSide + 4] && tile.info.resolution == 257 && tile.info.lods == 1);
    CHECK(!terrainTileAt(world, 5000.0f, 0.0f, tile));
    // files made from the terrain: missing, then there, then old again
    TerrainStore::DerivedFiles files;
    CHECK(TerrainStore::derivedFiles(assets, ids[0], files) && files.lods.size() == 1);
    CHECK(TerrainStore::updateDerivedFiles(files, &error) && !TerrainStore::updateDerivedFiles(files, &error) && error.empty());
    CHECK(std::filesystem::exists(files.collision) && std::filesystem::exists(files.lods[0]));
    std::filesystem::last_write_time(files.terrain, std::filesystem::last_write_time(files.lods[0]) + std::chrono::seconds(5));
    CHECK(TerrainStore::updateDerivedFiles(files, &error));
    const std::shared_ptr<const TerrainData> copy = store.lod(ids[0], 1, true);
    CHECK(copy && copy->resolution() == 129);

    TerrainSample s = sampleTerrain(world, {33.0f, 0, 77.0f}, false);
    CHECK(s.found && near(s.height, ground(33, 77), 0.02f));
    CHECK(AssetManager::instance().typeStats<TerrainData>().assets < 8);  // the one under it (and its neighbors)
    // an entity that moves, goes and comes: the answer follows at once
    world.get<Transform>(s.entity)->position.y = 50.0f;
    CHECK(near(sampleTerrain(world, {33.0f, 0, 77.0f}, false).height, ground(33, 77) + 50.0f, 0.02f));
    world.get<Transform>(s.entity)->position.x += 4000.0f;
    CHECK(!sampleTerrain(world, {33.0f, 0, 77.0f}, false).found && sampleTerrain(world, {4033.0f, 0, 77.0f}, false).found);
    world.get<Transform>(s.entity)->position = {0, 0, 0};
    CHECK(sampleTerrain(world, {33.0f, 0, 77.0f}, false).found);
    world.destroy(s.entity);
    CHECK(!sampleTerrain(world, {33.0f, 0, 77.0f}, false).found);
    // a ray across the world
    float distance = 0;
    uint32_t entity = 0;
    CHECK(raycastTerrain(world, {-1000.0f, 100.0f, -1000.0f}, {1.0f, -0.06f, 0.8f}, 5000.0f, distance, entity));
    const Vec3 dir3 = normalize(Vec3{1.0f, -0.06f, 0.8f});
    const Vec3 hit = Vec3{-1000.0f, 100.0f, -1000.0f} + dir3 * distance;
    CHECK(near(hit.y, ground(hit.x, hit.z), 0.1f));
    CHECK(!raycastTerrain(world, {-1000.0f, 100.0f, -1000.0f}, {1.0f, 0.0f, 0.8f}, 5000.0f, distance, entity));

    // editing holds on to what is changed, and lets go of the rest
    store.setEditing(true);
    const std::shared_ptr<TerrainData> edited = store.data(ids[5]);
    CHECK(edited && !edited->runtimeOnly());
    store.data(ids[6]);
    edited->baseHeights()[0] += 1.0f;
    edited->setDirty(true);
    store.releaseUnused(0.0);
    CHECK(store.unsavedData() == std::vector<uint64_t>{ids[5]} && store.data(ids[5]) == edited);
    CHECK(store.save(ids[5], &error) && store.unsavedData().empty());
    CHECK(TerrainStore::derivedFiles(assets, ids[5], files) && !TerrainStore::updateDerivedFiles(files, &error));  // saving made them
    // what is let go of is dropped down to the budget, without waiting for another terrain to load
    TerrainSettings settings = store.settings();
    settings.memoryMegabytes = 10;
    store.configure(settings);
    for (const uint64_t id : ids) store.data(id);
    CHECK(AssetManager::instance().typeStats<TerrainData>().bytes > 40u << 20);
    AssetManager::instance().pollChanges();  // frames pass
    AssetManager::instance().pollChanges();
    store.releaseUnused(0.0);
    CHECK(AssetManager::instance().typeStats<TerrainData>().bytes <= 10u << 20);
    // a camera that flies past more than there is memory for: the limit counts, not only the time
    const auto dataBytes = [] { return AssetManager::instance().typeStats<TerrainData>().bytes; };
    for (const uint64_t id : ids) store.data(id);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const std::shared_ptr<TerrainData> onScreen = store.data(ids[7]);
    AssetManager::instance().pollChanges();
    AssetManager::instance().pollChanges();
    store.releaseUnused(20.0);
    CHECK(dataBytes() <= 10u << 20 && store.loaded(ids[7]) == onScreen);
    // drawing the ground's height loads nothing
    store.clear();
    AssetManager::instance().waitIdle();
    float height = 0.0f;
    CHECK(!terrainHeightInMemory(world, 300.0f, 10.0f, height) && dataBytes() == 0);
    CHECK(store.data(ids[2 * kSide + 5]) != nullptr);
    const TerrainSample at = sampleTerrain(world, {300.0f, 0, 10.0f}, false);
    CHECK(at.found && terrainHeightInMemory(world, 300.0f, 10.0f, height) && height == at.height);
    // the size of a terrain is changed in place in the editor: found where it reaches now
    CHECK(!terrainTileAt(world, 1200.0f, 1200.0f, tile));
    store.data(ids.back())->setSize(512.0f);
    CHECK(terrainTileAt(world, 1200.0f, 1200.0f, tile) && tile.entity == entities.back() && tile.info.size == 512.0f);
    store.configure({});
    store.clear();
    store.setEditing(false);

    // a game: asked for ahead of time, and what nobody asks for anymore goes when others come
    // (the workers are kept busy while it is asked: on a loaded machine they could have read the files already)
    JobSystem& jobs = JobSystem::instance();
    std::atomic<bool> busy{true};
    std::vector<JobSystem::Handle> held;
    for (unsigned i = 0; i < jobs.workers(); ++i)
        held.push_back(jobs.run([&busy] { while (busy) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }, JobSystem::Priority::Background));
    CHECK(!loadTerrains(world, {10.0f, 0, 10.0f}, 100.0f));
    busy = false;
    for (const JobSystem::Handle& job : held) jobs.wait(job);
    AssetManager::instance().waitIdle();
    CHECK(loadTerrains(world, {10.0f, 0, 10.0f}, 100.0f) && dataBytes() > 0);
    settings.memoryMegabytes = 5;
    store.configure(settings);
    size_t most = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < 200; ++i) {
            sampleTerrain(world, {-500.0f + static_cast<float>(i) * 6.0f, 0, -500.0f + static_cast<float>((i * 7) % 200) * 6.0f}, false);
            AssetManager::instance().pollChanges();
            most = std::max(most, dataBytes());
        }
    AssetManager::instance().waitIdle();
    CHECK(most > 0 && most < 10u << 20);  // (the limit, and what is in use and on its way)
    store.configure({});
    AssetManager::instance().waitIdle();
    TerrainStore::unregisterLoaders();
    setActiveAssets(nullptr);
}

}  // namespace

void testGeneratedTerrains(const std::filesystem::path& dir);  // GeneratedTerrainTests.cpp

int main() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_terrain_tests";
    std::filesystem::create_directories(dir);

    std::printf("data\n");
    {
        TerrainData d;
        d.create(250, 256.0f, 5.0f);  // rounded up to 257
        CHECK(d.resolution() == 257);
        CHECK(near(d.cellSize(), 1.0f, 1e-6f));
        CHECK(d.leafCount() == 8);
        CHECK(d.treeLevels() == 4);
        CHECK(near(d.height(10.3f, 99.9f), 5.0f, 1e-5f));
        CHECK(near(d.minHeight(), 5.0f, 1e-5f) && near(d.maxHeight(), 5.0f, 1e-5f));
        // a slope along x: heights, normals, ray casts
        for (uint32_t z = 0; z < d.resolution(); ++z)
            for (uint32_t x = 0; x < d.resolution(); ++x) d.baseHeights()[z * d.resolution() + x] = static_cast<float>(x) * 0.5f;
        d.copyBaseToFinal({0, 0, 257, 257});
        d.finalChangedAll();
        CHECK(near(d.height(10.5f, 3.0f), 5.25f, 1e-4f));
        const Vec3 n = d.normal(100.0f, 100.0f);
        CHECK(near(n.x, -0.5f / std::sqrt(1.25f), 1e-3f) && near(n.z, 0.0f, 1e-3f));
        CHECK(near(d.maxHeight(), 128.0f, 1e-3f));
        float t = 0.0f;
        CHECK(d.raycast({50.0f, 200.0f, 50.0f}, {0.0f, -1.0f, 0.0f}, 1000.0f, t));
        CHECK(near(t, 200.0f - 25.0f, 1e-2f));
        CHECK(!d.raycast({50.0f, 200.0f, 50.0f}, {0.0f, 1.0f, 0.0f}, 1000.0f, t));
        // the derived map: normal x of a slope down to -x
        CHECK(d.derived()[(100 * 257 + 100) * 4 + 0] < 128);
        // holes: no ray hit
        for (int z = 40; z < 60; ++z)
            for (int x = 40; x < 60; ++x) d.holes()[static_cast<size_t>(z) * 257 + static_cast<size_t>(x)] = 1;
        d.finalChanged({40, 40, 60, 60}, {});
        CHECK(!d.raycast({50.0f, 200.0f, 50.0f}, {0.0f, -1.0f, 0.0f}, 1000.0f, t) || t > 200.0f);
        CHECK(d.hole(50.0f, 50.0f));
        // change tracking
        const uint64_t v = d.version();
        d.finalChanged({10, 10, 20, 20}, {});
        d.finalChanged({100, 100, 110, 105}, {5, 5, 6, 6});
        TerrainRect hr, pr;
        CHECK(d.changesSince(v, hr, pr));
        CHECK(hr.x0 <= 10 && hr.x1 >= 110 && hr.z1 >= 105 && !pr.empty());
        CHECK(!d.changesSince(0, hr, pr));
        // files
        const std::filesystem::path file = dir / "test.terrain";
        CHECK(d.save(file));
        TerrainData e;
        CHECK(e.load(file));
        CHECK(e.resolution() == 257 && near(e.size(), 256.0f, 1e-4f));
        CHECK(near(e.height(10.5f, 3.0f), 5.25f, 0.02f));
        CHECK(e.hole(50.0f, 50.0f));
        TerrainData r;
        CHECK(r.load(file, nullptr, true));
        CHECK(r.runtimeOnly() && r.baseHeights().empty() && near(r.height(200.0f, 7.0f), 100.0f, 0.02f));
        // collision file
        CHECK(e.writeCollision(dir / "test.hcol"));
        HeightFieldCollision hf;
        CHECK(readHeightFieldCollision(dir / "test.hcol", hf));
        CHECK(hf.samples == 257 && near(hf.cellSize, 1.0f, 1e-6f) && hf.heights[50 * 257 + 50] == kHeightFieldHole);
        // resampling keeps the shape
        e.resample(513);
        CHECK(e.resolution() == 513 && near(e.height(100.0f, 30.0f), 50.0f, 0.05f));
    }

    std::printf("material\n");
    {
        const TerrainMaterial m = TerrainMaterial::defaultMaterial();
        CHECK(m.layers.size() == 4);
        float w[TerrainMaterial::kMaxLayers];
        // flat, low: grass (or dirt patches) - never rock or snow
        m.ruleWeights(5.0f, {0, 1, 0}, 0.0f, 10.0f, 10.0f, w);
        CHECK(w[2] < 0.01f && w[3] < 0.01f);
        float sum = 0.0f;
        for (float x : w) sum += x;
        CHECK(near(sum, 1.0f, 1e-4f));
        // a cliff: rock
        const Vec3 cliff = normalize(Vec3{1.0f, 0.4f, 0.0f});
        m.ruleWeights(20.0f, cliff, 0.0f, 10.0f, 10.0f, w);
        CHECK(w[2] > 0.9f);
        // high and flat: snow
        m.ruleWeights(400.0f, {0, 1, 0}, 0.0f, 10.0f, 10.0f, w);
        CHECK(w[3] > 0.9f);
        // painting wins where painted
        float painted[TerrainMaterial::kMaxLayers] = {};
        painted[1] = 1.0f;
        m.layerWeights(400.0f, {0, 1, 0}, 0.0f, 10.0f, 10.0f, painted, w);
        CHECK(near(w[1], 1.0f, 1e-4f) && w[3] < 1e-4f);
        // JSON round trip
        TerrainMaterial copy;
        CHECK(copy.fromJson(m.toJson()));
        CHECK(copy.layers.size() == 4 && copy.layers[3].name == "Snow" && near(copy.layers[3].rule.heightMin, 140.0f, 1e-4f));
        // noise is in 0..1 and not constant
        float lo = 1.0f, hi = 0.0f;
        for (int i = 0; i < 200; ++i) {
            const float n = terrainNoise(static_cast<float>(i) * 0.37f, static_cast<float>(i) * -0.21f, 3u);
            lo = std::min(lo, n);
            hi = std::max(hi, n);
        }
        CHECK(lo >= 0.0f && hi <= 1.0f && hi - lo > 0.3f);
    }

    std::printf("volumes\n");
    {
        TerrainData d;
        d.create(257, 256.0f, 0.0f);
        // a plateau 20 m up, embankments at 30 degrees: never steeper than that (plus the soft toe)
        PlacedVolume plateau{defaultVolume(TerrainShape::Plateau), {128.0f, 20.0f, 128.0f}, 0.0f, 1};
        plateau.volume.size = {40.0f, 0.0f, 40.0f};
        plateau.volume.slope = 30.0f;
        plateau.volume.falloff = 2.0f;
        std::vector<PlacedVolume> volumes{plateau};
        composeTerrain(d, {0, 0, 0}, volumes, {0, 0, 257, 257});
        CHECK(near(d.height(128.0f, 128.0f), 20.0f, 0.05f));
        CHECK(near(d.height(110.0f, 145.0f), 20.0f, 0.05f));  // inside the 40 m square
        CHECK(d.height(20.0f, 20.0f) < 0.5f);                  // far away: untouched
        const float worst = steepest(d, 60.0f, 60.0f, 196.0f, 196.0f);
        std::printf("  plateau: steepest %.1f degrees (limit 30)\n", worst);
        CHECK(worst < 32.0f);
        CHECK(d.baseHeights()[128 * 257 + 128] == 0.0f);  // the base stays as sculpted
        // removing it: the base again
        composeTerrain(d, {0, 0, 0}, {}, {0, 0, 257, 257});
        CHECK(near(d.height(128.0f, 128.0f), 0.0f, 1e-4f));

        // a road over a hill: flat across its width
        TerrainData h;
        h.create(257, 256.0f, 0.0f);
        PlacedVolume hill{defaultVolume(TerrainShape::Hill), {128.0f, 0.0f, 128.0f}, 0.0f, 1};
        hill.volume.size = {200.0f, 30.0f, 200.0f};
        hill.volume.noise = 0.0f;
        PlacedVolume road{defaultVolume(TerrainShape::Road), {128.0f, 0.0f, 128.0f}, 0.0f, 2};
        road.volume.width = 8.0f;
        road.volume.pointCount = 2;
        road.volume.points[0] = {-100.0f, 5.0f, 0.0f};
        road.volume.points[1] = {100.0f, 25.0f, 0.0f};
        road.volume.paintLayer = 1;
        std::vector<PlacedVolume> both{hill, road};
        sortVolumes(both);
        composeTerrain(h, {0, 0, 0}, both, {0, 0, 257, 257});
        const float a = h.height(128.0f, 126.0f), b = h.height(128.0f, 130.0f);
        CHECK(near(a, b, 0.1f));         // flat across
        CHECK(near(a, 15.0f, 0.5f));     // halfway between 5 and 25
        float w[TerrainData::kMaxLayers];
        h.paintWeights(128.0f, 128.0f, w);
        CHECK(w[1] > 0.9f);              // the road layer painted
        h.paintWeights(128.0f, 60.0f, w);
        CHECK(w[1] < 0.05f);
        CHECK(h.height(128.0f, 60.0f) > 5.0f);  // the hill elsewhere

        testRoadsOnSplines();

        // stamping into the base
        TerrainData s;
        s.create(257, 256.0f, 0.0f);
        PlacedVolume crater{defaultVolume(TerrainShape::Crater), {128.0f, 0.0f, 128.0f}, 0.0f, 1};
        crater.volume.noise = 0.0f;
        const TerrainRect r = stampVolume(s, {0, 0, 0}, crater, 1.0f);
        CHECK(!r.empty());
        CHECK(s.baseHeights()[128 * 257 + 128] < -5.0f);
    }

    std::printf("brushes\n");
    {
        TerrainData d;
        d.create(257, 256.0f, 0.0f);
        Brush b;
        b.tool = BrushTool::Raise;
        b.size = 20.0f;
        b.strength = 1.0f;
        const BrushResult r = applyBrush(d, b, 100.0f, 100.0f, 0.1f);
        CHECK(!r.heights.empty());
        CHECK(d.baseHeights()[100 * 257 + 100] > 0.1f);
        CHECK(d.baseHeights()[100 * 257 + 120] == 0.0f);  // outside the brush
        b.tool = BrushTool::Flatten;
        b.targetHeight = 0.0f;
        for (int i = 0; i < 50; ++i) applyBrush(d, b, 100.0f, 100.0f, 0.1f);
        CHECK(std::abs(d.baseHeights()[100 * 257 + 100]) < 0.05f);
        // painting a layer, then restoring the rules
        b.tool = BrushTool::Paint;
        b.layer = 5;
        for (int i = 0; i < 20; ++i) applyBrush(d, b, 50.0f, 50.0f, 0.1f);
        CHECK(d.paintAt(false, 5, 50, 50) > 200);
        b.tool = BrushTool::RestoreAuto;
        for (int i = 0; i < 40; ++i) applyBrush(d, b, 50.0f, 50.0f, 0.1f);
        CHECK(d.paintAt(false, 5, 50, 50) < 20);
        // erosion moves material but does not explode
        TerrainData e;
        e.create(129, 128.0f, 0.0f);
        PlacedVolume mountain{defaultVolume(TerrainShape::Mountain), {64.0f, 0.0f, 64.0f}, 0.0f, 1};
        mountain.volume.size = {100.0f, 40.0f, 100.0f};
        stampVolume(e, {0, 0, 0}, mountain, 1.0f);
        Brush er;
        er.tool = BrushTool::Erosion;
        er.size = 120.0f;
        er.strength = 1.0f;
        for (int i = 0; i < 10; ++i) applyBrush(e, er, 64.0f, 64.0f, 0.1f);
        float top = -1e9f, bottom = 1e9f;
        for (float h : e.baseHeights()) top = std::max(top, h), bottom = std::min(bottom, h);
        CHECK(top < 45.0f && bottom > -5.0f);
    }

    std::printf("erosion\n");
    {
        // a cone 129 x 129, 1 m apart
        std::vector<float> cone(129 * 129);
        for (int z = 0; z < 129; ++z)
            for (int x = 0; x < 129; ++x) cone[static_cast<size_t>(z) * 129 + static_cast<size_t>(x)] = std::max(0.0f, 50.0f - std::hypot(x - 64.0f, z - 64.0f) * 0.9f);
        std::vector<ErosionDrop> drops;
        for (int i = 0; i < 4000; ++i) drops.push_back({4.0f + static_cast<float>((i * 37) % 120), 4.0f + static_cast<float>((i * 91) % 120), 1.0f});
        // hydraulic: the same drops give the same heights bit for bit
        std::vector<float> a = cone, b = cone, flowA(cone.size()), flowB(cone.size());
        HydraulicMaps mapsA, mapsB;
        mapsA.flow = flowA.data();
        mapsB.flow = flowB.data();
        erodeHydraulic({a.data(), 129, 129, 1.0f}, {0, 0, 129, 129}, drops, {}, &mapsA);
        erodeHydraulic({b.data(), 129, 129, 1.0f}, {0, 0, 129, 129}, drops, {}, &mapsB);
        CHECK(a == b && flowA == flowB);
        CHECK(a != cone);
        float flowSum = 0.0f;
        for (float f : flowA) flowSum += f;
        CHECK(flowSum > 1000.0f);
        // thermal: material moves but none is lost; a part with enough margin matches the whole
        std::vector<float> t = cone;
        erodeThermal({t.data(), 129, 129, 1.0f}, {0, 0, 129, 129}, 20.0f, 6);
        double before = 0.0, after = 0.0;
        for (size_t i = 0; i < cone.size(); ++i) before += cone[i], after += t[i];
        CHECK(std::abs(before - after) < 0.5);
        CHECK(t[64 * 129 + 64] < cone[64 * 129 + 64] - 0.5f);  // the peak slid down
        CHECK(t[64 * 129 + 9] > cone[64 * 129 + 9] + 0.1f);    // onto the foot
        // the part [22, 108): after 6 passes its samples 8 or more from its edge equal the whole grid's
        std::vector<float> part(86 * 86);
        for (int z = 0; z < 86; ++z)
            for (int x = 0; x < 86; ++x) part[static_cast<size_t>(z) * 86 + static_cast<size_t>(x)] = cone[static_cast<size_t>(z + 22) * 129 + static_cast<size_t>(x + 22)];
        erodeThermal({part.data(), 86, 86, 1.0f}, {0, 0, 86, 86}, 20.0f, 6);
        bool same = true;
        for (int z = 30; z < 100; ++z)
            for (int x = 30; x < 100; ++x) same &= part[static_cast<size_t>(z - 22) * 86 + static_cast<size_t>(x - 22)] == t[static_cast<size_t>(z) * 129 + static_cast<size_t>(x)];
        CHECK(same);
    }

    std::printf("heightmaps\n");
    {
        // heights with a different value everywhere (no symmetry hides a flip)
        const uint32_t n = 129;
        std::vector<float> heights(size_t{n} * n);
        for (uint32_t z = 0; z < n; ++z)
            for (uint32_t x = 0; x < n; ++x)
                heights[size_t{z} * n + x] = static_cast<float>(x) * 0.7f + static_cast<float>(z) * 0.11f + std::sin(static_cast<float>(x * z) * 0.01f) * 3.0f;
        for (const char* name : {"round.raw", "round.png"}) {
            HeightmapSettings out;
            const Heightmap map = heightsToHeightmap(heights, n, out, true);
            CHECK(map.width == n && map.height == n);
            CHECK(writeHeightmap(dir / name, map));
            Heightmap read;
            CHECK(readHeightmap(dir / name, read));
            CHECK(read.width == n && read.height == n && read.values == map.values);
            // back to heights at the same resolution: within one step of the 16 bits
            const std::vector<float> back = heightmapToHeights(read, n, out);
            float worst = 0.0f;
            for (size_t i = 0; i < heights.size(); ++i) worst = std::max(worst, std::abs(back[i] - heights[i]));
            CHECK(worst <= (out.maxHeight - out.minHeight) / 65535.0f + 1e-4f);
        }
        // flips: written mirrored, read mirrored again = the same heights
        HeightmapSettings flipped;
        flipped.flipX = flipped.flipZ = true;
        const Heightmap mirrored = heightsToHeightmap(heights, n, flipped, true);
        CHECK(near(heightmapToHeights(mirrored, n, flipped)[5 * n + 7], heights[5 * n + 7], 0.01f));
        HeightmapSettings plain = flipped;
        plain.flipX = plain.flipZ = false;
        CHECK(near(heightmapToHeights(mirrored, n, plain)[5 * n + 7], heights[(n - 1 - 5) * n + (n - 1 - 7)], 0.01f));
        // resampled to another resolution: the same shape
        const std::vector<float> fine = heightmapToHeights(mirrored, 257, flipped);
        CHECK(near(fine[20 * 257 + 64], heights[10 * n + 32], 0.01f));
        // into a terrain's generated layer
        TerrainData d;
        d.create(257, 256.0f);
        d.setGenerated(fine);
        CHECK(near(d.generatedHeights()[20 * 257 + 64], heights[10 * n + 32], 0.01f) && d.largestDelta() == 0.0f);
        // not heightmaps
        Heightmap bad;
        CHECK(!readHeightmap(dir / "missing.png", bad));
        {
            std::ofstream f(dir / "odd.raw", std::ios::binary);
            f << "abc";
        }
        CHECK(!readHeightmap(dir / "odd.raw", bad));
    }

    std::printf("generated + delta\n");
    {
        TerrainData d;
        d.create(129, 128.0f, 0.0f);
        // sculpt a bump, paint a layer, put a plateau over it
        Brush b;
        b.tool = BrushTool::Raise;
        b.size = 20.0f;
        b.strength = 1.0f;
        for (int i = 0; i < 5; ++i) applyBrush(d, b, 40.0f, 40.0f, 0.1f);
        const float bump = d.baseHeights()[40 * 129 + 40];
        CHECK(bump > 0.5f && near(d.deltaAt(40 * 129 + 40), bump, 1e-5f) && d.generatedHeights()[40 * 129 + 40] == 0.0f);
        b.tool = BrushTool::Paint;
        b.layer = 2;
        for (int i = 0; i < 20; ++i) applyBrush(d, b, 90.0f, 90.0f, 0.1f);
        const uint8_t painted = d.paintAt(false, 2, 90, 90);
        CHECK(painted > 200);
        PlacedVolume plateau{defaultVolume(TerrainShape::Plateau), {100.0f, 30.0f, 30.0f}, 0.0f, 1};
        plateau.volume.size = {16.0f, 0.0f, 16.0f};
        const std::vector<PlacedVolume> volumes{plateau};
        // generate again (a slope): the bump stays on top, the paint and the plateau too
        std::vector<float> slope(d.generatedHeights().size());
        for (uint32_t z = 0; z < 129; ++z)
            for (uint32_t x = 0; x < 129; ++x) slope[z * 129 + x] = static_cast<float>(x) * 0.25f;
        d.setGenerated(slope);
        composeTerrain(d, {0, 0, 0}, volumes, {0, 0, 129, 129});
        CHECK(near(d.baseHeights()[40 * 129 + 40], 10.0f + bump, 1e-4f));
        CHECK(near(d.baseHeights()[40 * 129 + 10], 2.5f, 1e-5f));
        CHECK(d.paintAt(false, 2, 90, 90) == painted);
        CHECK(near(d.height(100.0f, 30.0f), 30.0f, 0.05f));
        // files keep the layers apart
        const std::filesystem::path file = dir / "delta.terrain";
        CHECK(d.save(file));
        TerrainData e;
        CHECK(e.load(file));
        CHECK(near(e.generatedHeights()[40 * 129 + 40], 10.0f, 0.01f) && near(e.deltaAt(40 * 129 + 40), bump, 0.01f));
        CHECK(near(e.largestDelta(), d.largestDelta(), 0.01f));
        // bake and clear
        e.bakeDelta();
        CHECK(e.largestDelta() == 0.0f && near(e.generatedHeights()[40 * 129 + 40], 10.0f + bump, 0.02f));
        d.clearDelta();
        CHECK(d.largestDelta() == 0.0f && near(d.baseHeights()[40 * 129 + 40], 10.0f, 1e-5f));

        // a version 1 file (base heights, no layers): loads as generated with no delta
        const std::filesystem::path old = dir / "old.terrain";
        {
            std::FILE* f = std::fopen(old.string().c_str(), "wb");
            CHECK(f != nullptr);
            auto put = [&](const void* p, size_t n) { std::fwrite(p, 1, n, f); };
            const uint8_t version = 1, flags = 0;
            const uint32_t res = 129, paintRes = 128, masks = 0;
            const float size = 128.0f, mn = 0.0f, mx = 100.0f;
            put("METERR", 6);
            put(&version, 1);
            put(&flags, 1);
            put(&res, 4);
            put(&paintRes, 4);
            put(&size, 4);
            put(&mn, 4);
            put(&mx, 4);
            put(&masks, 4);
            put(&masks, 4);
            std::vector<uint16_t> heights(size_t{res} * res);
            for (uint32_t z = 0; z < res; ++z)
                for (uint32_t x = 0; x < res; ++x) heights[z * res + x] = static_cast<uint16_t>(x * 500u);  // 0.763 m per sample
            put(heights.data(), heights.size() * 2);  // base
            put(heights.data(), heights.size() * 2);  // final
            const std::vector<uint8_t> holes((size_t{res} * res + 7) / 8, 0);
            put(holes.data(), holes.size());
            std::fclose(f);
        }
        TerrainData o;
        CHECK(o.load(old));
        CHECK(o.largestDelta() == 0.0f);
        CHECK(near(o.generatedHeights()[5 * 129 + 100], 100.0f * 50000.0f / 65535.0f, 1e-3f));
        CHECK(near(o.height(100.0f, 5.0f), 100.0f * 50000.0f / 65535.0f, 1e-3f));
        TerrainData runtime;
        CHECK(runtime.load(old, nullptr, true) && runtime.generatedHeights().empty());
        // saved again: the current version
        CHECK(o.save(old));
        TerrainData o2;
        CHECK(o2.load(old) && near(o2.height(100.0f, 5.0f), o.height(100.0f, 5.0f), 0.01f));
    }

    std::printf("masks\n");
    {
        TerrainData d;
        d.create(129, 128.0f, 0.0f, 128);
        // "Wet": 1 on the left half, 0 on the right
        TerrainMask wet{"Wet", std::vector<uint8_t>(128 * 128, 0)};
        for (int z = 0; z < 128; ++z)
            for (int x = 0; x < 64; ++x) wet.values[static_cast<size_t>(z) * 128 + static_cast<size_t>(x)] = 255;
        d.setMasks({wet, TerrainMask{"Wrong size", std::vector<uint8_t>(10, 0)}});
        CHECK(d.masks().size() == 1 && d.mask("Wet") && !d.mask("Dry"));
        CHECK(near(d.maskValue("Wet", 20.0f, 20.0f), 1.0f, 1e-4f) && near(d.maskValue("Wet", 100.0f, 20.0f), 0.0f, 1e-4f));
        CHECK(d.maskValue("Dry", 20.0f, 20.0f) < 0.0f);
        // layer 1 (mud) grows only where wet
        TerrainMaterial m;
        m.layers.resize(2);
        m.layers[1].rule.enabled = true;
        m.layers[1].rule.mask = "Wet";
        m.layers[1].rule.maskMin = 0.5f;
        m.layers[1].rule.maskFalloff = 0.05f;
        CHECK(m.usesMasks());
        // the renderer and the game never see it procedurally
        float w[TerrainMaterial::kMaxLayers];
        m.ruleWeights(0.0f, {0, 1, 0}, 0.0f, 20.0f, 20.0f, w);
        CHECK(w[1] == 0.0f && near(w[0], 1.0f, 1e-5f));
        // a hand-painted texel on the dry side stays as painted
        d.basePaint()[0][(static_cast<size_t>(10) * 128 + 100) * 4 + 0] = 255;
        composeTerrain(d, {0, 0, 0}, {}, {0, 0, 129, 129}, &m);
        CHECK(d.paintAt(true, 1, 20, 20) == 255 && d.paintAt(true, 0, 20, 20) == 0);      // baked: mud where wet
        CHECK(d.paintAt(true, 1, 100, 20) == 0 && d.paintAt(true, 0, 100, 20) == 0);      // dry: left to the renderer
        CHECK(d.paintAt(true, 0, 100, 10) == 255);                                        // painted by hand
        CHECK(d.paintAt(false, 1, 20, 20) == 0);                                          // the base paint is untouched
        float painted[TerrainData::kMaxLayers], final[TerrainMaterial::kMaxLayers];
        d.paintWeights(20.5f, 20.5f, painted);
        m.layerWeights(0.0f, {0, 1, 0}, 0.0f, 20.5f, 20.5f, painted, final);
        CHECK(final[1] > 0.99f);  // what Terrain.Sample answers in the game
        // a mask the terrain does not have is ignored: the rule alone (everywhere here)
        m.layers[1].rule.mask = "Missing";
        composeTerrain(d, {0, 0, 0}, {}, {0, 0, 129, 129}, &m);
        CHECK(d.paintAt(true, 1, 100, 20) == 255);
        // no mask rules any more: nothing baked
        m.layers[1].rule.mask.clear();
        composeTerrain(d, {0, 0, 0}, {}, {0, 0, 129, 129}, &m);
        CHECK(d.paintAt(true, 1, 20, 20) == 0);
        // files: the masks next to the terrain, not read by games
        const std::filesystem::path file = dir / "masks.terrain";
        CHECK(d.save(file) && std::filesystem::exists(TerrainData::masksFile(file)));
        TerrainData e;
        CHECK(e.load(file) && e.mask("Wet") && e.mask("Wet")->values == wet.values);
        TerrainData g;
        CHECK(g.load(file, nullptr, true) && g.masks().empty());
        // resampling the paint resamples the masks
        e.resample(129, 256);
        CHECK(e.mask("Wet")->values.size() == 256 * 256 && near(e.maskValue("Wet", 20.0f, 20.0f), 1.0f, 0.01f));
        // without masks the file goes away
        d.setMasks({});
        CHECK(d.save(file) && !std::filesystem::exists(TerrainData::masksFile(file)));
        // JSON keeps the mask rule
        m.layers[1].rule.mask = "Wet";
        TerrainMaterial copy;
        CHECK(copy.fromJson(m.toJson()) && copy.layers[1].rule.mask == "Wet" && near(copy.layers[1].rule.maskMin, 0.5f, 1e-6f));
    }

    std::printf("coarser copies\n");
    testLods(dir);
    std::printf("worlds of terrains\n");
    testTiles(dir);
    testGeneratedTerrains(dir);

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
