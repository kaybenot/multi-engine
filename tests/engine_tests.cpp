// Minimal self-contained test runner (no external deps). Run: build/bin/engine_tests
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "NativeDemo.h"
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/net/BitStream.h"
#include "me/net/EnetTransport.h"
#include "me/net/LoopbackTransport.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

using namespace me;

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(cond)) {                                                                \
            ++g_failures;                                                             \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                             \
    } while (0)

// ---------------------------------------------------------------- bitstream

static void testBitStream() {
    BitWriter w;
    w.writeBool(true);
    w.writeBits(5, 3);
    w.writeVarInt(-123456789);
    w.writeVarUInt(0);
    w.writeVarUInt(~uint64_t{0});
    w.writeFloat(3.25f);
    w.writeQuantized(1.234f, -10.0f, 10.0f, 16);
    w.writeString("zażółć gęślą jaźń");
    std::vector<uint8_t> blob{1, 2, 3, 4, 5};
    w.writeBlob(blob);
    BitWriter tail;
    tail.writeBits(0b101, 3);
    tail.writeU32(0xDEADBEEF);
    w.append(tail);

    // A blob written into a separate writer and appended at an odd bit offset must survive.
    {
        BitWriter head, rpc;
        head.writeBits(0b10110, 5);
        rpc.writeU8(24);
        rpc.writeBlob(std::vector<uint8_t>{10, 20, 30, 40});
        rpc.writeBool(true);
        head.append(rpc);
        BitReader hr(head.bytes());
        CHECK(hr.readBits(5) == 0b10110);
        CHECK(hr.readU8() == 24);
        auto rpcBlob = hr.readBlob();
        CHECK(rpcBlob.size() == 4 && rpcBlob[0] == 10 && rpcBlob[3] == 40);
        CHECK(hr.readBool());
        CHECK(hr.ok());
    }

    BitReader r(w.bytes());
    CHECK(r.readBool() == true);
    CHECK(r.readBits(3) == 5);
    CHECK(r.readVarInt() == -123456789);
    CHECK(r.readVarUInt() == 0);
    CHECK(r.readVarUInt() == ~uint64_t{0});
    CHECK(r.readFloat() == 3.25f);
    CHECK(std::abs(r.readQuantized(-10.0f, 10.0f, 16) - 1.234f) < 0.001f);
    CHECK(r.readString() == "zażółć gęślą jaźń");
    auto b = r.readBlob();
    CHECK(b.size() == 5 && b[4] == 5);
    CHECK(r.readBits(3) == 0b101);
    CHECK(r.readU32() == 0xDEADBEEF);
    CHECK(r.ok());
    r.readU32();  // past the end
    CHECK(!r.ok());

    // Garbage must never crash or read out of bounds.
    std::mt19937 rng(1);
    for (int i = 0; i < 2000; ++i) {
        std::vector<uint8_t> junk(rng() % 16);
        for (auto& x : junk) x = static_cast<uint8_t>(rng());
        BitReader jr(junk);
        jr.readVarUInt();
        jr.readString();
        jr.readBlob();
        jr.readU32();
    }
}

// ---------------------------------------------------------------- loopback

static void testLoopbackOrdering() {
    LoopbackNetwork net(42);
    net.setConditions({.latencyMs = 50, .jitterMs = 40, .lossPercent = 20});
    auto client = net.connect();
    double t = 0;
    auto step = [&] {
        t += 0.005;
        net.setTime(t);
    };

    NetEvent ev;
    bool serverConnected = false;
    for (int i = 0; i < 100 && !serverConnected; ++i) {
        step();
        while (net.server().poll(ev))
            if (ev.type == NetEvent::Type::Connected) serverConnected = true;
    }
    CHECK(serverConnected);

    for (uint32_t i = 0; i < 500; ++i) {
        uint8_t data[4];
        std::memcpy(data, &i, 4);
        client->send(1, Channel::Reliable, data);
        client->send(1, Channel::Unreliable, data);
        step();
    }
    std::vector<uint32_t> reliable, unreliable;
    for (int i = 0; i < 2000; ++i) {
        step();
        while (net.server().poll(ev)) {
            if (ev.type != NetEvent::Type::Message) continue;
            uint32_t v;
            std::memcpy(&v, ev.data.data(), 4);
            (ev.channel == Channel::Reliable ? reliable : unreliable).push_back(v);
        }
    }
    CHECK(reliable.size() == 500);
    bool ordered = true;
    for (size_t i = 0; i < reliable.size(); ++i) ordered &= reliable[i] == i;
    CHECK(ordered);
    CHECK(unreliable.size() > 300 && unreliable.size() < 480);  // ~20% lost
}

// ---------------------------------------------------------------- replication

namespace {
struct Score {
    int32_t value = 0;
    float ratio = 0;
};
struct Secret {
    uint32_t code = 0;
};
struct HealthT {
    int32_t hp = 0;
};
struct Mover {
    Vec3 velocity;
};

struct TestState {
    bool moving = true;
    int npcs = 300;
    float area = 800;
    int rpcsReceived = 0;
    std::vector<std::vector<uint8_t>> pongs;  // payloads clients received
    std::unordered_map<ClientId, EntityId> players;
};

class TestServer : public IServerListener {
public:
    TestServer(ServerHost& h, TestState& s) : h_(h), s_(s) {}
    void onStart() override {
        World& w = h_.world();
        std::uniform_real_distribution<float> d(-s_.area / 2, s_.area / 2), v(-5, 5);
        for (int i = 0; i < s_.npcs; ++i) {
            EntityId e = w.create();
            w.add<Transform>(e)->position = {d(rng_), 0, d(rng_)};
            w.add<HealthT>(e)->hp = 100;
            w.add<Score>(e);
            w.add<Mover>(e)->velocity = {v(rng_), 0, v(rng_)};
        }
        // A "global" entity without Transform: every client must see it.
        global_ = w.create();
        w.add<Score>(global_)->value = 777;
    }
    void onClientConnected(ClientId c) override {
        World& w = h_.world();
        EntityId e = w.create();
        w.add<Transform>(e)->position = {-s_.area / 2 + 10.0f * c, 0, 0};
        w.add<HealthT>(e)->hp = 1000;
        w.add<Secret>(e)->code = c * 1000 + 7;
        w.add<Mover>(e)->velocity = {40, 0, 3};  // walks across the map => AOI enter/leave
        w.setOwner(e, c);
        h_.setViewer(c, e);
        s_.players[c] = e;
    }
    void onClientDisconnected(ClientId c) override {
        h_.world().destroy(s_.players[c]);
        s_.players.erase(c);
    }
    void onRpc(ClientId from, RpcId, std::span<const uint8_t> p) override {
        if (p.size() == 1 && p[0] == 42) {
            ++s_.rpcsReceived;
            // Reply (queued now, sent after this tick's replication records => odd bit offset).
            std::vector<uint8_t> pong{7, 0, 255, 1, 2, 3, 99};
            h_.sendRpc(from, fnv1a32("T.Pong"), pong);
            h_.broadcastRpc(fnv1a32("T.Pong"), pong, /*reliable*/ false);
        }
    }
    void onTick(float dt) override {
        if (!s_.moving) return;
        World& w = h_.world();
        std::uniform_int_distribution<int> roll(0, 99);
        for (EntityId e : w.entitiesWith(w.registry().id<Mover>())) {
            auto* t = w.get<Transform>(e);
            auto* m = w.get<Mover>(e);
            t->position = t->position + m->velocity * dt;
            if (std::abs(t->position.x) > s_.area / 2) m->velocity.x = -m->velocity.x;
            if (std::abs(t->position.z) > s_.area / 2) m->velocity.z = -m->velocity.z;
            t->yaw = std::atan2(m->velocity.x, m->velocity.z);
            if (auto* sc = w.get<Score>(e); sc && roll(rng_) < 10) {
                sc->value += 1;
                sc->ratio = sc->value * 0.5f;
            }
            if (auto* hp = w.get<HealthT>(e); hp && roll(rng_) < 5) hp->hp -= 1;
        }
        // Structural changes while replicating: add/remove a component now and then.
        if (roll(rng_) < 20) {
            auto& list = w.entitiesWith(w.registry().id<Mover>());
            EntityId e = list[rng_() % list.size()];
            if (w.get<Secret>(e) == nullptr && w.owner(e) == kNoClient) {
                if (w.get<Score>(e)) w.remove(w.registry().id<Score>(), e);
                else w.add<Score>(e)->value = 5;
            }
        }
    }

private:
    ServerHost& h_;
    TestState& s_;
    std::mt19937 rng_{3};
    EntityId global_ = 0;
};

class TestModule : public IGameModule {
public:
    explicit TestModule(TestState& s, bool alteredSchema = false) : s_(s), altered_(alteredSchema) {}
    const char* name() const override { return "test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry& r) override {
        c.add<Score>("T.Score", {ME_FIELD(Score, value, Int, Unreliable), ME_FIELD(Score, ratio, Float, Unreliable)});
        c.add<Secret>("T.Secret", {ME_FIELD(Secret, code, UInt, OwnerOnly)});
        FieldDesc hp = ME_FIELD(HealthT, hp, Int, Reliable);
        if (altered_) hp.mode = SyncMode::Unreliable;  // "client built from different code"
        c.add<HealthT>("T.Health", {hp});
        c.add<Mover>("T.Mover", {});
        r.add("T.Ping", RpcDirection::ToServer);
        r.add("T.Pong", RpcDirection::ToClient);
        return true;
    }
    std::unique_ptr<IServerListener> createServerListener(ServerHost& h) override {
        return std::make_unique<TestServer>(h, s_);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override {
        struct Listener : IClientListener {
            TestState& s;
            explicit Listener(TestState& st) : s(st) {}
            void onRpc(RpcId id, std::span<const uint8_t> p) override {
                if (id == fnv1a32("T.Pong")) s.pongs.emplace_back(p.begin(), p.end());
            }
        };
        return std::make_unique<Listener>(s_);
    }

private:
    TestState& s_;
    bool altered_;
};
}  // namespace

// The core guarantee: whatever the network does (loss, jitter, reordering), once the server
// state stops changing every client converges to exactly what it is allowed to see.
static void testReplicationConverges() {
    TestState state;
    TestModule module(state);
    PlaySettings ps;
    ps.clientCount = 3;
    ps.network = {.latencyMs = 80, .jitterMs = 40, .lossPercent = 15};
    ps.server.interestRadius = 150;
    ps.server.snapshotBudgetBytes = 600;  // small budget => exercises prioritization/starvation
    PlaySession session(module, ps);
    CHECK(session.start());

    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 60 * 20; ++i) {
        session.update(dt);
        if (i == 60 * 10) session.client(1).sendRpc(fnv1a32("T.Ping"), std::vector<uint8_t>{42});
        if (i == 60 * 12) session.addClient();  // late join
    }
    state.moving = false;
    for (int i = 0; i < 60 * 4; ++i) session.update(dt);

    ServerHost& server = session.server();
    World& sw = server.world();
    CHECK(server.clients().size() == 4);
    CHECK(state.rpcsReceived == 1);
    // 1 reliable reply to the sender + up to 3 unreliable broadcasts (some may be lost).
    CHECK(state.pongs.size() >= 2);
    bool pongsIntact = true;
    for (auto& p : state.pongs) pongsIntact &= p == std::vector<uint8_t>{7, 0, 255, 1, 2, 3, 99};
    CHECK(pongsIntact);
    CHECK(server.stats().snapshotsTruncated > 0);

    for (int ci = 0; ci < session.clientCount(); ++ci) {
        ClientHost& client = session.client(ci);
        World& cw = client.world();
        CHECK(client.connected());
        size_t knownOnServer = 0, mismatches = 0;
        sw.forEachEntity([&](EntityId e) {
            bool known = server.knows(client.id(), e);
            if (!known) {
                if (cw.alive(e)) ++mismatches;  // client must not keep stale entities
                return;
            }
            ++knownOnServer;
            if (!cw.alive(e)) {
                ++mismatches;
                return;
            }
            if (auto* st = sw.get<Transform>(e)) {
                auto* ct = cw.get<Transform>(e);
                if (!ct || std::sqrt(distanceSq(st->position, ct->position)) > 0.01f || std::abs(st->yaw - ct->yaw) > 0.01f)
                    ++mismatches;
            }
            if (auto* s = sw.get<Score>(e)) {
                auto* c = cw.get<Score>(e);
                if (!c || c->value != s->value || c->ratio != s->ratio) ++mismatches;
            } else if (cw.get<Score>(e)) {
                ++mismatches;  // removed on server => removed on client
            }
            if (auto* s = sw.get<HealthT>(e)) {
                auto* c = cw.get<HealthT>(e);
                if (!c || c->hp != s->hp) ++mismatches;
            }
            if (auto* s = sw.get<Secret>(e)) {
                auto* c = cw.get<Secret>(e);
                bool owner = sw.owner(e) == client.id();
                if (!c || (owner ? c->code != s->code : c->code != 0)) ++mismatches;  // never leaked
            }
        });
        std::printf("  client %d: sees %zu entities, %zu mismatches, %llu snapshots applied, %llu discarded\n", ci,
                    knownOnServer, mismatches, (unsigned long long)client.stats().snapshotsApplied,
                    (unsigned long long)client.stats().snapshotsDiscarded);
        CHECK(knownOnServer > 5);
        CHECK(knownOnServer < sw.entityCount());  // interest management actually filters
        CHECK(mismatches == 0);
        CHECK(cw.entityCount() == knownOnServer);
    }
    session.removeClient(0);
    for (int i = 0; i < 60; ++i) session.update(dt);
    CHECK(server.clients().size() == 3);
}

static void testSchemaMismatchIsRejected() {
    TestState s1, s2;
    TestModule good(s1), bad(s2, /*alteredSchema*/ true);

    ComponentRegistry cGood, cBad;
    RpcRegistry rGood, rBad;
    registerBuiltins(cGood);
    registerBuiltins(cBad);
    good.registerTypes(cGood, rGood);
    bad.registerTypes(cBad, rBad);
    cGood.finalize();
    cBad.finalize();
    CHECK(cGood.schemaHash() != cBad.schemaHash());

    LoopbackNetwork net;
    ServerHost server(net.server(), cGood, rGood);
    ClientHost client(net.connect(), cBad, rBad);
    setLogLevel(LogLevel::Error);
    auto prev = logLevel();
    setLogSink([](LogLevel, std::string_view) {});
    double t = 0;
    for (int i = 0; i < 100; ++i) {
        t += 0.016;
        net.setTime(t);
        server.tick();
        client.update(0.016f);
    }
    setLogSink(nullptr);
    setLogLevel(prev);
    CHECK(!client.connected());
    CHECK(client.closed());
    CHECK(server.clients().empty());
}

static void testNativeDemoGameplay() {
    demo::NativeDemoModule module({.npcCount = 400, .areaSize = 400.0f});
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 60, .jitterMs = 10, .lossPercent = 5};
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int i = 0; i < 60 * 30; ++i) session.update(1.0f / 60.0f);
    for (int i = 0; i < 2; ++i) {
        auto& st = module.clientStats()[i];
        std::printf("  demo client %d: %zu entities, %u attacks, %u damage events, %u health updates, %u gold\n", i,
                    st.knownEntities, st.abilitiesSent, st.damageEvents, st.healthUpdates, st.gold);
        CHECK(st.self != kInvalidEntity);
        CHECK(st.abilitiesSent > 5);
        CHECK(st.damageEvents > 0);
        CHECK(st.healthUpdates > 0);
    }
    Transform t;
    CHECK(session.client(0).sampleTransform(module.clientStats()[0].self, t));
}

// The same game over real UDP sockets (ENet on localhost): what the game server and client use.
static void testEnetGameplay() {
    demo::NativeDemoModule module({.npcCount = 60, .areaSize = 100.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();

    std::string error;
    EnetServerSettings net{.port = 47391, .maxClients = 8, .bindAddress = "127.0.0.1"};
    auto serverTransport = listenEnet(net, &error);
    CHECK(serverTransport != nullptr);
    if (!serverTransport) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    ServerHost server(*serverTransport, components, rpcs);
    server.setListener(module.createServerListener(server));
    server.start();

    std::vector<std::unique_ptr<ClientHost>> clients;
    for (int i = 0; i < 2; ++i) {
        auto t = connectEnet("127.0.0.1", net.port, &error);
        CHECK(t != nullptr);
        if (!t) return;
        clients.push_back(std::make_unique<ClientHost>(std::move(t), components, rpcs));
        clients.back()->setListener(module.createClientListener(*clients.back(), i));
    }
    // ~4 seconds of real time: 20 Hz server, 60 Hz clients.
    const float dt = 1.0f / 60.0f;
    for (int frame = 0; frame < 240; ++frame) {
        if (frame % 3 == 0) server.tick();
        for (auto& c : clients) c->update(dt);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    CHECK(server.clients().size() == 2);
    for (int i = 0; i < 2; ++i) {
        CHECK(clients[i]->connected());
        auto& st = module.clientStats()[i];
        std::printf("  udp client %d: player %u, sees %zu entities, %u attacks\n", i, clients[i]->id(), clients[i]->world().entityCount(),
                    st.abilitiesSent);
        CHECK(clients[i]->world().entityCount() > 5);
        CHECK(st.self != kInvalidEntity);
    }
    // A second server cannot take the same port.
    CHECK(listenEnet(net, &error) == nullptr);
    clients.clear();  // disconnect: the server notices
    for (int i = 0; i < 30; ++i) {
        server.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(server.clients().empty());
}


// ---------------------------------------------------------------- assets & scenes

static void testScenesAndAssets() {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "me_test_project";
    fs::remove_all(root);
    fs::create_directories(root / "Assets" / "Models");
    {
        std::ofstream(root / "Assets" / "Models" / "rock.obj") << "v 0 0 0\n";
        std::ofstream(root / "Assets" / "notes.txt") << "hi";
    }

    // Asset ids are created once and survive a rescan and a rename.
    AssetDatabase db;
    CHECK(db.open(root));
    const AssetInfo* rock = db.findByPath(root / "Assets" / "Models" / "rock.obj");
    CHECK(rock && rock->type == AssetType::Model);
    AssetId rockId = rock ? rock->id : 0;
    CHECK(fs::exists(root / "Assets" / "Models" / "rock.obj.meta"));
    db.refresh();
    CHECK(db.findByPath(root / "Assets" / "Models" / "rock.obj")->id == rockId);
    CHECK(db.move(root / "Assets" / "Models" / "rock.obj", root / "Assets" / "Models" / "boulder.obj"));
    CHECK(db.find(rockId) && db.find(rockId)->path.filename() == "boulder.obj");

    // Defaults: a freshly added Transform has scale 1, not 0.
    ComponentRegistry reg;
    registerBuiltins(reg);
    struct Stats {
        int32_t hp = 50;
        float speed = 2.5f;
        uint64_t loot = 0;
        char title[16] = {};
    };
    reg.add<Stats>("T.Stats", {ME_FIELD(Stats, hp, Int, Reliable), ME_FIELD(Stats, speed, Float, Unreliable),
                               ME_FIELD(Stats, loot, Asset, Reliable), ME_FIELD(Stats, title, String, Reliable)});
    reg.finalize();
    World world(reg);
    EntityId e = world.create();
    auto* t = world.add<Transform>(e);
    CHECK(t->scale.x == 1.0f && t->scale.y == 1.0f);
    t->position = {1, 2, 3};
    t->pitch = 0.5f;
    auto* st = world.add<Stats>(e);
    CHECK(st->hp == 50 && st->speed == 2.5f);
    st->hp = 7;
    st->loot = rockId;
    std::strcpy(st->title, "zażółć");
    std::strcpy(world.add<Name>(e)->text, "Goblin");

    // Round trip through JSON (by names), including a field that no longer exists.
    nlohmann::json saved = scene::saveWorld(world);
    saved["entities"][0]["components"]["T.Stats"]["removedField"] = 1;
    saved["entities"][0]["components"]["T.Gone"] = nlohmann::json::object();
    World loaded(reg);
    std::vector<EntityId> created;
    std::vector<std::string> warnings;
    CHECK(scene::loadWorld(loaded, saved, &created, &warnings));
    CHECK(created.size() == 1);
    CHECK(warnings.size() == 2);
    if (!created.empty()) {
        auto* lt = loaded.get<Transform>(created[0]);
        auto* ls = loaded.get<Stats>(created[0]);
        CHECK(lt && lt->position.y == 2.0f && lt->pitch == 0.5f && lt->scale.z == 1.0f);
        CHECK(ls && ls->hp == 7 && ls->loot == rockId && std::string(ls->title) == "zażółć");
        CHECK(loaded.get<Name>(created[0]) && std::string(loaded.get<Name>(created[0])->text) == "Goblin");
    }

    // Stable ids (editor undo / scene files): stored ids are kept, entities without one get free ids.
    {
        World a(reg);
        EntityId e7 = 7, e3 = 3;
        a.createWithId(e7);
        a.createWithId(e3);
        std::strcpy(a.add<Name>(e7)->text, "seven");
        nlohmann::json withIds = scene::saveWorld(a, true);
        withIds["entities"].push_back(nlohmann::json{{"components", {{"MultiEngine.Name", {{"text", "new"}}}}}});
        World b(reg);
        std::vector<EntityId> made;
        CHECK(scene::loadWorld(b, withIds, &made, nullptr, true));
        CHECK(made.size() == 3 && b.alive(3) && b.alive(7) && std::string(b.get<Name>(7)->text) == "seven");
        CHECK(made.size() == 3 && made[2] != 3 && made[2] != 7);
        World c(reg);
        made.clear();
        CHECK(scene::loadWorld(c, withIds, &made));  // ids ignored
        CHECK(made.size() == 3 && made[0] == 1 && made[1] == 2);
    }

    // Prefabs: instantiate at a position.
    nlohmann::json prefab = {{"version", 1}, {"entities", nlohmann::json::array({scene::saveEntity(world, e)})}};
    CHECK(scene::writeJson(root / "Assets" / "Goblin.prefab", prefab));
    db.refresh();
    const AssetInfo* goblin = db.findByPath(root / "Assets" / "Goblin.prefab");
    CHECK(goblin && goblin->type == AssetType::Prefab);
    if (goblin) {
        EntityId g = scene::instantiatePrefab(loaded, db, goblin->id, {10, 0, -4}, 1.0f);
        CHECK(g != kInvalidEntity && loaded.get<Transform>(g)->position.x == 10.0f && loaded.get<Stats>(g)->hp == 7);
    }

    // Mesh files.
    MeshData cube = makeCubeMesh(), back;
    CHECK(writeMesh(db.importedPath(rockId, ".mesh"), cube));
    CHECK(readMesh(db.importedPath(rockId, ".mesh"), back));
    CHECK(back.vertices.size() == 24 && back.indices.size() == 36 && back.boundsMax.y == 1.0f);

    // Asset ids and strings replicate like any other field.
    {
        LoopbackNetwork net;
        RpcRegistry rpcs;
        ServerHost server(net.server(), reg, rpcs);
        ClientHost client(net.connect(), reg, rpcs);
        EntityId se = server.world().create();
        auto* s = server.world().add<Stats>(se);
        s->loot = 0x1234567890abcdefull;
        std::strcpy(s->title, "Łucznik");
        double time = 0;
        for (int i = 0; i < 30; ++i) {
            time += 0.05;
            net.setTime(time);
            server.tick();
            client.update(0.05f);
        }
        auto* cs = client.world().get<Stats>(se);
        CHECK(cs && cs->loot == 0x1234567890abcdefull && std::string(cs->title) == "Łucznik");
    }
    fs::remove_all(root);
}

int main() {
    struct Test {
        const char* name;
        std::function<void()> fn;
    };
    Test tests[] = {
        {"bitstream", testBitStream},
        {"loopback ordering", testLoopbackOrdering},
        {"replication converges under loss", testReplicationConverges},
        {"schema mismatch rejected", testSchemaMismatchIsRejected},
        {"native demo gameplay", testNativeDemoGameplay},
        {"gameplay over UDP (ENet)", testEnetGameplay},
        {"scenes, prefabs and assets", testScenesAndAssets},
    };
    setLogLevel(LogLevel::Warn);
    for (auto& t : tests) {
        int before = g_failures;
        std::printf("[ RUN  ] %s\n", t.name);
        t.fn();
        std::printf("[ %s ] %s\n", g_failures == before ? " OK " : "FAIL", t.name);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
