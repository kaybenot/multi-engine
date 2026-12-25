// CPU tests of vegetation: sets and painted maps as files, where plants stand (rules, painting, the same plants whatever
// is asked for and in whatever order, neighbors that keep others away), cells made by jobs and dropped again.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainStore.h"
#include "me/testing/Check.h"
#include "me/vegetation/PlantGrids.h"
#include "me/vegetation/Scatter.h"
#include "me/vegetation/VegetationStore.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

namespace {

namespace fs = std::filesystem;

using Place = std::pair<int32_t, int32_t>;

float hills(float x, float z) { return 30.0f * std::sin(x * 0.02f) * std::cos(z * 0.017f) + 0.05f * x; }

void shape(TerrainData& d, float ox, float oz, uint32_t samples = 257, float size = 256.0f) {
    d.create(samples, size);
    for (uint32_t z = 0; z < samples; ++z)
        for (uint32_t x = 0; x < samples; ++x)
            d.baseHeights()[z * samples + x] = hills(ox + static_cast<float>(x) * d.cellSize(), oz + static_cast<float>(z) * d.cellSize());
    d.copyBaseToFinal({0, 0, static_cast<int>(samples), static_cast<int>(samples)});
    d.finalChangedAll();
}

std::vector<PlantInstance> scatter(const ScatterInput& in, uint32_t plant, ScatterRect rect) {
    std::vector<PlantInstance> out;
    scatterPlants(in, plant, rect, out);
    return out;
}

void testFiles(const fs::path& dir) {
    std::printf("files\n");
    VegetationSet set;
    Plant& tree = set.add(PlantKind::Model, "Pine");
    tree.mesh = 0x1234567890ABCDEFull;
    tree.spacing = 7.5f;
    tree.layers = {{"Grass", 0.75f}, {"Dirt", 0.25f}};
    tree.colorA = 0xFF203040u;
    tree.collision = true;
    set.add(PlantKind::Grass, "Meadow").blades = 9;
    std::string error;
    CHECK(set.save(dir / "a.vegetation", &error));
    VegetationSet back;
    CHECK(back.load(dir / "a.vegetation", &error) && back.plants.size() == 2 && back.toJson() == set.toJson());
    CHECK(back.plants[0].id == set.plants[0].id && back.plants[0].mesh == 0x1234567890ABCDEFull && back.plants[0].colorA == 0xFF203040u);
    CHECK(back.plants[1].kind == PlantKind::Grass && back.plants[1].blades == 9 && back.find(set.plants[1].id) == &back.plants[1]);
    CHECK(!back.load(dir / "missing.vegetation", &error) && !error.empty());

    VegetationMap map;
    map.create(64);
    CHECK(map.value(5, 0.5f, 0.5f) == 0.0f && map.plants().empty());
    std::vector<uint8_t>& v = map.paint(5);
    for (int z = 10; z < 20; ++z)
        for (int x = 30; x < 40; ++x) v[static_cast<size_t>(z) * 64 + static_cast<size_t>(x)] = z < 15 ? 0 : 255;
    const uint64_t before = map.version();
    map.changed({30, 10, 40, 20});
    TerrainRect texels;
    CHECK(map.changesSince(before, texels) && texels.x0 == 30 && texels.z1 == 20);
    map.paint(6);  // everything neutral: not written
    CHECK(map.save(dir / "a.vegmap", &error));
    CHECK(fs::file_size(dir / "a.vegmap") < 200);
    VegetationMap loaded;
    CHECK(loaded.load(dir / "a.vegmap", &error) && loaded.resolution() == 64 && loaded.plants() == std::vector<uint32_t>{5} && *loaded.values(5) == v);
    CHECK(loaded.value(5, 35.0f / 64, 12.0f / 64) == -1.0f && loaded.value(5, 35.0f / 64, 18.0f / 64) == 1.0f && loaded.value(5, 0.1f, 0.1f) == 0.0f);
}

void testScatter() {
    std::printf("where plants stand\n");
    TerrainData left, right;
    shape(left, -256.0f, 0.0f);
    shape(right, 0.0f, 0.0f);
    const TerrainMaterial material = TerrainMaterial::defaultMaterial();
    VegetationSet set;
    set.add(PlantKind::Model, "Tree").id = 1475906090;  // (the same places in every run)
    set.add(PlantKind::Model, "Bush").id = 2;
    Plant& tree = set.plants[0];
    Plant& bush = set.plants[1];
    tree.spacing = 5.0f;
    tree.slopeMax = 90.0f;
    tree.radius = 0.0f;
    bush = Plant(bush);
    bush.spacing = 2.0f;
    bush.amount = 0.5f;
    bush.slopeMax = 90.0f;
    ScatterInput in{&right, &material, &set, nullptr, {0, 0, 0}, 7, 1.0f};

    // every square of 5 m has one; on the ground
    const std::vector<PlantInstance> all = scatter(in, 0, {0, 0, 256, 256});
    CHECK(all.size() > 2500 && all.size() < 2800);
    std::map<Place, PlantInstance> byPlace;
    for (const PlantInstance& p : all) {
        CHECK(byPlace.emplace(Place{p.x, p.z}, p).second);
        CHECK(std::abs(p.position.y - right.height(p.position.x, p.position.z)) < 1e-3f);
        CHECK(p.scale >= 0.8f && p.scale <= 1.2f && p.order >= 0.0f && p.order < 1.0f);
    }
    for (size_t i = 1; i < all.size(); ++i) CHECK(all[i - 1].order <= all[i].order);

    // the same ones in pieces
    size_t pieces = 0;
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x)
            for (const PlantInstance& p : scatter(in, 0, {static_cast<float>(x) * 51.2f, static_cast<float>(z) * 51.2f, static_cast<float>(x + 1) * 51.2f, static_cast<float>(z + 1) * 51.2f})) {
                const auto it = byPlace.find({p.x, p.z});
                CHECK(it != byPlace.end() && lengthSq(it->second.position - p.position) == 0.0f && it->second.scale == p.scale && it->second.order == p.order);
                ++pieces;
            }
    CHECK(pieces == all.size());

    // neighbors continue each other: together they have no square twice, and none is missing at the seam
    ScatterInput other = in;
    other.terrain = &left;
    other.origin = {-256.0f, 0, 0};
    std::set<Place> both;
    for (const auto& [place, p] : byPlace) both.insert(place);
    for (const PlantInstance& p : scatter(other, 0, {0, 0, 256, 256})) CHECK(both.insert({p.x, p.z}).second);
    int missing = 0;
    for (int z = 1; z < 50; ++z)
        for (int x = -40; x < 40; ++x) missing += !both.count({x, z});
    CHECK(missing == 0);

    // amount, seed
    const size_t half = scatter(in, 1, {0, 0, 256, 256}).size();
    CHECK(half > 7600 && half < 8800);  // half of 16384
    in.amount = 0.5f;
    CHECK(std::abs(static_cast<int>(scatter(in, 1, {0, 0, 256, 256}).size()) - 4096) < 400);
    in.amount = 1.0f;
    in.seed = 8;
    CHECK(lengthSq(scatter(in, 0, {0, 0, 256, 256})[0].position - all[0].position) > 0.0f);
    in.seed = 7;

    // rules: height, slope, layers
    tree.heightMin = 10.0f;
    tree.heightFalloff = 0.01f;
    const std::vector<PlantInstance> high = scatter(in, 0, {0, 0, 256, 256});
    CHECK(!high.empty() && high.size() < all.size());
    for (const PlantInstance& p : high) CHECK(p.position.y > 9.9f && byPlace.count({p.x, p.z}));
    tree.heightMin = -1e5f;
    tree.slopeMax = 15.0f;
    tree.slopeFalloff = 0.01f;
    const std::vector<PlantInstance> flat = scatter(in, 0, {0, 0, 256, 256});
    CHECK(!flat.empty() && flat.size() < all.size());
    for (const PlantInstance& p : flat) CHECK(right.normal(p.position.x, p.position.z).y > std::cos(15.2f / 57.2958f));
    tree.slopeMax = 90.0f;
    tree.layers = {{material.layers[0].name, 1.0f}};
    const std::vector<PlantInstance> onLayer = scatter(in, 0, {0, 0, 256, 256});
    CHECK(onLayer.size() < all.size());
    tree.layers = {{"No such layer", 1.0f}};
    CHECK(scatter(in, 0, {0, 0, 256, 256}).empty());
    tree.layers.clear();

    // painted: nothing here, everything there
    VegetationMap map;
    map.create(128);
    std::vector<uint8_t>& v = map.paint(bush.id);
    for (int z = 0; z < 128; ++z)
        for (int x = 0; x < 128; ++x) v[static_cast<size_t>(z) * 128 + static_cast<size_t>(x)] = x < 32 ? 0 : x >= 96 ? 255 : 128;
    in.map = &map;
    CHECK(scatter(in, 1, {0, 0, 62, 256}).empty());
    const size_t full = scatter(in, 1, {196, 0, 256, 256}).size();
    CHECK(full > 3750 && full <= 3968);
    CHECK(scatter(in, 0, {0, 0, 256, 256}).size() == all.size());  // (the trees were not painted)
    in.map = nullptr;

    // trees keep bushes away
    tree.radius = 1.5f;
    tree.amount = 0.3f;
    const std::vector<PlantInstance> trees = scatter(in, 0, {0, 0, 256, 256}), bushes = scatter(in, 1, {0, 0, 256, 256});
    CHECK(bushes.size() < half && bushes.size() > half / 2);
    int tooNear = 0;
    for (const PlantInstance& t : trees)
        for (const PlantInstance& b : bushes) {
            const float dx = t.position.x - b.position.x, dz = t.position.z - b.position.z, r = tree.radius * t.scale;
            tooNear += dx * dx + dz * dz < r * r * 0.999f;
        }
    CHECK(tooNear == 0);

    // holes
    for (int z = 0; z < 257; ++z)
        for (int x = 0; x < 100; ++x) right.holes()[static_cast<size_t>(z) * 257 + static_cast<size_t>(x)] = 1;
    CHECK(scatter(in, 0, {0, 0, 98, 256}).empty());
}

void testCells(const fs::path& dir) {
    std::printf("cells\n");
    const fs::path root = dir / "project";
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    TerrainStore& terrains = TerrainStore::instance();
    VegetationStore& store = VegetationStore::instance();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerTerrainComponents(reg);
    registerVegetationComponents(reg);
    reg.finalize();
    World world(reg);

    VegetationSet made;
    Plant& tree = made.add(PlantKind::Model, "Tree");
    tree.id = 1475906090;  // the id decides where plants stand: the same forest in every run, no two trees side by side
    tree.spacing = 6.0f;
    tree.slopeMax = 90.0f;
    tree.collision = true;
    Plant& fern = made.add(PlantKind::Model, "Fern");
    fern.id = 2;
    fern.spacing = 1.0f;
    fern.slopeMax = 90.0f;
    CHECK(made.save(root / "Assets" / "forest.vegetation", &error));
    const uint64_t setId = assets.ensure(root / "Assets" / "forest.vegetation");
    std::vector<uint64_t> ids;
    std::vector<EntityId> entities;
    for (int i = 0; i < 2; ++i) {
        TerrainData d;
        shape(d, static_cast<float>(i) * 256.0f, 0.0f);
        const fs::path file = root / "Assets" / ("t" + std::to_string(i) + ".terrain");
        CHECK(d.save(file, &error));
        ids.push_back(assets.ensure(file));
        CHECK(TerrainStore::writeLods(assets, ids.back(), d, &error));
        const EntityId e = world.create();
        entities.push_back(e);
        world.add<Transform>(e)->position = {static_cast<float>(i) * 256.0f, 5.0f, 0};
        world.add<Terrain>(e)->data = ids.back();
        Vegetation* v = world.add<Vegetation>(e);
        *v = Vegetation{};
        v->set = setId;
    }

    std::vector<VegetationTile> tiles = vegetationIn(world);
    CHECK(tiles.size() == 2 && tiles[0].set && tiles[0].set == tiles[1].set && tiles[0].terrain.entity == entities[0]);
    CHECK(AssetManager::instance().typeStats<TerrainData>().assets == 0);
    if (tiles.size() != 2) return;
    const VegetationTile& tile = tiles[0];
    const uint32_t side = VegetationStore::cellsPerSide(256.0f, tile.set->plants[0]);
    CHECK(side == 2);

    // made in the background: nothing at first, then the plants; on a coarser copy when that is enough
    CHECK(!store.cell(tile, 0, 0, 0, 1));
    std::shared_ptr<const PlantCell> coarse;
    for (int i = 0; i < 500 && !coarse; ++i) {
        AssetManager::instance().waitIdle();
        coarse = store.cell(tile, 0, 0, 0, 1);
        store.finishJobs();
    }
    CHECK(coarse && !coarse->plants.empty() && AssetManager::instance().typeStats<TerrainData>().assets == 0);
    const std::shared_ptr<const PlantCell> fine = store.cell(tile, 0, 0, 0, 0, true);
    CHECK(fine && fine != coarse && fine->serial != coarse->serial);
    CHECK(coarse && fine && fine->plants.size() == coarse->plants.size());
    CHECK(store.cell(tile, 0, 0, 0, 1) == fine && store.cell(tile, 0, 0, 0, 0) == fine);  // (the finer one is good for both)

    // the nearest tree, in the world: the one an axe hits
    const PlantInstance& some = fine->plants[fine->plants.size() / 2];
    const Vec3 at = tile.terrain.origin + some.position;
    const PlantHit hit = plantNear(world, at + Vec3{0.2f, 50.0f, 0.1f}, 1.0f, true);
    CHECK(hit.found && hit.entity == entities[0] && hit.key == (PlantKey{tile.set->plants[0].id, some.x, some.z}) && hit.name == "Tree");
    CHECK(lengthSq(hit.position - at) < 1e-6f && hit.scale == some.scale);
    CHECK(!plantNear(world, {5000, 0, 0}, 3.0f).found && plantNear(world, {300, 0, 100}, 3.0f).entity == entities[1]);

    // memory
    VegetationSettings settings;
    settings.memoryMegabytes = 1;
    store.configure(settings);
    const uint32_t ferns = VegetationStore::cellsPerSide(256.0f, tile.set->plants[1]);
    for (uint32_t z = 0; z < ferns; ++z)
        for (uint32_t x = 0; x < ferns; ++x) store.cell(tile, 1, x, z, 0, true);
    const VegetationStore::Stats before = store.stats();
    CHECK(before.plants > 60000 && before.bytes > 3u << 20);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const std::shared_ptr<const PlantCell> used = store.cell(tile, 1, 0, 0);
    store.trim();
    CHECK(store.stats().bytes <= 1u << 20 && store.cell(tile, 1, 0, 0) == used);
    store.configure({});

    // editing: what changes makes the cells around it again, and only those
    store.clear();
    terrains.setEditing(true);
    store.setEditing(true);
    VegetationMap painted;
    painted.create(128);
    CHECK(painted.save(root / "Assets" / "t0.vegmap", &error));
    const uint64_t mapId = assets.ensure(root / "Assets" / "t0.vegmap");
    world.get<Vegetation>(entities[0])->map = mapId;
    tiles = vegetationIn(world);
    const auto cells = [&] {
        std::vector<std::shared_ptr<const PlantCell>> all;
        for (uint32_t z = 0; z < 2; ++z)
            for (uint32_t x = 0; x < 2; ++x) all.push_back(store.cell(tiles[0], 0, x, z, 0, true));
        return all;
    };
    auto changed = [](const std::vector<std::shared_ptr<const PlantCell>>& a, const std::vector<std::shared_ptr<const PlantCell>>& b) {
        int bits = 0;
        for (size_t i = 0; i < a.size(); ++i) bits |= (a[i] != b[i]) << i;
        return bits;
    };
    std::vector<std::shared_ptr<const PlantCell>> last = cells(), now = cells();
    CHECK(changed(last, now) == 0);
    const std::shared_ptr<VegetationMap> map = store.editMap(mapId);
    CHECK(map != nullptr);
    CHECK(changed(last, cells()) == 0);
    std::vector<uint8_t>& values = map->paint(tiles[0].set->plants[0].id);
    for (int z = 0; z < 40; ++z)
        for (int x = 80; x < 120; ++x) values[static_cast<size_t>(z) * 128 + static_cast<size_t>(x)] = 0;
    map->changed({80, 0, 120, 40});
    store.mapChanged(mapId);
    now = cells();
    CHECK(changed(last, now) == 2 && now[1]->plants.size() < last[1]->plants.size() && store.unsaved() == std::vector<uint64_t>{mapId});
    last = now;
    const std::shared_ptr<TerrainData> ground = terrains.data(ids[0]);
    ground->finalChanged({10, 200, 20, 210}, {});
    now = cells();
    CHECK(changed(last, now) == 4);
    last = now;
    const std::shared_ptr<VegetationSet> set = store.editSet(setId);
    set->plants[0].amount = 0.1f;
    store.setChanged(setId);
    tiles = vegetationIn(world);
    now = cells();
    CHECK(changed(last, now) == 15 && now[3]->plants.size() < last[3]->plants.size() / 4);
    CHECK(store.save(setId, &error) && store.save(mapId, &error) && store.unsaved().empty());
    VegetationSet onDisk;
    CHECK(onDisk.load(root / "Assets" / "forest.vegetation") && onDisk.plants[0].amount == 0.1f);

    store.clear();
    store.setEditing(false);
    terrains.clear();
    terrains.setEditing(false);
    AssetManager::instance().waitIdle();
    VegetationStore::unregisterLoaders();
    TerrainStore::unregisterLoaders();
    setActiveAssets(nullptr);
}

// Plants a game places itself, without a terrain.
void testPlaced() {
    std::printf("placed by the game\n");
    PlacedPlants& placed = PlacedPlants::instance();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerTerrainComponents(reg);
    registerVegetationComponents(reg);
    reg.finalize();
    World world(reg), other(reg);
    const EntityId piece = world.create();
    const WorldPosition corner = WorldPosition::at(1000000.25, 20.0, -64.0);  // (far away: positions stay exact)
    world.add<Transform>(piece)->position = corner;

    Plant oak;
    oak.name = "Oak";
    oak.mesh = 77;
    oak.collision = true;
    oak.collisionRadius = 0.5f;
    std::vector<PlantPlace> places;
    for (int i = 0; i < 2000; ++i) places.push_back({{static_cast<float>(i % 50) * 10.0f, 1.0f, static_cast<float>(i / 50) * 10.0f}, {}, 1.0f + static_cast<float>(i % 3), 0xFF00FF00u});
    places[7].scale = 0.0f;  // these two are not there
    places[8].position.y = std::numeric_limits<float>::quiet_NaN();
    places[9].rotation = {0, 0, 0, 0};  // (as a C# default: upright)
    const uint64_t id = placed.add(world, piece, oak, places);
    CHECK(id != 0 && placed.has(id) && placed.in(world).size() == 1 && placed.in(other).empty());
    CHECK(placed.add(world, 12345, oak, places) == 0 && placed.add(world, piece, oak, {}) == 0);
    CHECK(placed.add(world, piece, oak, std::span(places).subspan(7, 2)) == 0);

    const auto count = [](const World& w) {
        size_t plants = 0;
        plantsIn(w).each([&](const PlantGrid& g) {
            for (uint32_t z = 0; z < g.rows; ++z)
                for (uint32_t x = 0; x < g.columns; ++x)
                    if (const auto c = g.at(x, z, 0.0f, true)) plants += c->plants.size();
        });
        return plants;
    };
    CHECK(count(world) == 1998);
    std::set<int32_t> seen;
    std::set<uint64_t> serials;
    int outside = 0, unsorted = 0, cells = 0;
    plantsIn(world).each([&](const PlantGrid& g) {
        CHECK(g.entity == piece && g.patch && g.origin.exactX() == 1000000.25);
        for (uint32_t z = 0; z < g.rows; ++z)
            for (uint32_t x = 0; x < g.columns; ++x) {
                const auto c = g.at(x, z, 0.0f);
                ++cells;
                serials.insert(c->serial);
                for (size_t i = 0; i < c->plants.size(); ++i) {
                    const PlantInstance& p = c->plants[i];
                    seen.insert(p.x);
                    outside += g.distanceTo(p.position, x, z) > 1e-3f;
                    unsorted += i > 0 && p.order < c->plants[i - 1].order;
                    CHECK(lengthSq(p.position - places[static_cast<size_t>(p.x)].position) == 0.0f && p.color == 0xFF00FF00u && std::abs(p.rotation.w - 1.0f) < 1e-6f);
                }
            }
    });
    CHECK(seen.size() == 1998 && outside == 0 && unsorted == 0 && cells > 1 && cells < 200 && serials.size() == static_cast<size_t>(cells));

    // the tree an axe hit; it moves with its entity
    const PlantHit hit = plantNear(world, corner + Vec3{120.3f, 5.0f, 30.2f}, 1.0f, true);
    CHECK(hit.found && hit.entity == piece && hit.name == "Oak" && hit.mesh == 77 && hit.key == (PlantKey{static_cast<uint32_t>(id), 3 * 50 + 12, 0}));
    CHECK(!plantNear(world, corner + Vec3{125.0f, 0.0f, 35.0f}, 1.0f).found);
    world.get<Transform>(piece)->position = {0, 0, 0};
    CHECK(plantNear(world, {120.3f, 0, 30.2f}, 1.0f).found);
    world.get<Transform>(piece)->position = corner;

    // few plants far apart: not a cell for every bit of ground between them
    const PlantPlace apart[2] = {{{0, 0, 0}, {}}, {{1.0e7f, 0, 1.0e7f}, {}}};
    const uint64_t two = placed.add(world, piece, oak, apart);
    CHECK(two != 0 && count(world) == 2000);
    CHECK(placed.remove(two) && !placed.remove(two) && !placed.has(two) && count(world) == 1998);

    // grass: on the ground, also where two pieces meet; nothing in the hole and on the road
    const auto high = [](float x, float z) { return 2.0f * std::sin(x * 0.1f) + 0.1f * z; };
    const auto pieceOf = [&](float ox, bool hole) {
        GroundGrid g{0.0f, 0.0f, 1.0f, 65, 33, {}, {}};
        for (uint32_t z = 0; z < g.rows; ++z)
            for (uint32_t x = 0; x < g.columns; ++x) {
                const bool gone = hole && x == 20 && z == 20;
                g.heights.push_back(gone ? std::numeric_limits<float>::quiet_NaN() : high(ox + static_cast<float>(x), static_cast<float>(z)));
                g.amounts.push_back(hole && x < 10 ? 0.0f : 1.0f);
            }
        return g;
    };
    Plant grass;
    grass.kind = PlantKind::Grass;
    grass.id = 1;
    grass.spacing = 0.5f;
    grass.slopeMax = 80.0f;
    const EntityId left = other.create(), right = other.create();
    other.add<Transform>(left)->position = {-64.0f, 0, 0};
    other.add<Transform>(right);
    CHECK(placed.addGrass(other, left, grass, pieceOf(-64.0f, false), 3) != 0);
    const uint64_t second = placed.addGrass(other, right, grass, pieceOf(0.0f, true), 3);
    CHECK(second != 0);
    GroundGrid broken = pieceOf(0.0f, false);
    broken.heights.pop_back();
    CHECK(placed.addGrass(other, right, grass, broken, 3) == 0);
    std::map<Place, int> squares;
    int floating = 0, wrong = 0;
    plantsIn(other).each([&](const PlantGrid& g) {
        CHECK(!g.at(0, 0, 0.0f));  // (in the background)
        placed.finishJobs();
        CHECK(g.at(0, 0, 0.0f) != nullptr);
        for (uint32_t z = 0; z < g.rows; ++z)
            for (uint32_t x = 0; x < g.columns; ++x)
                for (const PlantInstance& p : g.at(x, z, 0.0f, true)->plants) {
                    ++squares[{p.x, p.z}];
                    const Vec3 at = g.origin + p.position;
                    floating += std::abs(at.y - high(at.x, at.z)) > 0.02f;
                    wrong += at.x > 0.0f && (at.x < 9.0f || (std::abs(at.x - 20.0f) < 1.0f && std::abs(at.z - 20.0f) < 1.0f));
                }
    });
    int missing = 0, twice = 0;
    for (int z = 0; z < 63; ++z)
        for (int x = -127; x < 0; ++x) missing += !squares.count({x, z});
    for (const auto& [place, n] : squares) twice += n > 1;
    CHECK(floating == 0 && wrong == 0 && missing == 0 && twice == 0 && squares.size() > 14000);

    // gone with the entity, and with the world
    other.destroy(right);
    CHECK(placed.in(other).size() == 1 && !placed.has(second));
    placed.forget(other);
    CHECK(placed.in(other).empty());
    CHECK(placed.has(id));
    placed.forget(world);
    CHECK(!placed.has(id) && !placed.remove(id));
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "me_vegetation_tests";
    fs::remove_all(dir);
    fs::create_directories(dir);
    testFiles(dir);
    testScatter();
    testCells(dir);
    testPlaced();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
