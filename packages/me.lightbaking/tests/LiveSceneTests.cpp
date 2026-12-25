// The scene of a running game: what is noticed, and where it says the world changed.
#include <chrono>
#include <cstdio>
#include <thread>

#include "me/assets/AssetManager.h"
#include "me/lightbaking/LiveScene.h"
#include "me/netcode/NetComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

using namespace me;
using namespace me::lightbaking;
using namespace me::raytracing;

namespace {

constexpr uint64_t kGround = 0x7e57'2001, kHill = 0x7e57'2002;

void registerAll(ComponentRegistry& r) {
    registerBuiltins(r);
    registerNetComponents(r);
    registerRenderComponents(r);
    registerTerrainComponents(r);
    r.finalize();
}

EntityId cube(World& w, WorldPosition at, Vec3 scale, uint64_t mesh = static_cast<uint64_t>(BuiltinMesh::Cube)) {
    const EntityId e = w.create();
    auto* t = w.add<Transform>(e);
    t->position = at;
    t->scale = scale;
    w.add<Model>(e)->mesh = mesh;
    w.add(w.registry().idOf(kStaticName), e);
    return e;
}

// Ground as games make it: n x n cells of 1 m, a pit where `pit` is.
std::shared_ptr<MeshData> ground(int n, int pitX, int pitZ) {
    auto m = std::make_shared<MeshData>();
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x) {
            MeshVertex v{};
            v.position[0] = static_cast<float>(x);
            v.position[1] = x == pitX && z == pitZ ? -3.0f : 0.0f;
            v.position[2] = static_cast<float>(z);
            v.normal[1] = 1;
            v.color = 0xFF808080u;
            m->vertices.push_back(v);
        }
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const auto a = static_cast<uint32_t>(z * (n + 1) + x), b = a + 1, c = a + static_cast<uint32_t>(n) + 1, d = c + 1;
            for (const uint32_t i : {a, c, b, b, c, d}) m->indices.push_back(i);
        }
    m->boundsMin = {0, -3, 0};
    m->boundsMax = {static_cast<float>(n), 0, static_cast<float>(n)};
    return m;
}

// Frames until there is a scene, or nothing came of `looks` looks at the world.
bool next(LiveScene& live, const World& w, const WorldPosition& place, const LiveSceneSettings& s, LiveScene::Result& out, int looks = 6) {
    for (int i = 0; i < looks * 4; ++i) {
        live.update(w, place, s, s.interval / 4);
        for (int wait = 0; wait < 2000 && live.busy(); ++wait) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            live.update(w, place, s, 0.0f);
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

}  // namespace

void testLiveScene() {
    std::printf("the scene of a running game\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    const WorldPosition home = WorldPosition::at(2'000'000.0, 0, 0);  // far away: floats alone would not do
    AssetManager::instance().put<MeshData>(kGround, ground(64, -1, -1));
    const EntityId floor = cube(w, home + Vec3{-32, 0, -32}, {1, 1, 1}, kGround);
    const EntityId house = cube(w, home + Vec3{10, 0, 0}, {4, 4, 4});
    const EntityId far = cube(w, home + Vec3{500, 0, 0}, {4, 4, 4});
    const EntityId lamp = w.create();
    w.add<Transform>(lamp)->position = home + Vec3{0, 3, 0};
    w.add<PointLight>(lamp)->intensity = 1000;
    w.get<PointLight>(lamp)->mode = static_cast<uint32_t>(LightMode::Mixed);
    LiveSceneSettings s;
    s.perFrame = 2;  // several frames a look
    LiveScene live(true);
    LiveScene::Result r;
    CHECK(next(live, w, home, s, r) && r.first && r.changed.empty() && r.instances == 2 && r.lamps == 1);
    const auto down = [&](Vec3 from) {
        const Vec3 at = (home + from) - r.origin;
        return traceNearest(r.data, at, {0, -1, 0}).t;
    };
    CHECK(std::abs(down({0.5f, 10, 0.5f}) - 10) < 0.01f && std::abs(down({10, 10, 0}) - 6) < 0.01f);
    CHECK(!next(live, w, home, s, r));  // nothing happens: no work

    // digging: another mesh in place of the ground, a pit at (20, 20)
    AssetManager::instance().put<MeshData>(kGround, ground(64, 52, 52));
    w.get<Model>(floor)->mesh = kGround;
    w.get<Model>(floor)->tint = 0xFFFEFEFEu;  // (an asset put in place of another is not looked for; a made mesh has a revision)
    CHECK(next(live, w, home, s, r) && !r.first && covers(r.changed, home + Vec3{20, -3, 20}) && !covers(r.changed, home + Vec3{-20, 0, -20}));
    CHECK(down({20, 10, 20}) > 12.9f);

    // building, moving, tearing down
    const EntityId wall = cube(w, home + Vec3{-10, 0, 5}, {1, 3, 6});
    CHECK(next(live, w, home, s, r) && r.changed.size() == 1 && covers(r.changed, home + Vec3{-10, 1, 5}));
    w.get<Transform>(wall)->position = home + Vec3{-14, 0, 5};
    CHECK(next(live, w, home, s, r) && r.changed.size() == 2 && covers(r.changed, home + Vec3{-10, 1, 5}) && covers(r.changed, home + Vec3{-14, 1, 5}));
    w.destroy(wall);
    CHECK(next(live, w, home, s, r) && r.changed.size() == 1 && covers(r.changed, home + Vec3{-14, 1, 5}));
    w.get<Transform>(far)->position = home + Vec3{520, 0, 0};
    CHECK(!next(live, w, home, s, r));

    // a lamp that flickers keeps its light, one that is carried gives none until it stands
    for (int i = 0; i < 8; ++i) {
        w.get<PointLight>(lamp)->intensity = 1000.0f + static_cast<float>(i % 3);
        CHECK(!next(live, w, home, s, r, 1));
    }
    w.get<PointLight>(lamp)->intensity = 1000;
    w.get<Transform>(lamp)->position = home + Vec3{3, 3, 0};
    CHECK(next(live, w, home, s, r, 3) && r.lamps == 0 && covers(r.changed, home + Vec3{0, 3, 0}));
    CHECK(next(live, w, home, s, r, 30) && r.lamps == 1 && covers(r.changed, home + Vec3{3, 3, 0}));

    // a prefab with its own bake
    s.without = {{home + Vec3{10, 2, 0}, {}, {2.5f, 2.5f, 2.5f}}};
    CHECK(next(live, w, home, s, r) && r.instances == 1 && covers(r.changed, home + Vec3{10, 1, 0}));
    s.without.clear();
    CHECK(next(live, w, home, s, r) && r.instances == 2);
    (void)house;

    // the camera goes on: a scene around another place, and nothing has changed in the world
    CHECK(next(live, w, home + Vec3{40, 0, 0}, s, r) && r.changed.empty() && lengthSq(r.origin - home) > 1.0f);
    CHECK(std::abs(down({10, 10, 0}) - 6) < 0.05f);
    CHECK(next(live, w, home + Vec3{480, 0, 0}, s, r) && r.instances == 1);
}

void testLiveTerrain() {
    std::printf("a terrain of a running game\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    auto data = std::make_shared<TerrainData>();
    data->create(257, 256.0f, 4.0f);
    TerrainStore::instance().put(kHill, data);
    const EntityId e = w.create();
    w.add<Transform>(e)->position = {-128, 0, -128};
    w.add<Terrain>(e)->data = kHill;
    LiveSceneSettings s;
    LiveScene live(true);
    LiveScene::Result r;
    CHECK(next(live, w, {}, s, r) && r.first && r.instances == 4);
    CHECK(std::abs(traceNearest(r.data, Vec3{10, 50, 10} - r.origin, {0, -1, 0}).t - 46) < 0.01f);
    CHECK(!next(live, w, {}, s, r));
    auto dug = std::make_shared<TerrainData>(*data);
    for (uint32_t z = 136; z < 142; ++z)
        for (uint32_t x = 136; x < 142; ++x) dug->finalHeights()[size_t{z} * 257 + x] = 0.0f;
    dug->finalChangedAll();
    TerrainStore::instance().put(kHill, dug);
    CHECK(next(live, w, {}, s, r) && covers(r.changed, {10, 0, 10}) && !covers(r.changed, {-30, 4, -30}) && !covers(r.changed, {50, 4, 50}));
    CHECK(traceNearest(r.data, Vec3{10, 50, 10} - r.origin, {0, -1, 0}).t > 49.9f);
}
