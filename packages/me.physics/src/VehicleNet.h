#pragma once
// Driving over the network (docs/design/vehicles.md). The player who owns a vehicle drives it: that client simulates it at
// once from the controls in its Vehicle component and sends them, one set per 1/60 s of simulation; the server simulates
// from the same controls and answers with the state the vehicle has after them; the client compares, and when it was
// wrong goes back to the server's state and simulates its later controls again. The difference is blended out.
//
// Messages of this extension (kVehicleExtension), both unreliable:
//   client -> server: newest step, for each own vehicle its last steps (the ones the server has not confirmed)
//   server -> client: every tick while it drives: the step the state belongs to, how many steps wait at the server, states
#include <deque>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/net/BitStream.h"
#include "me/physics/PhysicsWorld.h"
#include "me/runtime/HostSystem.h"

namespace me {

class ClientHost;
class MapInstance;

inline constexpr const char* kVehicleExtension = "me.physics.vehicles";

// The controls as they travel: both sides simulate from the same rounded values.
VehicleControls roundControls(const VehicleControls& c);
void writeControls(BitWriter& w, const VehicleControls& c);
VehicleControls readControls(BitReader& r);
void writeVehicleState(BitWriter& w, const VehicleSnapshot& s);
bool readVehicleState(BitReader& r, VehicleSnapshot& s);

class VehicleServer final : public HostSystem {
public:
    explicit VehicleServer(MapInstance& instance);
    ~VehicleServer() override;
    void update(World& world, float dt) override;           // the controls of this tick's steps
    void afterSimulation(World& world, float dt) override;  // the answers
    SystemPhase phase() const override { return SystemPhase::PrePhysics; }
    std::string_view name() const override { return "me.physics.vehicles"; }

private:
    struct Driven {
        std::map<uint32_t, VehicleControls> steps;  // that wait, by number
        VehicleControls last;
        bool any = false;
        std::vector<uint8_t> sent;  // the state last sent, and how often in a row
        uint32_t repeats = 0;
    };
    struct Driver {
        std::unordered_map<EntityId, Driven> vehicles;
        bool started = false;
        uint32_t newest = 0;
        double cursor = 0.0;    // the step the simulation has reached
        float late = 0.0f;      // seconds in a row without steps to use
        float silent = 0.0f;    // seconds since the last message
    };
    void receive(ClientId from, BitReader& r);
    // What is attached to a vehicle (its wheels, a seat, who sits in it) is placed by every client itself: their Transforms
    // are not sent.
    void keepRiders(World& world);

    MapInstance& instance_;
    std::unordered_map<ClientId, Driver> drivers_;
    std::unordered_set<EntityId> kept_;
};

class VehicleClient final : public HostSystem {
public:
    explicit VehicleClient(ClientHost& client);
    ~VehicleClient() override;
    void update(World& world, float dt) override;
    SystemPhase phase() const override { return SystemPhase::PrePhysics; }  // before what reads the wheels: animation, audio
    std::string_view name() const override { return "me.physics.vehicles"; }

    struct Stats {
        uint64_t steps = 0;
        uint64_t confirmed = 0;     // answers that agreed with the prediction
        uint64_t corrections = 0;
        float lastError = 0.0f;     // m, of the last correction
        float largestError = 0.0f;
        float waiting = 0.0f;       // steps that wait at the server (below 0: they come too late)
    };
    const Stats& stats() const { return stats_; }
    bool predicts(EntityId e) const {
        const auto it = vehicles_.find(e);
        return it != vehicles_.end() && it->second.simulated;
    }

private:
    struct Step {
        uint32_t number = 0;
        VehicleControls controls;
        VehicleSnapshot after;
        bool simulated = false;
    };
    struct Own {
        std::deque<Step> steps;
        bool simulated = false;  // from the server's first answer on
        WorldPosition previousPosition, position;
        Vec3 offset;  // offset: what is left of a correction
        Quat previousRotation, rotation, turned;
        bool seen = false;
    };
    struct Answer {
        uint32_t tick = 0, step = 0;
        std::vector<std::pair<EntityId, VehicleSnapshot>> states;
        bool pending = false;
    };
    void receive(BitReader& r);
    void findOwn(World& world);
    void reset();
    void reconcile(World& world);
    void simulate(const std::vector<std::pair<EntityId, Step*>>& steps);  // one step of all of them
    void send();

    ClientHost& client_;
    std::map<EntityId, Own> vehicles_;
    Answer answer_;
    uint32_t lastTick_ = 0;
    bool answered_ = false;
    uint32_t confirmed_ = 0;   // the newest step the server used
    uint32_t next_ = 1;        // number of the next step
    double accumulator_ = 0.0;
    float leastWaiting_ = 2.0f;  // the least there were lately: what decides how fast the steps go
    uint32_t epoch_ = 0;
    std::vector<EntityId> predicted_;
    Stats stats_;
};

}  // namespace me
