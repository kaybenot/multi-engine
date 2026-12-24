#pragma once
// Package me.interactions (docs/design/realtime-interactions.md, stage 5): judging interactions between entities
// (a blow, a shot, a grab) as one of the parties saw them. The engine knows nothing of hits or blocks: game code
// requests an interaction (source, target, type, the moment of contact, a payload) and resolves it with its own rules
// (a resolver: a pure function of the context that returns an outcome); the engine decides when and in whose view.
//
// Policies (per type, Project Settings > Interactions):
//   TargetView: judged as the target saw it (its client's delay of the group, its inputs up to that moment),
//   SourceView: as the source saw it (aiming a shot),
//   ServerTime: on the server's time, no compensation (AI, the environment). A party without a client (AI) has no
//               delay: TargetView / SourceView of an AI party is ServerTime.
//
// Flow: Request -> the deferred queue -> ready when the judge's inputs cover the moment it saw the contact (its
// watermark), or when that moment plus the type's compensation limit passed (then without the inputs that are missing)
// -> the resolver -> results applied in a fixed order (the judge's time, the type's priority, source, target, number)
// -> InteractionResolved to the server's game code and to every client that sees source or target. The judge's
// client gets the request when it is made and runs the same resolver on the same data as soon as it sees the contact:
// it shows the result at once; if the server decides otherwise, a correction follows.
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/netcode/NetTime.h"
#include "me/netcode/StateHistory.h"
#include "me/replication/HostSystem.h"
#include "me/world/World.h"

namespace me {
class MapInstance;
class ClientHost;
class BitReader;
class BitWriter;
}  // namespace me

namespace me::interactions {

inline constexpr uint32_t kExtensionId = 0x735B1ED6u;  // fnv1a32("me.interactions")
inline constexpr int kPayloadBytes = 32;

enum class JudgePolicy : uint8_t { TargetView = 0, SourceView = 1, ServerTime = 2 };

struct InteractionType {
    std::string name;
    JudgePolicy policy = JudgePolicy::TargetView;
    float compensationMs = 200.0f;  // how late the judge's inputs may come after it saw the contact
    int32_t priority = 0;           // results at the same moment: higher first
    float inputWindowMs = 500.0f;   // the judge's inputs the resolver gets: from this long before the moment it saw it
};

// Project Settings > Interactions (ProjectSettings/Interactions.json). C#: InteractionTypes.*, ProjectileTypes.*.
struct InteractionsSettings {
    static constexpr const char* kSection = "Interactions";
    std::vector<InteractionType> types;
    std::vector<std::string> projectileTypes;  // package me.projectiles (its kinds: ProjectileTypes.*)
    uint32_t logSize = 512;                    // resolutions kept with their reasons (interaction_log, the debugger)

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
    const InteractionType* type(uint32_t index) const { return index < types.size() ? &types[index] : nullptr; }
};

struct Payload {
    std::array<uint8_t, kPayloadBytes> bytes{};
    uint8_t size = 0;
};

// What a resolver gets: who, when, in whose view, and the states as the judge saw them.
struct InteractionContext {
    uint64_t id = 0;
    uint32_t type = 0;
    JudgePolicy policy = JudgePolicy::ServerTime;
    EntityId source = kInvalidEntity, target = kInvalidEntity;
    NetTime contact = 0;        // the moment of contact (server's axis: the time of the source's action)
    ClientId judge = kNoClient; // whose view (kNoClient: the server's)
    uint32_t group = 0;         // the group the judge saw the other party in
    NetTime judgeTime = 0;      // when the judge saw the contact (its clock): its own entity's time at that moment
    NetTime judgeDelay = 0;     // the delay it showed the other party with (judgeTime - delay = contact)
    bool inputsComplete = true; // the judge's inputs up to judgeTime were all there (false: resolved at the limit)
    Payload payload;
    // the parties as the judge saw them: its own entity on its own (owner's) axis at judgeTime, the other one at
    // the contact (server's axis); on the server from the history, on a client from what it showed
    HistoryState sourceState, targetState;
    bool hasSourceState = false, hasTargetState = false;
    // the source's action at the contact (package me.actions): interrupted, and when; after the moment the judge saw
    // the contact (a trade of blows) or before it (the action never landed in the judge's view)
    bool sourceInterrupted = false;
    NetTime sourceInterruptedAt = kNoNetTime;
    bool sourceInterruptedAfterView = false;
    bool serverSide = true;     // false: a client predicting the result
};

struct InteractionResult {
    uint32_t outcome = 0;  // the game's (0: nothing happened)
    Payload data;          // the game's details (damage, a direction)
    uint32_t reason = 0;   // the game's code for the log (why)
};

using Resolver = std::function<InteractionResult(const InteractionContext&)>;

// A resolved interaction (the event of the server's world and every client that sees a party; C#: InteractionResolved).
struct InteractionResolved {
    uint64_t id = 0;
    uint32_t type = 0;
    uint32_t source = 0, target = 0;
    int64_t contact = 0;
    int64_t judgeTime = 0;
    uint32_t judge = 0;
    uint32_t outcome = 0;
    uint32_t reason = 0;
    uint8_t policy = 0;
    uint8_t inputsComplete = 0;
    uint8_t predicted = 0;   // client: the judge's own prediction (InteractionPredicted), not the server's result yet
    uint8_t corrected = 0;   // client: the server decided otherwise than this client predicted
    uint8_t dataSize = 0;
    uint8_t data[kPayloadBytes] = {};
    uint8_t payloadSize = 0;           // the request's payload (a projectile's number, the attack)
    uint8_t payload[kPayloadBytes] = {};
};
inline constexpr const char* kInteractionResolvedName = "MultiEngine.InteractionResolved";
// The contact of an interaction shows on this client's screen now (its view of the source reached the moment of
// contact; the judge: its own moment): the time for a neutral effect and an elastic stop until the result.
struct InteractionContact {
    uint64_t id = 0;
    uint32_t type = 0;
    uint32_t source = 0, target = 0;
    int64_t contact = 0;
    uint8_t judge = 0;     // this client judges it (it predicts the result now)
    uint8_t policy = 0;
};
inline constexpr const char* kInteractionContactName = "MultiEngine.InteractionContact";
inline constexpr const char* kInteractionPredictedName = "MultiEngine.InteractionPredicted";

// One line of the log of resolutions (the Interaction Debugger, the interaction_log tool).
struct LogEntry {
    InteractionContext context;
    InteractionResult result;
    NetTime resolvedAt = 0;  // the server's time
};

// ================================================================ server

class InteractionsServer final : public HostSystem {
public:
    InteractionsServer(MapInstance& instance, const InteractionsSettings& settings);
    static InteractionsServer* of(MapInstance& instance);

    // Game code: an interaction to judge. Returns its number (0: unknown type or entity).
    uint64_t request(EntityId source, EntityId target, uint32_t type, NetTime contact, std::span<const uint8_t> payload = {});
    // C++ resolvers (tests, packages); C# resolvers come through takeReady / submit.
    void setResolver(uint32_t type, Resolver resolver);
    // The runner of managed resolvers: the interactions that are ready now (their contexts), then their results.
    void takeReady(std::vector<InteractionContext>& out);
    bool waiting(uint64_t id) const {  // asked for and not resolved yet
        for (const Pending& p : pending_)
            if (p.ctx.id == id) return true;
        return false;
    }
    void submit(uint64_t id, const InteractionResult& result);

    size_t pending() const { return pending_.size(); }
    const std::vector<LogEntry>& log() const { return log_; }  // a ring: logNext() is where the next one goes
    size_t logNext() const { return logNext_; }
    struct Stats {
        uint64_t requested = 0, resolved = 0, atLimit = 0, predictedFor = 0;
        float ms = 0.0f;  // the queue, contexts and applying (not the resolvers)
    };
    const Stats& stats() const { return stats_; }

    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

private:
    struct Pending {
        InteractionContext ctx;
        NetTime deadline = 0;  // the server's time
        bool taken = false;    // given to the managed runner
    };
    struct Done {
        InteractionContext ctx;
        InteractionResult result;
    };
    bool ready(const Pending& p, NetTime now) const;
    void complete(Pending& p);  // fills what is known only at resolution (states, interruptions, inputs complete)
    void apply(World& world);
    void sendPending(const InteractionContext& ctx);

    MapInstance& instance_;
    InteractionsSettings settings_;
    std::vector<Pending> pending_;
    std::vector<Done> done_;
    std::unordered_map<uint32_t, Resolver> resolvers_;
    std::vector<LogEntry> log_;
    size_t logNext_ = 0;
    uint64_t nextId_ = 1;
    int32_t resolvedEvent_ = -1;
    Stats stats_;
};

// ================================================================ client

// A client: requests where this client judges (it predicts their results the moment it sees the contact), the
// server's results (InteractionResolved for both parties' watchers), corrections.
class InteractionsClient final : public HostSystem {
public:
    explicit InteractionsClient(ClientHost& client, const InteractionsSettings& settings);
    ~InteractionsClient() override;
    static InteractionsClient* of(ClientHost& client);

    void setResolver(uint32_t type, Resolver resolver);
    // The runner of managed resolvers: the interactions this client should predict now, then their results.
    void takeReady(std::vector<InteractionContext>& out);
    void submit(uint64_t id, const InteractionResult& result);

    struct Stats {
        uint64_t judged = 0;      // requests where this client was the judge
        uint64_t predicted = 0;   // predicted before the server's result came
        uint64_t matched = 0;     // ...and the server agreed
        uint64_t corrected = 0;   // ...and the server decided otherwise
        uint64_t late = 0;        // the server's result came first (no prediction shown)
        uint64_t resolved = 0;    // results received
        // watching (every interaction of a party this client sees): the result against the moment the contact showed
        uint64_t contactsShown = 0;
        uint64_t resultBeforeContact = 0;  // the result was here when the contact showed (nothing to wait for)
        uint64_t resultWithinStop = 0;     // ...or came within `stopMaximum` after it (an elastic stop covers it)
        double waitedMs = 0.0;             // sum of the waits after the contact showed (results that came later)
    };
    const Stats& stats() const { return stats_; }
    // The prediction this client made (false: none).
    bool predictedOutcome(uint64_t id, uint32_t& outcome) const;
    // An elastic stop of entities until the interaction's result comes (at least `minimum`, at most `maximum` us).
    void stopUntilResolved(std::span<const EntityId> entities, NetTime minimum, NetTime maximum, uint64_t id);
    // The longest stop counted as "covered" in the statistics (resultWithinStop).
    void setStopMaximum(NetTime maximum) { stopMaximum_ = maximum; }
    // Interactions this client knows of and is waiting for (packages: me.projectiles holds a projectile at its contact).
    template <class F>
    void forEachWaiting(F&& f) const {
        for (const Watched& w : watched_) f(w.ctx);
    }

    void update(World& world, float dt) override;

private:
    struct Judged {
        InteractionContext ctx;
        bool predicted = false, taken = false;
        InteractionResult result;
        double receivedAt = 0.0;
    };
    struct Watched {  // every interaction of a party this client sees, until its result
        InteractionContext ctx;
        bool shown = false;
        double shownAt = 0.0;
        double receivedAt = 0.0;
    };
    std::vector<Watched> watched_;
    struct Early {  // a result that came before its contact showed
        uint64_t id;
        double at;
    };
    std::vector<Early> early_;
    NetTime stopMaximum_ = 250 * kNetMillisecond;
    int32_t contactEvent_ = -1;
    void onMessage(BitReader& r);
    void complete(InteractionContext& ctx);
    void predict(World& world, Judged& j, const InteractionResult& r);

    ClientHost& client_;
    InteractionsSettings settings_;
    std::vector<Judged> judged_;
    std::unordered_map<uint32_t, Resolver> resolvers_;
    int32_t resolvedEvent_ = -1, predictedEvent_ = -1;
    Stats stats_;
};

// Wire format of the extension's records.
void writeContext(BitWriter& w, const InteractionContext& c);
bool readContext(BitReader& r, InteractionContext& c);

}  // namespace me::interactions
