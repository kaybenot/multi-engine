#include "NativeDemo.h"

#include <cmath>
#include <cstdint>
#include <random>
#include <unordered_map>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/world/Builtins.h"

namespace demo {
using namespace me;

namespace {
constexpr RpcId kUseAbility = fnv1a32("Demo.UseAbility");
constexpr RpcId kDamageDealt = fnv1a32("Demo.DamageDealt");

// The standard distributions are implementation-defined: libc++ (macOS) gives other numbers than libstdc++ and MSVC, and
// the replication fingerprint depends on where the NPCs stand. These give the same numbers everywhere (the ones
// libstdc++ gives: generate_canonical<float, 24> and Lemire's method), from mt19937, which the standard does fix.
float unitFloat(std::mt19937& g) {
    const float r = static_cast<float>(g()) / 4294967296.0f;
    return r >= 1.0f ? std::nextafter(1.0f, 0.0f) : r;
}
float uniformFloat(std::mt19937& g, float a, float b) { return unitFloat(g) * (b - a) + a; }
int uniformInt(std::mt19937& g, int a, int b) {
    const uint32_t range = static_cast<uint32_t>(b - a) + 1;
    uint64_t product = static_cast<uint64_t>(g()) * range;
    uint32_t low = static_cast<uint32_t>(product);
    if (low < range) {
        const uint32_t threshold = (0u - range) % range;
        while (low < threshold) {
            product = static_cast<uint64_t>(g()) * range;
            low = static_cast<uint32_t>(product);
        }
    }
    return a + static_cast<int>(product >> 32);
}

// ------------------------------------------------------------------ server

class Server final : public IServerListener {
public:
    Server(MapInstance& host, const Config& cfg) : host_(host), cfg_(cfg), rng_(static_cast<uint32_t>(cfg.seed)) {}

    void onStart() override {
        World& w = host_.world();
        for (int i = 0; i < cfg_.npcCount; ++i) {
            EntityId e = w.create();
            auto* t = w.add<Transform>(e);
            t->position = randomPoint();
            auto* h = w.add<Health>(e);
            h->current = h->max = 100;
            auto* brain = w.add<NpcBrain>(e);
            brain->center = t->position;
            brain->radius = 5.0f + 20.0f * uniformFloat(rng_, 0.0f, 1.0f);
            brain->phase = 6.28f * uniformFloat(rng_, 0.0f, 1.0f);
            brain->speed = 0.2f + 0.8f * uniformFloat(rng_, 0.0f, 1.0f);
        }
        logInfo("[server] spawned {} NPCs", cfg_.npcCount);
    }

    void onClientConnected(ClientId client) override {
        World& w = host_.world();
        EntityId e = w.create();
        w.add<Transform>(e)->position = randomPoint();
        auto* h = w.add<Health>(e);
        h->current = h->max = 200;
        w.add<Wallet>(e);
        w.add<Cooldown>(e);
        const float dx = uniformFloat(rng_, -1.0f, 1.0f);
        w.add<Walker>(e)->velocity = Vec3{dx, 0, uniformFloat(rng_, -1.0f, 1.0f)} * 6.0f;
        w.setOwner(e, client);
        host_.setViewer(client, e);
        players_[client] = e;
        logInfo("[server] client {} joined -> entity {}", client, e);
    }

    void onClientDisconnected(ClientId client) override {
        auto it = players_.find(client);
        if (it == players_.end()) return;
        host_.world().destroy(it->second);
        players_.erase(it);
        logInfo("[server] client {} left", client);
    }

    void onTick(float dt) override {
        World& w = host_.world();
        time_ += dt;
        const float half = cfg_.areaSize * 0.5f;
        for (EntityId e : w.entitiesWith(w.registry().id<NpcBrain>())) {
            auto* b = w.get<NpcBrain>(e);
            auto* t = w.get<Transform>(e);
            float a = b->phase + time_ * b->speed;
            t->position = b->center + Vec3{std::cos(a) * b->radius, 0, std::sin(a) * b->radius};
            t->rotation = quatFromYawPitchRoll(a + 1.5708f);
        }
        for (EntityId e : w.entitiesWith(w.registry().id<Walker>())) {
            auto* t = w.get<Transform>(e);
            auto* walk = w.get<Walker>(e);
            t->position = t->position + walk->velocity * dt;
            if (std::abs(t->position.x) > half) walk->velocity.x = -walk->velocity.x;
            if (std::abs(t->position.z) > half) walk->velocity.z = -walk->velocity.z;
        }
    }

    void onRpc(ClientId from, RpcId id, std::span<const uint8_t> payload) override {
        if (id != kUseAbility) return;
        BitReader r(payload);
        uint16_t ability = r.readU16();
        EntityId target = static_cast<EntityId>(r.readVarUInt());
        if (!r.ok()) return;  // malformed: ignore (a real game would count strikes and kick)
        (void)ability;

        World& w = host_.world();
        auto pit = players_.find(from);
        if (pit == players_.end()) return;
        EntityId self = pit->second;
        auto* cd = w.get<Cooldown>(self);
        auto* hp = w.get<Health>(target);
        auto* targetT = w.get<Transform>(target);
        auto* selfT = w.get<Transform>(self);
        // The server is authoritative: every request is validated.
        if (!cd || !hp || !targetT || !selfT || target == self) return;
        if (host_.currentTick() < cd->readyAtTick) return;
        if (distanceSq(selfT->position, targetT->position) > cfg_.abilityRange * cfg_.abilityRange) return;
        cd->readyAtTick = host_.currentTick() + host_.settings().tickRate / 2;

        bool crit = uniformInt(rng_, 0, 9) == 0;
        int amount = uniformInt(rng_, 10, 25) * (crit ? 2 : 1);
        hp->current -= amount;
        if (hp->current <= 0) {
            hp->current = hp->max;
            if (auto* wallet = w.get<Wallet>(self)) wallet->gold += 5;
        }

        BitWriter msg;
        msg.writeVarUInt(target);
        msg.writeVarInt(amount);
        msg.writeBool(crit);
        host_.sendRpcNearby(target, kDamageDealt, msg.bytes());
    }

private:
    Vec3 randomPoint() {
        const float x = uniformFloat(rng_, -cfg_.areaSize * 0.5f, cfg_.areaSize * 0.5f);
        return {x, 0.0f, uniformFloat(rng_, -cfg_.areaSize * 0.5f, cfg_.areaSize * 0.5f)};
    }

    MapInstance& host_;
    const Config& cfg_;
    std::mt19937 rng_;
    float time_ = 0;
    std::unordered_map<ClientId, EntityId> players_;
};

// ------------------------------------------------------------------ client

class Client final : public IClientListener {
public:
    Client(ClientHost& host, const Config& cfg, ClientStats& stats) : host_(host), cfg_(cfg), stats_(stats) {}

    void onEntitySpawned(EntityId e) override {
        if (host_.owns(e)) stats_.self = e;
    }

    void onComponentChanged(EntityId e, ComponentId c, uint64_t) override {
        World& w = host_.world();
        if (c == w.registry().id<Health>()) ++stats_.healthUpdates;
        if (c == w.registry().id<Wallet>() && e == stats_.self) stats_.gold = w.get<Wallet>(e)->gold;
    }

    void onRpc(RpcId id, std::span<const uint8_t> payload) override {
        if (id != kDamageDealt) return;
        BitReader r(payload);
        EntityId target = static_cast<EntityId>(r.readVarUInt());
        int amount = static_cast<int>(r.readVarInt());
        bool crit = r.readBool();
        if (!r.ok()) return;
        ++stats_.damageEvents;
        logDebug("[client {}] entity {} took {}{}", host_.id(), target, amount, crit ? " (crit!)" : "");
    }

    void onTick(float dt) override {
        World& w = host_.world();
        stats_.knownEntities = w.entityCount();
        if (auto* wallet = w.get<Wallet>(stats_.self)) stats_.gold = wallet->gold;
        attackTimer_ -= dt;
        if (attackTimer_ > 0 || stats_.self == kInvalidEntity) return;
        attackTimer_ = 1.0f;

        // "Bot input": attack the nearest NPC in range.
        const auto* me = w.get<Transform>(stats_.self);
        if (!me) return;
        EntityId best = kInvalidEntity;
        float bestD = cfg_.abilityRange * cfg_.abilityRange * 0.8f;
        for (EntityId e : w.entitiesWith(w.registry().id<Health>())) {
            if (e == stats_.self || host_.world().owner(e) != kNoClient) continue;
            const auto* t = w.get<Transform>(e);
            if (!t) continue;
            float d = distanceSq(me->position, t->position);
            if (d < bestD) {
                bestD = d;
                best = e;
            }
        }
        if (best == kInvalidEntity) return;
        BitWriter msg;
        msg.writeU16(1);
        msg.writeVarUInt(best);
        host_.sendRpc(kUseAbility, msg.bytes());
        ++stats_.abilitiesSent;
    }

private:
    ClientHost& host_;
    const Config& cfg_;
    ClientStats& stats_;
    float attackTimer_ = 0.5f;
};
}  // namespace

bool NativeDemoModule::registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) {
    bool ok = true;
    ok &= components.add<Health>("Demo.Health", {ME_FIELD(Health, current, Int, Reliable), ME_FIELD(Health, max, Int, Reliable)});
    ok &= components.add<Wallet>("Demo.Wallet", {ME_FIELD(Wallet, gold, UInt, OwnerOnly)});
    ok &= components.add<NpcBrain>("Demo.NpcBrain", {});
    ok &= components.add<Walker>("Demo.Walker", {});
    ok &= components.add<Cooldown>("Demo.Cooldown", {});
    ok &= rpcs.add("Demo.UseAbility", RpcDirection::ToServer);
    ok &= rpcs.add("Demo.DamageDealt", RpcDirection::ToClient);
    return ok;
}

std::unique_ptr<IServerListener> NativeDemoModule::createServerListener(MapInstance& server) {
    return std::make_unique<Server>(server, config_);
}

std::unique_ptr<IClientListener> NativeDemoModule::createClientListener(ClientHost& client, int clientIndex) {
    if (static_cast<int>(stats_.size()) <= clientIndex) stats_.resize(clientIndex + 1);
    return std::make_unique<Client>(client, config_, stats_[clientIndex]);
}

}  // namespace demo
