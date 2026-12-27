// Tests of me.lightbaking: what a bake sees of a world (without a GPU), and with one, the light in a small world against
// the light on paper. ME_TEST_SKIP_GPU=1 leaves the GPU part out; --gpu makes a missing GPU a failure.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>

#include "me/assets/AssetManager.h"
#include "me/lightbaking/BakeScene.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/render/AppWindow.h"
#include "me/rendering/RenderingAssets.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

namespace me {
std::unique_ptr<Package> createTerrainPackage();
}

void testLiveScene();
void testLiveTerrain();
void testPackageGeometry();
void testDrawnAlongCurves(me::render::AppWindow& app);

using namespace me;
using namespace me::lightbaking;
using namespace me::raytracing;

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr uint64_t kShader = 0x7e57'1001, kGlowing = 0x7e57'1002, kLeaves = 0x7e57'1003, kPicture = 0x7e57'1004, kTerrain = 0x7e57'1005, kPlants = 0x7e57'1007;

bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }

void registerAll(ComponentRegistry& r) {
    registerBuiltins(r);
    registerNetComponents(r);
    registerRenderComponents(r);
    registerTerrainComponents(r);
    r.finalize();
}

EntityId model(World& w, Vec3 at, Vec3 scale, bool isStatic = true, uint64_t mesh = static_cast<uint64_t>(BuiltinMesh::Cube)) {
    const EntityId e = w.create();
    auto* t = w.add<Transform>(e);
    t->position = at;
    t->scale = scale;
    w.add<Model>(e)->mesh = mesh;
    if (isStatic) w.add(w.registry().idOf(kStaticName), e);
    return e;
}

void putMaterials() {
    auto shader = std::make_shared<CompiledShader>();
    shader->state.alphaClip = false;
    const auto property = [&](const char* name, ShaderPropertyType type, std::array<float, 4> value) {
        ShaderProperty p;
        p.name = p.reference = name;
        p.type = type;
        p.value = value;
        shader->properties.push_back(p);
    };
    property("_BaseColor", ShaderPropertyType::Color, {1, 1, 1, 1});
    property("_BaseMap", ShaderPropertyType::Texture2D, {});
    property("_EmissionColor", ShaderPropertyType::Color, {0, 0, 0, 1});
    shader->properties.back().hdr = true;
    AssetManager::instance().put<CompiledShader>(kShader, shader);
    auto glowing = std::make_shared<MaterialFile>();
    glowing->shader = kShader;
    glowing->values["_BaseColor"] = {0.5f, 0.0f, 1.0f, 1.0f};
    glowing->values["_EmissionColor"] = {30, 20, 10, 1};
    AssetManager::instance().put<MaterialFile>(kGlowing, glowing);
    auto leaves = std::make_shared<MaterialFile>();
    leaves->shader = kShader;
    leaves->textures["_BaseMap"] = kPicture;
    AssetManager::instance().put<MaterialFile>(kLeaves, leaves);
    auto picture = std::make_shared<TextureData>();
    picture->width = picture->height = 4;  // stored as blocks, as imported textures are: a BC1 block of one color, red
    picture->format = TextureFormat::BC1;
    picture->mips = {{0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0}};
    AssetManager::instance().put<TextureData>(kPicture, picture);
}

void testCollect() {
    std::printf("what a bake sees\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    const WorldPosition origin(1000, 0, 0);
    const EntityId wall = model(w, {1002, 0, 0}, {2, 3, 1});
    model(w, {1000, 0, 0}, {1, 1, 1}, false);  // moves: not baked
    const EntityId excluded = model(w, {1000, 0, 5}, {1, 1, 1});
    w.add<LightBaking>(excluded)->mode = static_cast<uint32_t>(LightBakingMode::Excluded);
    const EntityId small = model(w, {1000, 0, -5}, {1, 1, 1});
    w.add<LightBaking>(small)->mode = static_cast<uint32_t>(LightBakingMode::Probes);
    w.get<Model>(small)->material = kGlowing;
    w.get<Model>(small)->tint = 0xFF00FFFFu;  // yellow
    w.get<Model>(small)->flags = kModelNoShadowCasting;
    const EntityId red = model(w, {1090, 0, 0}, {1, 1, 1});
    w.get<Model>(red)->material = kLeaves;
    const EntityId broken = model(w, {1000, 0, 0}, {1, 1, 1}, true, 0x7e57'9999);

    const auto light = [&](LightMode mode, float intensity) {
        const EntityId e = w.create();
        w.add<Transform>(e)->position = {1000, 5, 0};
        auto* p = w.add<PointLight>(e);
        p->intensity = intensity;
        p->mode = static_cast<uint32_t>(mode);
        return e;
    };
    light(LightMode::Live, 1);
    const EntityId mixed = light(LightMode::Mixed, 4 * kPi * kPi * 3);
    light(LightMode::Baked, 4 * kPi * kPi * 7);
    const EntityId ambient = w.create();
    w.add<Transform>(ambient);
    *w.add<AmbientLight>(ambient) = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFF000000u, kPi * 100};

    BakeScene s;
    std::string error;
    CHECK(collectBakeScene(w, {.origin = origin}, s, &error));
    CHECK(s.desc.instances.size() == 3 && s.entities.size() == 3 && s.roles.size() == 3 && s.meshes.size() == 3);
    CHECK(s.desc.meshes.size() == 1);  // the cube once
    CHECK(s.notes.size() == 1);        // the missing mesh
    for (const std::string& n : s.notes) std::printf("  note: %s\n", n.c_str());
    (void)broken;
    for (size_t i = 0; i < s.entities.size(); ++i) {
        const RayInstance& in = s.desc.instances[i];
        const RayMaterial& m = s.desc.materials[in.materials.at(0)];
        CHECK(s.meshes[i] == static_cast<uint64_t>(BuiltinMesh::Cube));
        CHECK(in.castsShadows == (s.entities[i] != small));
        if (s.entities[i] == wall) {
            CHECK(s.roles[i].lightmap && near(in.objectToWorld.m[3][0], 2, 1e-5f) && near(in.objectToWorld.m[1][1], 3, 1e-5f));
            CHECK(near(m.baseColor.x, 1, 1e-3f));
        } else if (s.entities[i] == small) {
            CHECK(!s.roles[i].lightmap && s.roles[i].contributes);
            CHECK(near(m.baseColor.x, srgbToLinear(0.5f), 1e-3f) && m.baseColor.y == 0 && m.baseColor.z == 0);  // times the tint
            CHECK(near(m.emission.x, 30, 1e-3f) && near(m.emission.z, 10, 1e-3f));
        } else {
            CHECK(s.entities[i] == red && m.baseTexture == 0 && s.desc.textures.size() == 1);
            const RayTexture& t = s.desc.textures.at(0);
            CHECK(t.width == 4 && t.height == 4 && t.rgba.size() == 64 && t.rgba[0] == 255 && t.rgba[1] == 0 && t.rgba[2] == 0);
        }
    }
    MeshData cube;
    CHECK(builtinMesh(static_cast<uint64_t>(BuiltinMesh::Cube), cube));
    CHECK(s.desc.meshes[0].positions.size() == cube.vertices.size() && s.desc.meshes[0].indices == cube.indices);
    CHECK(s.desc.lights.size() == 2 && s.lightEntities.size() == 2 && s.lightEntities[0] == mixed);
    CHECK(near(s.desc.lights[0].color.x, 3, 1e-3f) && !s.desc.lights[0].direct);
    CHECK(near(s.desc.lights[1].color.x, 7, 1e-3f) && s.desc.lights[1].direct && near(s.desc.lights[1].position.y, 5, 1e-5f));
    CHECK(near(s.desc.sky.up.x, 100, 1e-2f) && s.desc.sky.down.x == 0);
    CHECK(collectBakeScene(w, {.origin = origin, .range = 20, .sky = RaySky{{1, 1, 1}, {2, 2, 2}, {3, 3, 3}}}, s, &error));
    CHECK(s.desc.instances.size() == 2 && s.desc.sky.horizon.x == 2);  // the red one is 90 m away
    CHECK(lightFolderOf("Assets/Maps/Overworld.map").generic_string() == "Assets/Maps/Overworld.light");
}

void testFoliage() {
    std::printf("foliage\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    auto plants = std::make_shared<FoliageAsset>();
    plants->instances = {{{1, 0, 0}, 0, 1}, {{0, 0, 2}, kPi / 2, 3}};
    AssetManager::instance().put<FoliageAsset>(kPlants, plants);
    const EntityId e = w.create();
    w.add<Transform>(e)->position = {10, 0, 0};
    auto* f = w.add<Foliage>(e);
    f->instances = kPlants;
    f->mesh = static_cast<uint64_t>(BuiltinMesh::Cube);
    BakeScene s;
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.empty());  // not Static
    w.add(reg.idOf(kStaticName), e);
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.size() == 2 && s.desc.meshes.size() == 1);
    CHECK(near(s.desc.instances[0].objectToWorld.m[3][0], 11, 1e-5f) && near(s.desc.instances[1].objectToWorld.m[3][2], 2, 1e-5f));
    CHECK(near(s.desc.instances[1].objectToWorld.m[1][1], 3, 1e-5f) && s.entities[1] == e);
}

void putTerrain() {
    auto data = std::make_shared<TerrainData>();
    data->create(257, 256.0f, 4.0f);
    data->holes()[static_cast<size_t>(100) * 257 + 100] = 1;
    TerrainStore::instance().put(kTerrain, data);
    auto material = std::make_shared<TerrainMaterial>();
    TerrainLayer layer;
    layer.color = 0xFF000080u | 0x00008000u;  // red and green alike
    material->layers = {layer};
    TerrainStore::instance().putMaterial(kTerrain + 1, material);
}

void testTerrain() {
    std::printf("terrains\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    const EntityId e = w.create();
    w.add<Transform>(e)->position = {-128, 1, -128};
    auto* t = w.add<Terrain>(e);
    t->data = kTerrain;
    t->material = kTerrain + 1;
    BakeScene s;
    CHECK(collectBakeScene(w, {.groundCell = 1.0f}, s));
    CHECK(s.desc.instances.size() == 1 && s.meshes.at(0) == 0 && s.entities.at(0) == e);
    CHECK(s.desc.meshes.at(0).indices.size() == size_t{256 * 256 - 4} * 6);  // four cells touch the hole
    CHECK(s.desc.textures.size() == 1 && s.desc.textures[0].rgba[0] == 0x80 && s.desc.textures[0].rgba[2] == 0);
    RaySceneData data;
    CHECK(buildRayScene(s.desc, {}, data));
    CHECK(near(traceNearest(data, {10, 50, 3}, {0, -1, 0}).t, 45.0f, 1e-3f));  // 1 + 4 m high
    CHECK(traceNearest(data, {-28, 50, -28}, {0, -1, 0}).t < 0);               // through the hole
    CHECK(dot(s.desc.meshes[0].normals[0], {0, 1, 0}) > 0.99f);
    CHECK(collectBakeScene(w, {.groundCell = 2.0f}, s) && s.desc.meshes.at(0).positions.size() == size_t{129} * 129);
    CHECK(collectBakeScene(w, {.range = 10, .groundCell = 1.0f}, s) && s.desc.meshes.at(0).positions.size() < 30 * 30);
    w.add<LightBaking>(e)->mode = static_cast<uint32_t>(LightBakingMode::Excluded);
    CHECK(collectBakeScene(w, {}, s) && s.desc.instances.empty());
}

// As a running game asks: nothing waits, meshes are prepared later and once.
void testCached() {
    std::printf("with a cache\n");
    ComponentRegistry reg;
    registerAll(reg);
    World w(reg);
    model(w, {4, 0, 0}, {2, 3, 1});
    const EntityId red = model(w, {-4, 0, 0}, {1, 1, 1});
    w.get<Model>(red)->material = kLeaves;
    model(w, {500, 0, 0}, {1, 1, 1});
    const EntityId e = w.create();
    w.add<Transform>(e)->position = {-128, -4, -128};
    auto* t = w.add<Terrain>(e);
    t->data = kTerrain;
    t->material = kTerrain + 1;
    BakeSceneCache cache(true);
    BakeSceneSettings settings{.range = 60, .groundCell = 1.0f, .cache = &cache};
    BakeScene s, plain;
    CHECK(collectBakeScene(w, {.range = 60, .groundCell = 1.0f}, plain));
    CHECK(collectBakeScene(w, settings, s) && !s.missing && s.stamps.size() == s.desc.instances.size());
    const size_t pieces = s.desc.instances.size() - 2;
    CHECK(pieces == 4);  // 64 m each, around the middle
    finishBakeScene(s, cache);
    CHECK(s.pending.empty() && cache.size() == pieces + 1 && cache.bytes() > 0);
    RaySceneData data, expected;
    std::string error;
    CHECK(buildRayScene(s.desc, {}, data, &error) && buildRayScene(plain.desc, {}, expected, &error));
    for (int i = 0; i < 400; ++i) {
        const Vec3 from{static_cast<float>(i % 20) * 5 - 47.7f, 30, static_cast<float>(i / 20) * 5 - 47.3f};
        const float a = traceNearest(data, from, {0.1f, -1, 0.05f}).t, b = traceNearest(expected, from, {0.1f, -1, 0.05f}).t;
        CHECK(near(a, b, 1e-3f));
    }
    const std::vector<uint64_t> stamps = s.stamps;
    BakeScene again;
    CHECK(collectBakeScene(w, settings, again) && again.stamps == stamps);
    for (const BakeScene::Pending& p : again.pending) CHECK(cache.has(p.key));
    finishBakeScene(again, cache);
    CHECK(again.desc.meshes[0].prepared == s.desc.meshes[0].prepared);

    // one prefab alone, turned, and everything but it
    const BakeBox box{{4, 1.5f, 0}, quatFromYawPitchRoll(kPi, 0, 0), {1.1f, 1.6f, 0.6f}};
    CHECK(collectBakeScene(w, {.only = box}, s) && s.desc.instances.size() == 1 && near(s.desc.instances[0].objectToWorld.m[3][0], 4, 1e-5f));
    CHECK(collectBakeScene(w, {.without = {box}}, s) && s.desc.instances.size() == 3);
}

// A lamp over a floor and the sun on a wall, in lumens and lux: the numbers of the renderer.
int testBake(bool must) {
    std::printf("gpu\n");
    render::AppWindowSettings ws;
    ws.title = "lightbaking_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    render::AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    {
        ComponentRegistry reg;
        registerAll(reg);
        World w(reg);
        const EntityId ground = w.create();  // a terrain as the floor: 5 m high, half of the red and green reflected
        w.add<Transform>(ground)->position = {-128, 1, -128};
        auto* t = w.add<Terrain>(ground);
        t->data = kTerrain;
        t->material = kTerrain + 1;
        const EntityId sun = w.create();
        w.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0, -kPi / 2, 0);  // straight down
        auto* d = w.add<DirectionalLight>(sun);
        d->color = 0xFFFFFFFFu;
        d->intensity = kPi * 1000;
        d->mode = static_cast<uint32_t>(LightMode::Mixed);
        BakeScene s;
        CHECK(collectBakeScene(w, {}, s, &error));
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        CHECK(tracer != nullptr);
        RaySceneData data;
        CHECK(buildRayScene(s.desc, {.trees = !tracer || tracer->needsTrees()}, data, &error));
        if (tracer) {
            auto scene = tracer->createScene(std::move(data), &error);
            auto job = tracer->createJob(scene,
                                         {{{0, 6, 0}, Receiver::Kind::Surface, {0, -1, 0}, 1}, {{0, 5, 0}, Receiver::Kind::Surface, {0, 1, 0}, 2}, {{0, 6, 0}, Receiver::Kind::Probe, {}, 3}},
                                         {.samples = 1024}, &error);
            CHECK(job != nullptr);
            if (job) {
                job->finish();
                const auto r = job->results();
                const float expected = 1000 * srgbToLinear(128.0f / 255);
                std::printf("  below: %.1f %.1f %.1f, on paper %.1f\n", r[0].light.x, r[0].light.y, r[0].light.z, expected);
                CHECK(near(r[0].light.x, expected, expected * 0.03f) && r[0].light.z < 1.0f);
                CHECK(r[1].light.x == 0.0f);  // Mixed: the light of the sun itself is drawn live
                // as harmonics: a surface facing down gets it, one facing up nearly nothing
                const render::SurfaceLight l = surfaceLight(r[2]);
                const auto at = [&](float y) { return 0.282095f * l.harmonics[0][0] + 0.488603f * l.harmonics[1][0] * y; };
                std::printf("  as harmonics: facing down %.1f, up %.1f\n", at(-1), at(1));
                CHECK(at(-1) > expected * 0.85f && at(-1) < expected * 1.15f && std::abs(at(1)) < expected * 0.15f);
            }
        }
        app.device().waitIdle();
    }
    testDrawnAlongCurves(app);
    app.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
    const bool gpu = argc > 1 && std::strcmp(argv[1], "--gpu") == 0;
    const std::unique_ptr<Package> terrain = createTerrainPackage();  // it adds the terrains to bakes
    putMaterials();
    putTerrain();
    testCollect();
    testFoliage();
    testTerrain();
    testCached();
    testLiveScene();
    testLiveTerrain();
    testPackageGeometry();
#ifdef __EMSCRIPTEN__
    const char* skip = "1";  // Web builds run their tests in Node.js, which has neither a window nor WebGPU
#else
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
#endif
    if (gpu || !skip || !*skip || *skip == '0')
        if (testBake(gpu) != 0) return 1;
    return me::testing::report("lightbaking_tests");
}
