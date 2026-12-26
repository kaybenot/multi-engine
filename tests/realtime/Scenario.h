#pragma once
// Scenario tests of fast networked interactions (docs/design/realtime-interactions.md, section 8): one server and
// N clients in one process (PlaySession), an in-memory network with conditions per client (ping, jitter, loss,
// duplication, reordering), a clock driven by the test (fixed or jittered frames, a client's clock running fast or
// slow), game code in C++ given as lambdas, assertions on results. No window and no .NET.
//
//   ArenaModule game;                       // a character per player, owned by it, its viewer
//   game.serverTick = [&](MapInstance& s, float dt) { ... };
//   Scenario sc(game, {.clients = 3, .tickRate = 60});
//   sc.setNet(0, {.latencyMs = 10});        // 20 ms ping for client 0
//   sc.start();
//   sc.run(1.0);
//   CHECK(sc.runUntil([&] { return ...; }, 2.0));
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <unordered_map>
#include <vector>

#include <mutex>

#include "me/net/LoopbackTransport.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/GameModule.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/ProjectSettings.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

namespace me::scenario {

// ---------------------------------------------------------------- checks

// The engine's CHECK and its counters (me/testing/Check.h) under the names the scenarios use.
using me::testing::g_checks;
using me::testing::g_failures;
#define SC_CHECK(cond) CHECK(cond)

// ---------------------------------------------------------------- the game

// A minimal game: every player gets an entity (Transform, owned by the player, its viewer) placed by `spawnAt`.
// Everything else is given by the test as lambdas (server tick, client frame, connect hooks).
class ArenaModule final : public IGameModule {
public:
    const char* name() const override { return "scenario-arena"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) override {
        if (registerExtra) registerExtra(components, rpcs);
        return true;
    }

    // Where the player with this client id starts (default: in a row along x, 3 m apart).
    std::function<Vec3(ClientId)> spawnAt = [](ClientId c) { return Vec3{3.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    std::function<void(ComponentRegistry&, RpcRegistry&)> registerExtra;
    std::function<void(MapInstance&)> serverStart;
    std::function<void(MapInstance&, ClientId, EntityId)> playerSpawned;  // after the entity got its components
    std::function<void(MapInstance&, float)> serverTick;
    std::function<void(ClientHost&, int /*index*/, float)> clientTick;

    struct Server final : public IServerListener {
        ArenaModule& game;
        MapInstance& s;
        Server(ArenaModule& g, MapInstance& inst) : game(g), s(inst) {}
        void onStart() override {
            if (game.serverStart) game.serverStart(s);
        }
        void onClientConnected(ClientId c) override {
            World& w = s.world();
            const EntityId e = w.create();
            Transform* t = w.add<Transform>(e);
            t->position = game.spawnAt(c);
            w.setOwner(e, c);
            s.setViewer(c, e);
            {
                std::lock_guard lock(game.playersMutex);  // instances may tick on several threads
                game.players[c] = e;
            }
            if (game.playerSpawned) game.playerSpawned(s, c, e);
        }
        void onTick(float dt) override {
            if (game.serverTick) game.serverTick(s, dt);
        }
    };
    struct Client final : public IClientListener {
        ArenaModule& game;
        ClientHost& c;
        int index;
        Client(ArenaModule& g, ClientHost& host, int i) : game(g), c(host), index(i) {}
        void onTick(float dt) override {
            if (game.clientTick) game.clientTick(c, index, dt);
        }
    };

    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(*this, s); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int index) override {
        return std::make_unique<Client>(*this, c, index);
    }

    std::unordered_map<ClientId, EntityId> players;  // the server's entity of every player
    std::mutex playersMutex;
};

// ---------------------------------------------------------------- the scenario

struct ClientNet {
    NetConditions net;        // both directions of this client's link
    double clockRate = 1.0;   // >1: the client's clock runs fast (its frames see a longer dt)
};

struct Settings {
    int clients = 2;
    uint32_t tickRate = 60;
    double frameDt = 1.0 / 60.0;
    double frameJitter = 0.0;  // +/- seconds added to every frame (the frame rate of a real game varies)
    uint64_t seed = 1;
    // Which packets the simulated network delays and loses. The limits of the clock and projectile tests hold for typical luck, not
    // for every sequence, and a message more or less in the protocol gives another one: then this number may need a change too.
    uint64_t networkSeed = 4;
    NetConditions network;     // every client, unless setNet says otherwise
    float interestRadius = 120.0f;
    bool loadPackages = true;  // the engine's packages a default project has (physics, ...)
    ProjectSettings project;   // what the packages are configured with
    uint32_t instanceThreads = 1;  // threads that tick map instances side by side
    std::vector<PlayMap> maps;     // empty: one default map
    bool commandsWaitForInputs = true;  // ServerSettings::commandsWaitForInputs
};

class Scenario {
public:
    Scenario(IGameModule& game, Settings settings) : game_(game), settings_(std::move(settings)), rng_(settings_.seed) {
        nets_.resize(static_cast<size_t>(settings_.clients));
        for (ClientNet& n : nets_) n.net = settings_.network;
    }

    // Per-client network and clock (before or after start()).
    void setNet(int client, const NetConditions& c) {
        nets_[static_cast<size_t>(client)].net = c;
        if (session_) session_->setClientNetworkConditions(client, c);
    }
    void setClockRate(int client, double rate) {
        nets_[static_cast<size_t>(client)].clockRate = rate;
        if (session_) session_->setClientClockRate(client, rate);
    }

    bool start() {
#ifdef ME_PACKAGES_DIR
        static const bool scanned = [] {
            PackageCatalog::instance().scanEngine(ME_PACKAGES_DIR, native::executableDirectory());
            return true;
        }();
        (void)scanned;
#endif
        if (settings_.loadPackages) packages_.load(settings_.project, kContextServer | kContextClient);
        PlaySettings ps;
        ps.clientCount = settings_.clients;
        ps.network = settings_.network;
        ps.seed = settings_.networkSeed;
        ps.server.tickRate = settings_.tickRate;
        ps.server.interestRadius = settings_.interestRadius;
        ps.server.snapshotBudgetBytes = 0;
        ps.server.instanceThreads = settings_.instanceThreads;
        ps.server.commandsWaitForInputs = settings_.commandsWaitForInputs;
        if (!settings_.maps.empty()) ps.maps = settings_.maps;
        session_ = std::make_unique<PlaySession>(game_, ps, settings_.loadPackages ? &packages_ : nullptr);
        if (!session_->start()) return false;
        // the clients connect in their first frame: their links get these conditions
        for (int i = 0; i < settings_.clients; ++i) {
            session_->setClientNetworkConditions(i, nets_[static_cast<size_t>(i)].net);
            session_->setClientClockRate(i, nets_[static_cast<size_t>(i)].clockRate);
        }
        return true;
    }

    // One frame of the whole process: the server's ticks that are due, then every client.
    void step() {
        double dt = settings_.frameDt;
        if (settings_.frameJitter > 0.0) {
            std::uniform_real_distribution<double> d(-settings_.frameJitter, settings_.frameJitter);
            dt = std::max(0.001, dt + d(rng_));
        }
        session_->update(static_cast<float>(dt));
        time_ += dt;
    }
    void run(double seconds) {
        const double end = time_ + seconds;
        while (time_ < end - 1e-9) step();
    }
    // Steps until `done` is true (checked after every frame); false when maxSeconds passed first.
    template <class F>
    bool runUntil(F&& done, double maxSeconds) {
        const double end = time_ + maxSeconds;
        while (time_ < end) {
            step();
            if (done()) return true;
        }
        return false;
    }

    double time() const { return time_; }
    PlaySession& session() { return *session_; }
    ServerHost& server() { return session_->server(); }
    MapInstance& instance() { return *session_->server().defaultInstance(); }
    ClientHost& client(int i) { return session_->client(i); }
    int clients() const { return session_ ? session_->clientCount() : 0; }
    const Settings& settings() const { return settings_; }

private:
    IGameModule& game_;
    Settings settings_;
    std::mt19937_64 rng_;
    std::vector<ClientNet> nets_;
    PackageSet packages_;
    std::unique_ptr<PlaySession> session_;
    double time_ = 0.0;
};

inline int report(const char* suite) {
    std::printf("%s: %d checks, %d failed\n", suite, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

}  // namespace me::scenario
