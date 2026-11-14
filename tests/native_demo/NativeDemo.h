#pragma once
#include <cstdint>
#include <deque>

#include "me/runtime/GameModule.h"

// A tiny game written directly against the C++ API. It exists so the engine can be run and
// tested without .NET; the C# sample in managed/ implements the same game the intended way.
namespace demo {

struct Health {
    int32_t current = 0;
    int32_t max = 0;
};
struct Wallet {  // only the owner may see their gold
    uint32_t gold = 0;
};
struct NpcBrain {  // server-only: no synced fields, never leaves the server
    me::Vec3 center;
    float radius = 0;
    float phase = 0;
    float speed = 0;
};
struct Walker {  // server-only
    me::Vec3 velocity;
};
struct Cooldown {  // server-only
    uint32_t readyAtTick = 0;
};

struct Config {
    int npcCount = 200;
    float areaSize = 600.0f;  // NPCs and players live in [-area/2, area/2] on X and Z
    float abilityRange = 40.0f;
    uint64_t seed = 7;
};

struct ClientStats {
    me::EntityId self = me::kInvalidEntity;
    uint32_t abilitiesSent = 0;
    uint32_t damageEvents = 0;
    uint32_t healthUpdates = 0;
    uint32_t gold = 0;
    size_t knownEntities = 0;
};

class NativeDemoModule final : public me::IGameModule {
public:
    explicit NativeDemoModule(Config config = {}) : config_(config) {}

    const char* name() const override { return "native-demo"; }
    bool registerTypes(me::ComponentRegistry& components, me::RpcRegistry& rpcs) override;
    std::unique_ptr<me::IServerListener> createServerListener(me::MapInstance& server) override;
    std::unique_ptr<me::IClientListener> createClientListener(me::ClientHost& client, int clientIndex) override;

    const Config& config() const { return config_; }
    std::deque<ClientStats>& clientStats() { return stats_; }

private:
    Config config_;
    std::deque<ClientStats> stats_;
};

}  // namespace demo
