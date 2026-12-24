// Terrains made while the game runs: ids from recipes, files made on first use and kept, edges of neighbors, the cache's
// limit, and a TerrainWorld around players, anchors and cameras.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/rendering/RenderComponents.h"
#include "me/terrain/GeneratedTerrain.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/terrain/TerrainWorldSystem.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

namespace {

float ground(float x, float z, uint32_t seed) { return 30.0f * std::sin(x * 0.011f + static_cast<float>(seed)) + 12.0f * std::cos(z * 0.017f); }

class Waves final : public TerrainGenerator {
public:
    const char* type() const override { return "test.waves"; }
    const char* displayName() const override { return "Waves"; }
    const char* assetExtension() const override { return ".waves"; }
    bool generate(const TerrainGeneratorRequest& r, TerrainGeneratorResult& out) override {
        ++calls;
        if (r.seed == 666) {
            out.error = "this seed does not work";
            return false;
        }
        if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay.load()));
        const float cell = r.size / static_cast<float>(r.resolution - 1);
        out.heights.resize(size_t{r.resolution} * r.resolution);
        for (uint32_t z = 0; z < r.resolution; ++z)
            for (uint32_t x = 0; x < r.resolution; ++x)
                out.heights[size_t{z} * r.resolution + x] = ground(r.origin.x + static_cast<float>(x) * cell, r.origin.z + static_cast<float>(z) * cell, r.seed);
        return true;
    }
    std::atomic<int> calls{0}, delay{0};
};

class Host final : public WorldHost {
public:
    Host(const ComponentRegistry& registry, bool server) : world(registry), server_(server) {
        if (!server) world.useLocalIdRange();
        system = std::make_unique<TerrainWorldSystem>(*this);
    }
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return server_; }
    double hostTime() const override { return 0.0; }
    bool hostPaused() const override { return false; }
    bool hostTransform(EntityId e, Transform& out) const override {
        const auto* t = world.get<Transform>(e);
        if (t) out = *t;
        return t != nullptr;
    }
    PhysicsWorld* hostPhysics() const override { return nullptr; }
    void hostPlayers(std::vector<Vec3>& out) const override { out.insert(out.end(), players.begin(), players.end()); }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule_; }
    // Ticks until everything wanted is there.
    void settle() {
        for (int i = 0; i < 4000; ++i) {
            system->update(world, 0.016f);
            const TerrainWorldSystem::Stats s = system->stats();
            if (s.making + s.waiting == 0) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(false);
    }

    World world;
    std::vector<Vec3> players;
    std::unique_ptr<TerrainWorldSystem> system;

private:
    bool server_;
    SystemSchedule schedule_;
};

struct ServerOnly {  // (me.netcode's marker)
    uint8_t reserved = 0;
};
struct Plants {  // a component of another package that terrains get
    float amount = 0.0f;
};

}  // namespace

void testGeneratedTerrains(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    const fs::path root = dir / "generated-project", cache = dir / "generated-cache";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::remove_all(cache, ec);
    fs::create_directories(root / "Assets");
    const fs::path source = root / "Assets" / "hills.waves";
    const auto write = [&](const char* text) { std::ofstream(source, std::ios::binary) << text; };
    write("hills");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    GeneratedAssets& generated = GeneratedAssets::instance();
    generated.setFolder(cache);
    Waves waves;
    TerrainGenerators::instance().add(&waves);
    TerrainStore& store = TerrainStore::instance();
    store.setEditing(false);

    TerrainRecipe recipe;
    recipe.generator = "test.waves";
    recipe.source = assets.ensure(source);
    recipe.size = 256.0f;
    recipe.resolution = 257;
    recipe.minHeight = -100.0f;
    recipe.maxHeight = 100.0f;

    std::printf("generated terrains: recipes\n");
    const uint64_t first = generatedTerrain(recipe, &error);
    CHECK(first != 0 && error.empty() && waves.calls == 0);
    CHECK(generatedTerrain(recipe) == first);
    forgetGeneratedTerrain(first);  // still one user
    CHECK(assets.find(first) && assets.find(first)->type == AssetType::Terrain);
    TerrainRecipe other = recipe;
    other.seed = 2;
    const uint64_t seeded = generatedTerrain(other);
    other = recipe;
    other.origin.x = 256.0f;
    const uint64_t east = generatedTerrain(other);
    CHECK(seeded && east && seeded != first && east != first && east != seeded);
    other = recipe;
    other.origin.x = -0.0f;
    CHECK(generatedTerrain(other) == first);
    forgetGeneratedTerrain(first);
    other.generator = "nobody";
    CHECK(generatedTerrain(other, &error) == 0 && !error.empty());
    other = recipe;
    other.source = 12345;
    CHECK(generatedTerrain(other, &error) == 0);
    // what is known before anything was made
    TerrainInfo info = store.info(first);
    CHECK(info.resolution == 257 && info.size == 256.0f && info.minHeight == -100.0f && info.maxHeight == 100.0f && info.lods == 2 && waves.calls == 0);

    std::printf("generated terrains: files\n");
    const std::shared_ptr<TerrainData> a = store.data(first);  // like any terrain
    CHECK(a && a->resolution() == 257 && waves.calls == 1);
    CHECK(std::abs(a->heightAt(40, 90) - ground(40, 90, 1)) < 0.003f);
    const std::shared_ptr<TerrainData> b = store.data(east);
    bool same = true;
    for (int z = 0; z < 257; ++z) same &= a->heightAt(256, z) == b->heightAt(0, z);
    CHECK(same);  // bit for bit
    HeightFieldCollision hf;
    CHECK(readHeightFieldCollision(assets.importedPath(first, ".hcol"), hf, &error) && hf.samples == 257);
    same = true;
    for (int z = 0; z < 257; ++z)
        for (int x = 0; x < 257; ++x) same &= hf.heights[static_cast<size_t>(z) * 257 + static_cast<size_t>(x)] == a->heightAt(x, z);
    CHECK(same);  // collision and drawing
    const std::shared_ptr<const TerrainData> coarse = store.lod(first, 1, true);
    CHECK(coarse && coarse->resolution() == 129 && coarse->heightAt(20, 45) == a->heightAt(40, 90) && waves.calls == 2);
    CHECK(!fs::exists(root / "Library" / "Imported") || fs::is_empty(root / "Library" / "Imported"));  // nothing in the project
    // several ask for one at a time: made once
    waves.delay = 20;
    {
        std::vector<std::thread> threads;
        std::atomic<int> made{0};
        for (int i = 0; i < 6; ++i) threads.emplace_back([&] { made += makeGeneratedTerrain(seeded) ? 1 : 0; });
        for (std::thread& t : threads) t.join();
        CHECK(made == 6);
    }
    waves.delay = 0;
    CHECK(waves.calls == 3);
    // forgotten and asked for again: read, not made
    forgetGeneratedTerrain(seeded);
    CHECK(!assets.find(seeded) && !makeGeneratedTerrain(seeded, &error));
    other = recipe;
    other.seed = 2;
    CHECK(generatedTerrain(other) == seeded && makeGeneratedTerrain(seeded) && waves.calls == 3);
    // a file that is gone comes back
    fs::remove(assets.importedPath(seeded, ".hcol"), ec);
    CHECK(makeGeneratedTerrain(seeded) && fs::exists(assets.importedPath(seeded, ".hcol")) && waves.calls == 4);
    // one that cannot be made says so, and is not tried every frame
    other.seed = 666;
    const uint64_t broken = generatedTerrain(other);
    error.clear();
    CHECK(broken && !makeGeneratedTerrain(broken, &error) && error == "this seed does not work");
    CHECK(!makeGeneratedTerrain(broken, &error) && !store.data(broken) && waves.calls == 5);
    forgetGeneratedTerrain(broken);
    // other contents of the source are another ground; line endings are not contents
    write("hills\nand valleys\n");
    fs::last_write_time(source, fs::last_write_time(source) + std::chrono::seconds(3), ec);
    const uint64_t changed = generatedTerrain(recipe);
    CHECK(changed && changed != first);
    write("hills\r\nand valleys\r\n");
    fs::last_write_time(source, fs::last_write_time(source) + std::chrono::seconds(6), ec);
    CHECK(generatedTerrain(recipe) == changed);
    forgetGeneratedTerrain(changed);
    forgetGeneratedTerrain(changed);

    std::printf("generated terrains: the cache's limit\n");
    forgetGeneratedTerrain(seeded);
    const auto bytes = [&] {
        uint64_t n = 0;
        for (const auto& f : fs::directory_iterator(cache))
            if (f.is_regular_file()) n += f.file_size();
        return n;
    };
    std::ofstream(cache / "notes.txt") << "not ours";
    const uint64_t all = bytes();
    generated.setLimit(all / 2);
    CHECK(bytes() < all && fs::exists(cache / "notes.txt"));
    CHECK(fs::exists(generated.file(first, ".terrain")) && fs::exists(generated.file(east, ".hcol")));  // in use
    CHECK(!fs::exists(cache / (AssetDatabase::idToString(seeded) + ".terrain")));
    generated.setLimit(0);
    forgetGeneratedTerrain(first);
    forgetGeneratedTerrain(east);
    CHECK(generated.count() == 0);

    std::printf("terrain world\n");
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerRenderComponents(registry);
    registerTerrainComponents(registry);
    registry.add<ServerOnly>("MultiEngine.ServerOnly", {});
    registry.add<Plants>("Test.Plants", {ME_FIELD(Plants, amount, Float, Reliable)});
    registry.finalize();
    addTerrainWorldPart("Test.Plants");
    {
        Host server(registry, true);
        const EntityId owner = server.world.create();
        server.world.add<Transform>(owner)->position = {0.0f, 5.0f, 0.0f};
        Terrain* look = server.world.add<Terrain>(owner);
        std::strcpy(look->generator, "test.waves");
        look->generatorAsset = recipe.source;
        look->friction = 0.9f;
        TerrainWorld* settings = server.world.add<TerrainWorld>(owner);
        settings->size = 256.0f;
        settings->resolution = 129;
        settings->minHeight = -100.0f;
        settings->maxHeight = 100.0f;
        settings->serverDistance = 300.0f;
        server.world.add<Plants>(owner)->amount = 0.5f;
        server.system->update(server.world, 0.016f);
        CHECK(server.system->stats().terrains == 0 && terrainTiles(server.world).empty());  // nobody is there

        // a player appears: the ground under them is there at once, the rest follows
        waves.delay = 5;
        server.players = {{100.0f, 0.0f, 100.0f}};
        server.system->update(server.world, 0.016f);
        TerrainSample s = sampleTerrain(server.world, {100.0f, 0, 100.0f}, false);
        CHECK(s.found && std::abs(s.height - (ground(100, 100, 1) + 5.0f)) < 0.05f);
        CHECK(server.system->stats().terrains == 1 && server.system->stats().waited == 1);
        server.settle();
        waves.delay = 0;
        CHECK(server.system->stats().waited == 1);
        const uint32_t around = server.system->stats().terrains;
        CHECK(around >= 9 && around <= 16 && terrainTiles(server.world).size() == around);
        const Terrain* made = server.world.get<Terrain>(s.entity);
        CHECK(made->friction == 0.9f && made->generator[0] == 0 && server.world.has(registry.id<ServerOnly>(), s.entity));
        CHECK(server.world.get<Plants>(s.entity) && server.world.get<Plants>(s.entity)->amount == 0.5f);
        // nothing is made while nobody moves
        const int calls = waves.calls;
        for (int i = 0; i < 100; ++i) server.system->update(server.world, 0.016f);
        CHECK(waves.calls == calls);
        // walking: what is far behind goes, and the way back needs no generator
        for (int i = 1; i <= 100; ++i) {
            server.players[0].x = 100.0f + static_cast<float>(i) * 20.0f;
            server.settle();
        }
        CHECK(server.system->stats().waited == 1 && server.system->stats().terrains <= 20);
        CHECK(sampleTerrain(server.world, server.players[0], false).found && !sampleTerrain(server.world, {100.0f, 0, 100.0f}, false).found);
        const int there = waves.calls;
        server.players[0] = {100.0f, 0.0f, 100.0f};
        server.settle();
        CHECK(sampleTerrain(server.world, {100.0f, 0, 100.0f}, false).found && waves.calls == there);

        // an anchor keeps ground where no player is
        const EntityId base = server.world.create();
        server.world.add<Transform>(base)->position = {5000.0f, 0, 5000.0f};
        server.world.add<TerrainAnchor>(base)->radius = 10.0f;
        server.settle();
        CHECK(sampleTerrain(server.world, {5000.0f, 0, 5000.0f}, false).found);
        // far out: a place no float cell should lose
        server.players[0] = {-3.0e6f, 0.0f, 2.0e6f};
        server.settle();
        CHECK(sampleTerrain(server.world, server.players[0], false).found);
        server.players[0] = {100.0f, 0.0f, 100.0f};
        server.settle();

        // another look at once, another seed when it is made; the ground never goes missing meanwhile
        server.world.get<Terrain>(owner)->friction = 0.2f;
        server.system->update(server.world, 0.016f);
        s = sampleTerrain(server.world, {100.0f, 0, 100.0f}, false);
        CHECK(server.world.get<Terrain>(s.entity)->friction == 0.2f);
        waves.delay = 5;
        server.world.get<Terrain>(owner)->generatorSeed = 9;
        bool always = true;
        for (int i = 0; i < 2000; ++i) {
            server.system->update(server.world, 0.016f);
            always &= sampleTerrain(server.world, {100.0f, 0, 100.0f}, false).found;
            const TerrainWorldSystem::Stats now = server.system->stats();
            if (now.making + now.waiting == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        waves.delay = 0;
        CHECK(always && std::abs(sampleTerrain(server.world, {100.0f, 0, 100.0f}, false).height - (ground(100, 100, 9) + 5.0f)) < 0.05f);
        // an edge of the world
        server.world.get<TerrainWorld>(owner)->extent = 256.0f;
        server.players[0] = {250.0f, 0.0f, 0.0f};
        server.settle();
        CHECK(sampleTerrain(server.world, {250.0f, 0, 0}, false).found && !sampleTerrain(server.world, {260.0f, 0, 0}, false).found);
        // a seed that does not work: said once, no endless tries
        server.world.get<Terrain>(owner)->generatorSeed = 666;
        server.settle();
        const int failed = waves.calls;
        for (int i = 0; i < 100; ++i) server.system->update(server.world, 0.016f);
        CHECK(waves.calls == failed && server.system->stats().failed > 0);
        server.world.get<Terrain>(owner)->generatorSeed = 1;
        server.settle();

        // a client next to it: around its camera, with ids of its own, from the same files
        Host client(registry, false);
        const int before = waves.calls;
        const EntityId copy = client.world.create();
        *client.world.add<Transform>(copy) = *server.world.get<Transform>(owner);
        *client.world.add<Terrain>(copy) = *server.world.get<Terrain>(owner);
        *client.world.add<TerrainWorld>(copy) = *server.world.get<TerrainWorld>(owner);
        client.world.get<TerrainWorld>(copy)->clientDistance = 100.0f;
        const EntityId camera = client.world.create();
        client.world.add<Transform>(camera)->position = {50.0f, 20.0f, 50.0f};
        client.world.add<Camera>(camera);
        client.settle();
        const TerrainSample c = sampleTerrain(client.world, {50.0f, 0, 50.0f}, false);
        CHECK(c.found && c.height == sampleTerrain(server.world, {50.0f, 0, 50.0f}, false).height && waves.calls == before);
        CHECK(!client.world.has(registry.id<ServerOnly>(), c.entity) && client.system->stats().waited == 0);
        client.world.destroy(copy);
        client.system->update(client.world, 0.016f);
        CHECK(terrainTiles(client.world).empty() && terrainTiles(server.world).size() > 0);

        // closing while terrains are being made
        waves.delay = 30;
        server.world.get<TerrainWorld>(owner)->extent = 0.0f;
        server.players[0] = {90000.0f, 0.0f, 0.0f};
        server.system->update(server.world, 0.016f);
    }
    waves.delay = 0;
    CHECK(generated.count() == 0);
    removeTerrainWorldPart("Test.Plants");
    TerrainGenerators::instance().remove(&waves);
    store.clear();
    AssetManager::instance().waitIdle();
    TerrainStore::unregisterLoaders();
    setActiveAssets(nullptr);
}
