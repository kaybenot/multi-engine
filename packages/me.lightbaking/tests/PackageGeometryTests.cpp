// What packages add to the scene of a bake and of a running game: plants (me.vegetation), things along curves (me.splines).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <thread>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/lightbaking/BakeScene.h"
#include "me/lightbaking/LiveScene.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/render/AppWindow.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderingAssets.h"
#include "me/splines/SplineToolComponents.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/testing/Check.h"
#include "me/vegetation/PlacedPlants.h"
#include "me/vegetation/VegetationStore.h"
#include "me/world/Builtins.h"
#include "me/world/Spline.h"

namespace me {
std::unique_ptr<Package> createVegetationPackage();
std::unique_ptr<Package> createSplinesPackage();
}  // namespace me

using namespace me;
using namespace me::lightbaking;
using namespace me::raytracing;

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr uint64_t kCube = static_cast<uint64_t>(BuiltinMesh::Cube);
constexpr uint64_t kGround = 0x7e57'3001, kForest = 0x7e57'3002, kTwoParts = 0x7e57'3003;

bool near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) <= tolerance; }

void registerAll(ComponentRegistry& r) {
    registerBuiltins(r);
    registerNetComponents(r);
    registerRenderComponents(r);
    registerTerrainComponents(r);
    registerVegetationComponents(r);
    registerSplineToolComponents(r);
    r.finalize();
}

EntityId entity(World& w, const WorldPosition& at, bool isStatic = true) {
    const EntityId e = w.create();
    w.add<Transform>(e)->position = at;
    if (isStatic) w.add(w.registry().idOf(kStaticName), e);
    return e;
}

Plant bush() {
    Plant p;
    p.id = 7;
    p.mesh = kCube;
    return p;
}

float down(const RaySceneData& data, Vec3 from) { return traceNearest(data, from, {0, -1, 0}).t; }

void testPlacedPlants() {
    std::printf("plants a game placed\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    const WorldPosition origin(1000, 0, 0);
    const EntityId ground = entity(w, {1010, 2, 0}, false);
    const PlantPlace places[] = {{{0, 0, 0}, {}, 2.0f, 0xFF204060u}, {{5, 1, 0}, quatFromYawPitchRoll(kPi / 4), 1.0f, 0xFF214161u}, {{200, 0, 0}, {}, 1.0f}};
    const uint64_t patch = PlacedPlants::instance().add(w, ground, bush(), places);
    CHECK(patch != 0);
    BakeScene s;
    CHECK(collectBakeScene(w, {.origin = origin}, s) && s.desc.instances.empty());  // they go with an entity that may move
    w.add(reg.idOf(kStaticName), ground);
    CHECK(collectBakeScene(w, {.origin = origin}, s) && s.desc.instances.size() == 3 && s.desc.meshes.size() == 1);
    CHECK(s.desc.materials.size() == 2);  // two of nearly the same tint share one
    for (size_t i = 0; i < s.entities.size(); ++i) CHECK(s.entities[i] == ground && s.meshes[i] == 0 && s.roles[i].contributes && !s.roles[i].lightmap);
    RaySceneData data;
    CHECK(buildRayScene(s.desc, {}, data));
    CHECK(near(down(data, {10.9f, 50, 0}), 46) && near(down(data, {15.6f, 50, 0}), 46) && down(data, {15.6f, 50, 0.4f}) < 0);  // the second is turned
    CHECK(collectBakeScene(w, {.origin = origin, .range = 30}, s) && s.desc.instances.size() == 2);
    const BakeBox box{{1015, 3, 0}, {}, {2, 2, 2}};
    CHECK(collectBakeScene(w, {.origin = origin, .only = box}, s) && s.desc.instances.size() == 1);
    CHECK(collectBakeScene(w, {.origin = origin, .without = {box}}, s) && s.desc.instances.size() == 2);
    w.add<LightBaking>(ground)->mode = static_cast<uint32_t>(LightBakingMode::Excluded);
    CHECK(collectBakeScene(w, {.origin = origin}, s) && s.desc.instances.empty());
    w.remove(reg.idOf(kLightBakingName), ground);

    Plant grass = bush();  // its blades are not in the bake
    grass.kind = PlantKind::Grass;
    grass.spacing = 1.0f;
    CHECK(PlacedPlants::instance().addGrass(w, ground, grass, {0, 0, 10, 2, 2, std::vector<float>(4, 0.0f), {}}, 1) != 0);
    CHECK(collectBakeScene(w, {.origin = origin}, s) && s.desc.instances.size() == 3);
    PlacedPlants::instance().forget(w);
}

void testTerrainPlants() {
    std::printf("plants of a terrain\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    auto data = std::make_shared<TerrainData>();
    data->create(257, 256.0f, 4.0f);
    TerrainStore::instance().put(kGround, data);
    auto set = std::make_shared<VegetationSet>();
    Plant& tree = set->add(PlantKind::Model, "Tree");
    tree.mesh = kCube;
    tree.spacing = 16.0f;
    tree.jitter = 0.0f;
    tree.scaleMin = tree.scaleMax = 2.0f;
    Plant& grass = set->add(PlantKind::Grass, "Grass");
    grass.spacing = 1.0f;
    VegetationStore::instance().putSet(kForest, set);
    const EntityId e = entity(w, {0, 0, 0}, false);  // a terrain needs no marker
    w.add<Terrain>(e)->data = kGround;
    w.add<Vegetation>(e)->set = kForest;
    BakeScene s;
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.size() == 1 + 16 * 16 && s.desc.meshes.size() == 2);
    RaySceneData scene;
    CHECK(buildRayScene(s.desc, {}, scene));
    CHECK(near(down(scene, {8, 50, 8}), 44) && near(down(scene, {16, 50, 16}), 46));  // on a tree of 2 m; between them
    CHECK(collectBakeScene(w, {.origin = {128, 0, 128}, .range = 40}, s) && s.desc.instances.size() > 10 && s.desc.instances.size() < 40);
    CHECK(collectBakeScene(w, {.only = BakeBox{{128, 0, 128}, {}, {500, 500, 500}}}, s) && s.desc.instances.empty());

    // while a game runs nobody waits for them
    BakeSceneCache cache(true);
    for (int i = 0; i < 2000; ++i) {
        CHECK(collectBakeScene(w, {.cache = &cache}, s));
        finishBakeScene(s, cache);
        if (!s.missing) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!s.missing && s.desc.instances.size() == 4 + 16 * 16);  // (the terrain in 4 pieces)
}

// 2 m along Z, its floor of one part and its top of another.
std::shared_ptr<MeshData> twoParts() {
    auto m = std::make_shared<MeshData>();
    for (int part = 0; part < 2; ++part) {
        const auto first = static_cast<uint32_t>(m->vertices.size());
        for (const auto& [x, z] : {std::pair{-0.5f, 1.0f}, {0.5f, 1.0f}, {0.5f, -1.0f}, {-0.5f, -1.0f}}) {
            MeshVertex v{};
            v.position[0] = x;
            v.position[1] = static_cast<float>(part);
            v.position[2] = z;
            v.normal[1] = 1;
            v.color = part ? 0xFF0000FFu : 0xFF00FF00u;  // red above, green below
            m->vertices.push_back(v);
        }
        m->submeshes.push_back({static_cast<uint32_t>(m->indices.size()), 6, 0});
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m->indices.push_back(first + i);
    }
    m->boundsMin = {-0.5f, 0, -1};
    m->boundsMax = {0.5f, 1, 1};
    return m;
}

void testAlongCurves() {
    std::printf("things along curves\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    AssetManager::instance().put<MeshData>(kTwoParts, twoParts());
    // 10 m to -Z, turned by 90 degrees to the left: to -X
    const EntityId road = entity(w, {5, 0, 0}, false);
    w.get<Transform>(road)->rotation = quatFromYawPitchRoll(kPi / 2);
    w.add<Spline>(road);
    const EntityId posts = entity(w, {}, false);
    auto* o = w.add<SplineObjects>(posts);
    o->spline = road;
    o->mesh = kCube;
    o->spacing = 5.0f;
    o->offset = {3, 0, 0};  // right of it: to -Z now
    BakeScene s;
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.empty());
    w.add(reg.idOf(kStaticName), posts);
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.size() == 3 && s.entities[0] == posts && s.meshes[0] == 0 && !s.roles[0].lightmap);
    RaySceneData data;
    CHECK(buildRayScene(s.desc, {}, data));
    for (const float x : {5.0f, 0.0f, -5.0f}) CHECK(near(down(data, {x, 10, -3}), 9, 0.01f));
    CHECK(down(data, {2.5f, 10, -3}) < 0 && down(data, {0, 10, 3}) < 0);

    const EntityId rail = entity(w, {});
    auto* r = w.add<SplineMesh>(rail);
    r->spline = road;
    r->mesh = kTwoParts;
    CHECK(collectBakeScene(w, {.range = 100}, s) && s.desc.instances.size() == 4);
    const RayInstance& bent = s.desc.instances.back();
    CHECK(s.entities.back() == rail && bent.materials.size() == 2);
    if (bent.materials.size() == 2) {
        CHECK(near(s.desc.materials[bent.materials[0]].baseColor.y, 1) && near(s.desc.materials[bent.materials[0]].baseColor.x, 0));
        CHECK(near(s.desc.materials[bent.materials[1]].baseColor.x, 1) && near(s.desc.materials[bent.materials[1]].baseColor.y, 0));
    }
    CHECK(buildRayScene(s.desc, {}, data));
    for (const float x : {4.9f, 1.0f, -4.9f}) CHECK(near(down(data, {x, 10, 0}), 9, 0.01f));
    CHECK(down(data, {5.2f, 10, 0}) < 0 && down(data, {0, 10, 0.7f}) < 0);
    CHECK(collectBakeScene(w, {.origin = {300, 0, 0}, .range = 100}, s) && s.desc.instances.empty());
    CHECK(collectBakeScene(w, {.only = BakeBox{{0, 0, 0}, {}, {6, 2, 1}}}, s) && s.desc.instances.size() == 1 && s.entities[0] == rail);

    // the same from a cache
    BakeSceneCache cache(true);
    CHECK(collectBakeScene(w, {.cache = &cache}, s) && !s.missing && s.desc.instances.size() == 4);
    finishBakeScene(s, cache);
    CHECK(near(s.desc.materials[s.desc.instances.back().materials.at(1)].baseColor.x, 1) && near(s.desc.materials[s.desc.instances.back().materials.at(1)].baseColor.y, 0));
    CHECK(buildRayScene(s.desc, {}, data) && near(down(data, {0, 10, 0}), 9, 0.01f) && near(down(data, {0, 10, -3}), 9, 0.01f));
}

bool next(LiveScene& live, const World& w, const LiveSceneSettings& s, LiveScene::Result& out, int looks = 6) {
    for (int i = 0; i < looks; ++i) {
        live.update(w, {}, s, s.interval);
        for (int wait = 0; wait < 5000 && live.busy(); ++wait) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            live.update(w, {}, s, 0.0f);
        }
        if (live.take(out)) return true;
    }
    return false;
}

bool covers(const std::vector<WorldBox>& boxes, const WorldPosition& p) {
    for (const WorldBox& b : boxes) {
        const Vec3 lo = p - b.min, hi = b.max - p;
        if (std::min({lo.x, lo.y, lo.z, hi.x, hi.y, hi.z}) >= -0.01f) return true;
    }
    return false;
}

void testRunningGame() {
    std::printf("both in a running game\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    const EntityId floor = entity(w, {0, -1, 0});
    w.get<Transform>(floor)->scale = {200, 1, 200};
    w.add<Model>(floor)->mesh = kCube;
    const EntityId road = entity(w, {});
    w.add<Spline>(road);
    w.add<SplineObjects>(road)->mesh = kCube;
    w.get<SplineObjects>(road)->spacing = 5.0f;
    w.add<SplineMesh>(road)->mesh = kCube;
    LiveSceneSettings s;
    LiveScene live(true);
    LiveScene::Result r;
    CHECK(next(live, w, s, r) && r.first && r.instances == 5);
    CHECK(!next(live, w, s, r));  // nothing happens: no work

    // a wood is planted, one tree is felled, all of it goes
    std::vector<PlantPlace> wood;
    for (int z = 0; z < 100; ++z)
        for (int x = 0; x < 100; ++x) wood.push_back({{20.0f + static_cast<float>(x) * 0.5f, 0, static_cast<float>(z) * 0.5f}, {}, 0.2f});
    const uint64_t trees = PlacedPlants::instance().add(w, floor, bush(), wood);
    const auto start = std::chrono::steady_clock::now();
    CHECK(next(live, w, s, r) && r.instances == 5 + wood.size());
    std::printf("  10000 plants in %.0f ms, %zu places changed\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), r.changed.size());
    CHECK(r.changed.size() < 100 && covers(r.changed, {20, -1, 0}) && covers(r.changed, {69.5f, -1, 49.5f}) && !covers(r.changed, {0, -1, 0}));
    {  // what it takes of a frame
        BakeSceneCache cache(true);
        BakeScene scene;
        double collect = 0.0;
        for (int i = 0; i < 20; ++i) {
            const auto from = std::chrono::steady_clock::now();
            CHECK(collectBakeScene(w, {.range = 96, .cache = &cache}, scene));
            collect += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 20;
            finishBakeScene(scene, cache);
        }
        double look = 0.0;
        for (int i = 0; i < 20; ++i) {
            const auto from = std::chrono::steady_clock::now();
            live.update(w, {}, s, s.interval);
            look += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 20;
        }
        std::printf("  a look %.3f ms, collecting %.2f ms\n", look, collect);
    }
    wood.erase(wood.begin() + 5050);  // at (45, 25)
    CHECK(PlacedPlants::instance().remove(trees));
    const uint64_t fewer = PlacedPlants::instance().add(w, floor, bush(), wood);
    CHECK(next(live, w, s, r) && r.instances == 4 + wood.size() + 1 && r.changed.size() == 1 && covers(r.changed, {45, -1, 25}));
    CHECK(PlacedPlants::instance().remove(fewer));
    CHECK(next(live, w, s, r) && r.instances == 5 && covers(r.changed, {45, -1, 26}));

    // the curve swings, then its entity moves, then it is no longer still
    w.get<Spline>(road)->points[1].position = {8, 0, -10};
    CHECK(next(live, w, s, r) && covers(r.changed, {0, 0, -10}) && covers(r.changed, {8, 0, -10}));
    w.get<Transform>(road)->rotation = quatFromYawPitchRoll(kPi);
    CHECK(next(live, w, s, r) && covers(r.changed, {-8, 0, 10}));
    CHECK(!next(live, w, s, r));
    w.remove(reg.idOf(kStaticName), road);
    CHECK(next(live, w, s, r) && r.instances == 1);
    PlacedPlants::instance().forget(w);
}

}  // namespace

void testPackageGeometry() {
    const std::unique_ptr<Package> vegetation = createVegetationPackage(), splines = createSplinesPackage();
    testPlacedPlants();
    testTerrainPlants();
    testAlongCurves();
    testRunningGame();
    VegetationStore::instance().finishJobs();
}

// The renderer shows what the bake sees: the same objects, and bent meshes made again when the curve changes.
void testDrawnAlongCurves(render::AppWindow& app) {
    std::printf("things along curves, drawn\n");
    const std::unique_ptr<Package> splines = createSplinesPackage();
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    AssetManager::instance().put<MeshData>(kTwoParts, twoParts());
    const EntityId road = entity(w, {5, 0, 0});
    w.add<Spline>(road);
    w.add<SplineObjects>(road)->mesh = kCube;
    w.get<SplineObjects>(road)->spacing = 5.0f;
    w.add<SplineMesh>(road)->mesh = kTwoParts;
    render::SceneRenderer renderer;
    std::string error;
    CHECK(renderer.init(app.device(), ME_SHADER_DIR, &error));
    const std::vector<render::ItemView> views(1);
    std::vector<render::DrawItem> items;
    const auto collect = [&] {
        items.clear();
        render::collectExtensionItems(w, renderer, views, items);
    };
    collect();
    CHECK(items.size() == 5);  // three posts, and a rail of two parts
    if (items.size() == 5) {
        CHECK(near(items[2].instance.position[2], -10) && near(items[0].instance.position[0], 5));
        CHECK(items[3].mesh == items[4].mesh && items[3].mesh != items[0].mesh && items[3].firstIndex != items[4].firstIndex);
        const auto rail = items[3].mesh;
        w.get<Transform>(road)->position = {7, 0, 0};
        collect();
        CHECK(items.size() == 5 && items[3].mesh == rail && near(items[3].instance.position[0], 7));  // moved, not bent again
        w.get<Spline>(road)->points[1].position = {0, 0, -20};
        collect();
        CHECK(items.size() == 7 && items[5].mesh != rail);
    }
    w.remove(reg.idOf(kSplineMeshName), road);
    collect();
    CHECK(items.size() == 5);
    app.device().waitIdle();
    renderer.shutdown();
}
