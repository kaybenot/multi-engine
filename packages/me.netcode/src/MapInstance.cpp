#include "me/replication/MapInstance.h"
#include "me/core/Performance.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/maps/Preload.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/ColliderParts.h"
#include "me/replication/Protocol.h"
#include "me/world/Builtins.h"

namespace me {

using proto::Msg;

namespace {

// world -> map name of every map instance in this process (mapOfWorld)
std::mutex g_worldMapsMutex;
std::unordered_map<const World*, std::string>& worldMaps() {
    static std::unordered_map<const World*, std::string> maps;
    return maps;
}

}  // namespace

std::string mapOfWorld(const World& world) {
    std::lock_guard lock(g_worldMapsMutex);
    const auto it = worldMaps().find(&world);
    return it != worldMaps().end() ? it->second : std::string();
}

MapInstance::MapInstance(IInstanceHost& host, MapInstanceId id, std::string map, const ComponentRegistry& components, const ServerSettings& settings)
    : host_(host),
      id_(id),
      map_(std::move(map)),
      components_(components),
      settings_(settings),
      world_(components),
      grid_(settings.gridCellSize),
      simulation_(settings.simulation, settings.interestRadius) {
    transformId_ = components.idOf(kTransformName);
    serverOnlyId_ = components.idOf(kServerOnlyName);
    staticId_ = components.idOf(kStaticName);
    relevanceId_ = components.idOf(kRelevanceName);
    alwaysRelevantId_ = components.idOf(kAlwaysRelevantName);
    // Scene-wide lights matter wherever the player is: replicated like AlwaysRelevant.
    for (size_t i = 0; i < components.count(); ++i)
        if (components.get(static_cast<ComponentId>(i)).alwaysRelevant) globalComponents_.push_back(static_cast<ComponentId>(i));
    characterId_ = components.idOf(kCharacterControllerName);
    priorities_.resize(components.count());
    for (size_t i = 0; i < components.count(); ++i) priorities_[i] = components.get(static_cast<ComponentId>(i)).netPriority;
    for (const auto& [component, priority] : settings.crowd.priorities)
        if (const ComponentId id = components.idOf(component); id != kInvalidComponent)
            priorities_[id] = std::isfinite(priority) ? std::max(priority, 0.0001f) : 1.0f;
    entityFields_.resize(components.count());
    for (size_t i = 0; i < components.count(); ++i)
        for (const FieldDesc& f : components.get(static_cast<ComponentId>(i)).fields)
            if ((f.flags & kFieldEntity) && f.mode != SyncMode::None) entityFields_[i].push_back(f.offset);
    look_.resize(components.count());
    for (size_t i = 0; i < components.count(); ++i) look_[i] = components.get(static_cast<ComponentId>(i)).crowdLook;
    for (const std::string& component : settings.crowd.lookComponents)
        if (const ComponentId id = components.idOf(component); id != kInvalidComponent) look_[id] = 1;
    if (transformId_ != kInvalidComponent) look_[transformId_] = 1;
    crowdMemberId_ = components.idOf(kCrowdMemberName);
    if (!(settings_.crowd.simplifiedPrecision > 0.0f)) settings_.crowd.simplifiedPrecision = 0.1f;
    predicted_.init(components);
    fidelityId_ = components.idOf(kNetFidelityName);
    historyShapeId_ = components.idOf(kHistoryShapeName);
    // as far back as groups look and as lag compensation may rewind
    const float historySeconds = std::max({0.1f, settings.groups.historySeconds, settings.lagCompensation.maxRewindMs / 1000.0f});
    history_.setCapacity(static_cast<uint32_t>(std::ceil(static_cast<float>(settings.tickRate) * historySeconds)) + 2);
    logName_ = name();
    profileName_ = profiling::intern("[" + logName_ + "] tick");
    if (settings_.tickRate == 0) settings_.tickRate = 20;
    world_.trackStructuralChanges(true);  // interest management follows the world incrementally
    cellWokeEvent_ = world_.events().registerType<CellWoke>(kCellWokeName, {
                                                                  FieldDesc{"CellX", offsetof(CellWoke, cellX), sizeof(int32_t), FieldKind::Int},
                                                                  FieldDesc{"CellZ", offsetof(CellWoke, cellZ), sizeof(int32_t), FieldKind::Int},
                                                                  FieldDesc{"Center", offsetof(CellWoke, center), sizeof(Vec3), FieldKind::Vec3},
                                                                  FieldDesc{"SleptSeconds", offsetof(CellWoke, sleptSeconds), sizeof(float), FieldKind::Float},
                                                              });
    // Field names and kinds as C# describes them (MultiEngine.PlayerEntered / PlayerLeft).
    playerEnteredEvent_ = world_.events().registerType<PlayerEntered>(kPlayerEnteredName, {
        FieldDesc{"Player", offsetof(PlayerEntered, player), sizeof(uint32_t), FieldKind::Raw},
        FieldDesc{"Entity", offsetof(PlayerEntered, entity), sizeof(uint32_t), FieldKind::UInt},
        FieldDesc{"Transferred", offsetof(PlayerEntered, transferred), sizeof(bool), FieldKind::Bool},
    });
    playerLeftEvent_ = world_.events().registerType<PlayerLeft>(kPlayerLeftName, {
        FieldDesc{"Player", offsetof(PlayerLeft, player), sizeof(uint32_t), FieldKind::Raw},
        FieldDesc{"Disconnected", offsetof(PlayerLeft, disconnected), sizeof(bool), FieldKind::Bool},
    });
    playerLoadedEvent_ = world_.events().registerType<PlayerLoaded>(kPlayerLoadedName, {
        FieldDesc{"Player", offsetof(PlayerLoaded, player), sizeof(uint32_t), FieldKind::Raw},
    });
    std::lock_guard lock(g_worldMapsMutex);
    worldMaps()[&world_] = map_;
}

uint64_t IInstanceHost::requestSave(std::string /*slot*/, nlohmann::json /*header*/) { return 0; }

MapInstance::~MapInstance() {
    listener_.reset();  // gameplay goes first: it may still look at the world / physics
    endPreloadsOf(this);
    std::lock_guard lock(g_worldMapsMutex);
    worldMaps().erase(&world_);
}

bool MapInstance::hostPaused() const { return host_.paused(); }

bool MapInstance::hostTransform(EntityId e, Transform& out) const {
    const auto* stored = transformId_ != kInvalidComponent ? static_cast<const Transform*>(world_.get(transformId_, e)) : nullptr;
    if (stored) out = *stored;
    return stored != nullptr;
}

void MapInstance::hostPlayers(std::vector<Vec3>& out) const {
    if (transformId_ == kInvalidComponent) return;
    for (const auto& [cid, c] : members_)
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, c.viewer))) out.push_back(t->position);
}

std::string MapInstance::name() const { return (map_.empty() ? std::string("Instance") : map_) + "#" + std::to_string(id_); }

void MapInstance::tick() {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    const auto started = std::chrono::steady_clock::now();
    struct Timer {  // on every path out: the statistics of the editor's Instances window
        MapInstance& self;
        std::chrono::steady_clock::time_point started;
        ~Timer() {
            const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
            self.stats_.tickMs = ms;
            self.stats_.tickMsAverage += (ms - self.stats_.tickMsAverage) * 0.05f;
        }
    } timer{*this, started};
    EventBus& events = world_.events();
    for (auto& [id, m] : members_) {  // the inputs that arrived for this tick (game code reads them in its tick)
        if (!m.inputs) continue;
        const std::vector<InputEvent>& fresh = m.inputs->takeNew();
        m.newInputs.assign(fresh.begin(), fresh.end());
        readViewOffsets(m);
    }
    events.dispatch();  // what connect / RPC handlers emitted
    // The server's time scale (Simulation.TimeScale): game code, package systems and physics; players'
    // characters move by their commands in real time (their clients predict them at normal speed).
    const float dt = tickInterval() * host_.timeScale();
    simulationTime_ += dt;
    if (physics_) {
        ME_PROFILE_SCOPE("Physics: sync");
        physics_->sync(world_, dt);  // entities created / moved since the last tick
    }
    {
        ME_PROFILE_SCOPE("Simulation cells");
        updateSimulation();
    }
    {
        ME_PROFILE_SCOPE("Characters");
        moveCharacters();
    }
    if (listener_) {
        ME_PROFILE_SCOPE("Gameplay (server)");
        listener_->onTick(dt);
    }
    systems_.each([&](HostSystem& system) {
        ME_PROFILE_SCOPE("Package systems (server)");
        system.update(world_, dt);
    });
    if (events.pending()) {
        ME_PROFILE_SCOPE("Events");
        events.dispatch();  // before physics and replication see the world
    }
    if (physics_) {
        ME_PROFILE_SCOPE("Physics: step");
        physics_->sync(world_, dt);  // ...and what gameplay just changed
        if (dt > 0.0f) physics_->step(world_, dt);  // time scale 0: frozen
    }
    systems_.each([&](HostSystem& system) { system.afterSimulation(world_, dt); });
    static const perf::MetricId serverEvents = perf::metric("Scripts: server events", perf::Unit::Count, perf::Kind::PerFrame, "Scripts");
    perf::add(serverEvents, events.emittedThisFrame());
    {
        ME_PROFILE_SCOPE("Events");
        events.endFrame();  // delivers what physics emitted; events older than a tick are dropped
    }
    updateLoading();
    updateAttachments(world_);  // attached entities follow their parents (as the tick left them)
    // groups, and the history of their members and of every entity with a HistoryShape (lag compensation)
    if (fidelityId_ != kInvalidComponent && (groups_ || !world_.entitiesWith(fidelityId_).empty() ||
                                              (historyShapeId_ != kInvalidComponent && !world_.entitiesWith(historyShapeId_).empty()))) {
        ME_PROFILE_SCOPE("Groups and history");
        updateGroups();
    }
    ++tick_;
    {
        ME_PROFILE_SCOPE("Replication");
        static const perf::MetricId reliable = perf::metric("Network: reliable bytes sent", perf::Unit::Bytes, perf::Kind::PerFrame, "Network");
        static const perf::MetricId unreliable = perf::metric("Network: unreliable bytes sent", perf::Unit::Bytes, perf::Kind::PerFrame, "Network");
        static const perf::MetricId snapshots = perf::metric("Network: snapshots sent", perf::Unit::Count, perf::Kind::PerFrame, "Network");
        const Stats before = stats_;
        replicate();
        perf::add(reliable, static_cast<double>(stats_.reliableBytes - before.reliableBytes));
        perf::add(unreliable, static_cast<double>(stats_.unreliableBytes - before.unreliableBytes));
        perf::add(snapshots, static_cast<double>(stats_.snapshotsSent - before.snapshotsSent));
    }
}

// ---------------------------------------------------------------- players

MapInstance::Member* MapInstance::member(ClientId id) {
    auto it = members_.find(id);
    return it == members_.end() ? nullptr : &it->second;
}

void MapInstance::newMember(ClientId client) {
    Member& m = members_[client];
    m.id = client;
    m.joinedAt = wallClock();
    m.history.resize(std::max<uint32_t>(64, settings_.tickRate));
}

void MapInstance::addMember(ClientId client) {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    if (members_.count(client)) return;
    newMember(client);
    if (listener_) listener_->onClientConnected(client);  // game code spawns the player's entity
    if (playerEnteredEvent_ >= 0 && members_.count(client)) {
        const auto event = PlayerEntered{client, viewerOf(client), false};
        world_.events().emit(static_cast<uint32_t>(playerEnteredEvent_), &event, "Maps");
    }
}

void MapInstance::removeMember(ClientId client) {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    if (!members_.erase(client)) return;
    if (listener_) listener_->onClientDisconnected(client);
    if (playerLeftEvent_ >= 0) {
        const auto event = PlayerLeft{client, true};
        world_.events().emit(static_cast<uint32_t>(playerLeftEvent_), &event, "Maps");
    }
}

void MapInstance::arrive(ClientId client, EntityId playerEntity) {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    if (members_.count(client)) return;
    newMember(client);
    if (playerEntity != kInvalidEntity) setViewer(client, playerEntity);
    if (listener_) listener_->onPlayerEntered(client, playerEntity);
    if (playerEnteredEvent_ >= 0 && members_.count(client)) {
        const auto event = PlayerEntered{client, playerEntity, true};
        world_.events().emit(static_cast<uint32_t>(playerEnteredEvent_), &event, "Maps");
    }
}

void MapInstance::depart(ClientId client) {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    if (!members_.count(client)) return;
    if (listener_) listener_->onPlayerLeft(client);  // its entity is still here
    if (playerLeftEvent_ >= 0) {
        const auto event = PlayerLeft{client, false};
        world_.events().emit(static_cast<uint32_t>(playerLeftEvent_), &event, "Maps");
    }
    members_.erase(client);
}

void MapInstance::handleRpc(ClientId from, RpcId id, std::span<const uint8_t> payload) {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    if (listener_ && members_.count(from)) listener_->onRpc(from, id, payload);
}

void MapInstance::setListener(std::unique_ptr<IServerListener> listener) { listener_ = std::move(listener); }

void MapInstance::start() {
    const LogContext log(logName_.c_str());  // "[Map#2] ..."
    started_ = !listener_ || listener_->onStartStep(startBudget_);
}

void MapInstance::idle() {
    const LogContext log(logName_.c_str());
    if (listener_) listener_->onIdle();
    updateLoading();
}

// ---------------------------------------------------------------- characters

void MapInstance::handleInput(ClientId client, BitReader& r) {
    Member* m = member(client);
    if (!m) {
        r.fail();
        return;
    }
    Member& c = *m;
    int count = r.readU8();
    uint32_t first = r.readU32();
    if (!r.ok() || count > proto::kMaxCommandsPerMessage) {
        r.fail();
        return;
    }
    for (int i = 0; i < count; ++i) {
        proto::MoveCommand cmd;
        cmd.sequence = first + static_cast<uint32_t>(i);
        cmd.x = static_cast<int8_t>(r.readU8());
        cmd.z = static_cast<int8_t>(r.readU8());
        cmd.buttons = r.readU8();
        if (cmd.buttons & proto::kButtonFacing) cmd.facing = r.readU16();
        cmd.time = r.readVarInt();
        if (!r.ok()) return;
        if (cmd.time != 0) cmd.time = saneNetTime(cmd.time, netNow());
        // Commands are sent several times; packets may arrive out of order: keep each one once, in order, also when
        // an older packet comes after a newer one (it fills a gap the newer one left).
        if (cmd.sequence <= c.lastProcessedCommand) continue;
        auto at = std::lower_bound(c.commands.begin(), c.commands.end(), cmd.sequence,
                                   [](const proto::MoveCommand& q, uint32_t s) { return q.sequence < s; });
        if (at != c.commands.end() && at->sequence == cmd.sequence) continue;
        c.commands.insert(at, cmd);
        c.lastQueuedCommand = std::max(c.lastQueuedCommand, cmd.sequence);
    }
    // A client cannot bank commands to move faster later: keep only the newest ones.
    while (c.commands.size() > kMaxQueuedCommands) c.commands.pop_front();
}

void MapInstance::handleTimeRequest(ClientId client, BitReader& r) {
    const int64_t t0 = r.readVarInt();
    Member* m = member(client);
    if (!r.ok() || !m) return;
    BitWriter& w = m->unreliableRpcs;  // goes out at the end of this tick, the same moment in the instance's time
    proto::writeMsg(w, Msg::TimeResponse);
    w.writeVarInt(t0);
    w.writeVarInt(netNow());
}

void MapInstance::handleInputStream(ClientId client, BitReader& r) {
    Member* m = member(client);
    if (!m) {
        r.fail();
        return;
    }
    if (!m->inputs) {
        m->inputs = std::make_unique<InputBuffer>();
        for (const ChannelRate& c : channelRates_) m->inputs->setChannelRate(c.channel, c.perSecond, c.burst);
    }
    const NetTime now = netNow();
    // How late the packet is: the server's time minus the time it covers (the client's estimate of the server's
    // time when it sent it). Read without consuming: the buffer reads the record itself.
    BitReader peek = r;
    const NetTime covered = peek.readVarInt();
    if (!m->inputs->read(r, now, inputLimits(client))) return;
    m->inputAckDue = true;
    if (peek.ok()) {
        const float lagMs = static_cast<float>(now - covered) * 1e-3f;
        InputLag& lag = m->lag;
        if (lag.samples == 0) lag.ms = lagMs;
        // smoothed over ~30 packets; jitter = mean deviation
        lag.jitterMs += (std::abs(lagMs - lag.ms) - lag.jitterMs) * 0.05f;
        lag.ms += (lagMs - lag.ms) * 0.05f;
        ++lag.samples;
    }
}

const InputBuffer* MapInstance::inputs(ClientId client) const {
    auto it = members_.find(client);
    return it != members_.end() ? it->second.inputs.get() : nullptr;
}

std::span<const InputEvent> MapInstance::newInputs(ClientId client) const {
    auto it = members_.find(client);
    if (it == members_.end()) return {};
    return it->second.newInputs;
}

MapInstance::InputLag MapInstance::inputLag(ClientId client) const {
    auto it = members_.find(client);
    return it != members_.end() ? it->second.lag : InputLag{};
}

InputTimeLimits MapInstance::inputLimits(ClientId client) const {
    InputTimeLimits limits;
    const NetTime maxAge = msToNetTime(settings_.maxInputAgeMs);
    limits.future = msToNetTime(settings_.inputFutureMs);
    limits.maxAge = maxAge;
    limits.ratePerSecond = settings_.inputRatePerSecond;
    limits.rateBurst = settings_.inputRateBurst;
    auto it = members_.find(client);
    if (it == members_.end() || it->second.lag.samples < 8) return limits;
    // the measured lag of its inputs, its variation and a margin: an input older than that was held back
    const InputLag& lag = it->second.lag;
    const NetTime expected = msToNetTime(std::max(0.0f, lag.ms) + 4.0f * lag.jitterMs + 50.0f);
    limits.maxAge = std::clamp<NetTime>(expected, 100 * kNetMillisecond, maxAge);
    return limits;
}

EntityId MapInstance::controlledCharacter(const Member& c) {
    if (!physics_ || characterId_ == kInvalidComponent || c.viewer == kInvalidEntity) return kInvalidEntity;
    if (world_.owner(c.viewer) != c.id || !world_.has(characterId_, c.viewer) || !physics_->hasCharacter(c.viewer)) return kInvalidEntity;
    return c.viewer;
}

void MapInstance::moveCharacters() {
    if (!physics_ || characterId_ == kInvalidComponent) return;
    const float tickDt = tickInterval();
    // Players: their commands, a few more per tick than real time allows, so that late ones catch up. Over time only as
    // many as real time allows (Member::commandAllowance): a hacked client that sends more cannot run faster.
    const size_t perTick = static_cast<size_t>(std::ceil(kCommandRate * tickDt)) + 2;
    // real time: by the clock (a server that cannot keep its tick rate must not slow its players down), at least a tick
    // (tests that run faster than real time)
    const double clock = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double before = commandClock_;
    commandClock_ = before == 0.0 ? clock : std::max(before + tickDt, clock);
    const double earned = before == 0.0 ? 0.0 : (commandClock_ - before) * kCommandRate * kCommandRateSlack;
    const NetTime now = netNow();
    const NetTime future = msToNetTime(settings_.inputFutureMs);
    std::vector<EntityId> playerControlled;
    for (auto& [cid, c] : members_) {
        c.commandAllowance = std::min(c.commandAllowance + earned, static_cast<double>(kMaxQueuedCommands));
        EntityId e = controlledCharacter(c);
        if (e == kInvalidEntity) {
            c.commands.clear();
            continue;
        }
        playerControlled.push_back(e);
        if (c.driveEntity != e) {  // another character (spawned, respawned): nothing drives it yet
            c.driveEntity = e;
            c.driveMemo = {};
            c.lastCommandTime = kNoNetTime;
        }
        // Commands wait for the inputs of their time (ServerSettings::commandsWaitForInputs): game code reads this tick's
        // inputs after the characters moved, so a command at or after one of them waits a tick (what the input starts,
        // e.g. an action that drives the character, is then there for its step, as on the client); so does a command
        // later than the watermark (its inputs are not all here). At most the player's maximum input age.
        const bool wait = settings_.commandsWaitForInputs && c.inputs && c.inputs->started();
        const NetTime maxAge = wait ? inputLimits(cid).maxAge : 0;
        NetTime earliestFresh = kNoNetTime;
        if (wait)
            for (const InputEvent& ev : c.newInputs) {
                if (ev.channel >= kInputChannelEngine && ev.channel < kInputChannelPackage) continue;  // the engine's own (view offsets)
                if (ev.flags & kInputEventRejected) continue;
                if (earliestFresh == kNoNetTime || ev.time < earliestFresh) earliestFresh = ev.time;
            }
        size_t processed = 0;
        bool final = false;  // game code had seen every input up to the last command's time (MoveDriveQuery::confirmedFinal)
        for (size_t n = 0; n < perTick && !c.commands.empty() && c.commandAllowance >= 1.0; ++n) {
            // A command missing in front (its packets were overtaken): the next packets repeat it, wait a little;
            // with more queued than that (it is lost for good), go on without it.
            if (c.lastProcessedCommand != 0 && c.commands.front().sequence != c.lastProcessedCommand + 1 && c.commands.size() < 6) break;
            const proto::MoveCommand& next = c.commands.front();
            const bool inputsSeen = wait && next.time != 0 && (earliestFresh == kNoNetTime || earliestFresh > next.time) &&
                                    next.time <= c.inputs->watermark();
            if (wait && next.time != 0 && !inputsSeen && now - next.time <= maxAge) {
                ++c.commandsHeld;
                break;
            }
            final = inputsSeen;
            proto::MoveCommand cmd = next;
            c.commands.pop_front();
            c.commandAllowance -= 1.0;
            const auto* cc = static_cast<const CharacterController*>(world_.get(characterId_, e));
            MoveIntent intent{proto::axisValue(cmd.x), proto::axisValue(cmd.z), (cmd.buttons & proto::kButtonJump) != 0};
            if (cmd.buttons & proto::kButtonFacing) intent.hasFacing = true, intent.facing = proto::yawValue(cmd.facing);
            // The command's window of time [previous command, this one): what drives the character in it (an action).
            // Its time never runs backwards nor ahead of the server (a client's claim; an honest one never is).
            NetTime time = cmd.time;
            if (time != 0) {
                time = std::min(time, now + future);
                if (c.lastCommandTime != kNoNetTime && time <= c.lastCommandTime) time = c.lastCommandTime + 1;
                if (driveProvider_) {
                    MoveDriveQuery q;
                    q.entity = e;
                    q.from = driveWindowStart(c.lastCommandTime, time);
                    q.to = time;
                    q.dt = kCommandDt;
                    q.before = physics_->characterState(e);
                    if (driveProvider_(q, c.driveMemo, intent.drive)) ++c.drivenSteps;
                }
            }
            CharacterState state = physics_->moveCharacter(e, *cc, intent, kCommandDt);
            physics_->writeCharacter(world_, e, state, Vec3{intent.x, 0.0f, intent.z});
            c.lastProcessedCommand = cmd.sequence;
            if (time != 0) c.lastCommandTime = time;
            ++processed;
        }
        // Where the character is after the last command: the client compares it with its prediction. Only right
        // after a command: in a tick without one (its packets late) the state is not "after command N" any more.
        if (processed == 0) continue;
        CharacterState s = physics_->characterState(e);
        BitWriter& w = c.unreliableRpcs;
        proto::writeMsg(w, Msg::CharacterAck);
        w.writeVarUInt(e);
        w.writeU32(c.lastProcessedCommand);
        for (float v : {s.position.x, s.position.y, s.position.z, s.velocity.x, s.velocity.y, s.velocity.z, s.yaw, s.position.rest.x, s.position.rest.y, s.position.rest.z}) w.writeFloat(v);
        w.writeBool(s.grounded);
        // the command's time and the drive memo after it: the client replays from there
        w.writeVarInt(c.lastCommandTime == kNoNetTime ? 0 : c.lastCommandTime);
        w.writeVarInt(c.driveMemo.run);
        w.writeFloat(c.driveMemo.yaw);
        w.writeBool(final);
    }

    // Everything else with a CharacterController (NPCs): one step per tick towards `move`, while
    // their cell is awake (nobody near: they stand still). What drives them: the tick's window of time.
    std::vector<EntityId> npcs(world_.entitiesWith(characterId_).begin(), world_.entitiesWith(characterId_).end());
    const NetTime tickTime = secondsToNetTime(tickDt);
    for (EntityId e : npcs) {
        if (std::find(playerControlled.begin(), playerControlled.end(), e) != playerControlled.end() || !physics_->hasCharacter(e)) continue;
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, e)); t && !simulation_.awake(t->position)) continue;
        const auto* cc = static_cast<const CharacterController*>(world_.get(characterId_, e));
        Vec3 move = cc->move;
        MoveIntent intent{move.x, move.z, false};
        if (driveProvider_) {
            auto it = npcDrive_.find(e);
            DriveMemo memo = it != npcDrive_.end() ? it->second : DriveMemo{};
            MoveDriveQuery q;
            q.entity = e;
            q.from = now - tickTime;
            q.to = now;
            q.dt = tickDt;
            q.before = physics_->characterState(e);
            driveProvider_(q, memo, intent.drive);
            if (it != npcDrive_.end()) it->second = memo;
            else if (memo != DriveMemo{}) npcDrive_.emplace(e, memo);
        }
        CharacterState state = physics_->moveCharacter(e, *cc, intent, tickDt);
        physics_->writeCharacter(world_, e, state, move);
    }
    if (npcDrive_.size() > 64) std::erase_if(npcDrive_, [&](const auto& kv) { return !world_.alive(kv.first); });
}

void MapInstance::updateSimulation() {
    viewerPositions_.clear();
    hostPlayers(viewerPositions_);
    simulation_.update(viewerPositions_, time());
    if (cellWokeEvent_ >= 0)
        for (const CellWoke& woke : simulation_.woke()) world_.events().emit(static_cast<uint32_t>(cellWokeEvent_), &woke, "Simulation cells");
}

// ---------------------------------------------------------------- connections & input

void MapInstance::handleAck(ClientId client, Tick newest, uint32_t bits) {
    Member* m = member(client);
    if (!m) return;
    Member& c = *m;
    if (newest > tick_) return;  // acks for the future are bogus
    // Oldest first, so newer data always wins.
    for (int i = 32; i >= 1; --i) {
        if ((bits & (1u << (i - 1))) && newest >= static_cast<Tick>(i)) applyAck(c, newest - static_cast<Tick>(i));
    }
    applyAck(c, newest);
}

void MapInstance::applyAck(Member& c, Tick tick) {
    SentSnapshot& snap = c.history[tick % c.history.size()];
    if (snap.tick != tick || snap.acked) return;
    snap.acked = true;
    if (c.loadingTick != 0 && tick >= c.loadingTick) c.loadingTick = 0;
    c.budget.acked(tick, tick_);
    c.spawnPacer.acked(tick, tick_);
    for (const proto::CrowdEntry& entry : snap.crowd) {
        auto view = c.known.find(entry.entity);
        if (view == c.known.end() || !view->second.simplified || tick <= view->second.crowdAckedTick) continue;
        view->second.crowdHas = true;
        view->second.crowdAcked = entry.pose;
        view->second.crowdAckedTick = tick;
    }
    snap.crowd.clear();
    for (const SentEntry& entry : snap.entries) {
        auto view = c.known.find(entry.entity);
        if (view == c.known.end() || tick < view->second.spawnTick) continue;  // entity was re-spawned since
        auto shadow = view->second.comps.find(entry.component);
        if (shadow == view->second.comps.end() || tick <= shadow->second.ackedTick) continue;
        const ComponentDesc& desc = components_.get(entry.component);
        proto::copyFields(desc, shadow->second.acked.data(), entry.values.data(), entry.mask);
        shadow->second.ackedTick = tick;
        // the client has these values of this tick (proto::DeltaHistory): baselines of later differences
        std::vector<Tick>& fieldTicks = shadow->second.fieldTicks;
        if (fieldTicks.size() != desc.fields.size()) fieldTicks.assign(desc.fields.size(), 0);
        std::vector<Tick>& sentSince = shadow->second.sentSince;
        for (size_t i = 0; i < desc.fields.size(); ++i) {
            if (!(entry.mask & (uint64_t{1} << i))) continue;
            fieldTicks[i] = tick;
            if (i < sentSince.size() && sentSince[i] <= tick) sentSince[i] = 0;  // the value sent last arrived
        }
    }
    snap.entries.clear();
}

// ---------------------------------------------------------------- gameplay API

void MapInstance::setViewer(ClientId client, EntityId entity) {
    if (Member* c = member(client)) c->viewer = entity;
}

EntityId MapInstance::viewerOf(ClientId client) const {
    auto it = members_.find(client);
    return it == members_.end() ? kInvalidEntity : it->second.viewer;
}

bool MapInstance::knows(ClientId client, EntityId entity) const {
    auto it = members_.find(client);
    return it != members_.end() && it->second.known.count(entity) != 0;
}

std::vector<ClientId> MapInstance::clients() const {
    std::vector<ClientId> out;
    out.reserve(members_.size());
    for (const auto& [cid, m] : members_) out.push_back(cid);
    std::sort(out.begin(), out.end());
    return out;
}

void MapInstance::queueRpc(Member& c, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    BitWriter& w = reliable ? c.reliableRpcs : c.unreliableRpcs;
    proto::writeMsg(w, Msg::RpcToClient);
    w.writeU32(id);
    w.writeBlob(payload);
}

void MapInstance::sendRpc(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    if (Member* c = member(client)) queueRpc(*c, id, payload, reliable);
}

void MapInstance::sendRpcNearby(EntityId center, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    for (auto& [cid, c] : members_)
        if (c.known.count(center) || c.viewer == center) queueRpc(c, id, payload, reliable);
}

void MapInstance::sendRpcAround(Vec3 position, float radius, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    const float r = radius > 0.0f ? radius : settings_.interestRadius;
    for (auto& [cid, c] : members_) {
        const auto* t = c.viewer != kInvalidEntity && transformId_ != kInvalidComponent ? static_cast<const Transform*>(world_.get(transformId_, c.viewer)) : nullptr;
        if (t) {
            const float dx = t->position.x - position.x, dz = t->position.z - position.z;
            if (dx * dx + dz * dz > r * r) continue;
        }
        queueRpc(c, id, payload, reliable);
    }
}

void MapInstance::broadcastRpc(RpcId id, std::span<const uint8_t> payload, bool reliable) {
    for (auto& [cid, c] : members_) queueRpc(c, id, payload, reliable);
}

// ---------------------------------------------------------------- loading screens

namespace {
// A text for a loading screen, cut between letters.
std::string shortText(std::string text) {
    if (text.size() <= proto::kMaxLoadingText) return text;
    size_t length = proto::kMaxLoadingText;
    while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
    text.resize(length);
    return text;
}
}  // namespace

double MapInstance::wallClock() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

MapInstance::LoadingHold* MapInstance::loadingHold(uint64_t id) {
    const auto it = std::find_if(loadingHolds_.begin(), loadingHolds_.end(), [&](const LoadingHold& h) { return h.id == id; });
    return it == loadingHolds_.end() ? nullptr : &*it;
}

uint64_t MapInstance::beginLoading(ClientId client, std::string text) {
    LoadingHold h;
    h.id = nextLoadingHold_++;
    h.client = client;
    h.text = shortText(std::move(text));
    h.since = wallClock();
    loadingHolds_.push_back(std::move(h));
    return loadingHolds_.back().id;
}

void MapInstance::loadingProgress(uint64_t hold, float progress) {
    if (LoadingHold* h = loadingHold(hold); h && std::isfinite(progress)) h->progress = std::max(h->progress, std::clamp(progress, 0.0f, 1.0f));
}

void MapInstance::loadingText(uint64_t hold, std::string text) {
    LoadingHold* h = loadingHold(hold);
    if (!h) return;
    text = shortText(std::move(text));
    if (h->text == text) return;
    h->text = std::move(text);
    ++h->textVersion;
}

void MapInstance::endLoading(uint64_t hold) {
    if (LoadingHold* h = loadingHold(hold); h && h->endedAt < 0.0) h->endedAt = wallClock();
}

void MapInstance::endAllLoading() {
    for (LoadingHold& h : loadingHolds_)
        if (h.endedAt < 0.0) h.endedAt = wallClock();
}

bool MapInstance::loadingCovered(uint64_t hold) const {
    const LoadingHold* h = const_cast<MapInstance*>(this)->loadingHold(hold);
    if (!h || wallClock() - h->since > settings_.loadingAnswerTimeout) return true;
    for (const auto& [id, m] : members_) {
        if (h->client != kNoClient && h->client != id) continue;
        if (std::none_of(m.loadingHolds.begin(), m.loadingHolds.end(), [&](const Member::ToldHold& t) { return t.hold == hold && t.covered; }))
            return false;
    }
    return true;
}

bool MapInstance::isLoading(ClientId client) const {
    const auto it = members_.find(client);
    return it != members_.end() && it->second.loading;
}

bool MapInstance::firstViewSent(ClientId client) const {
    const auto it = members_.find(client);
    return it != members_.end() && it->second.firstView;
}

void MapInstance::handleLoadingState(ClientId client, BitReader& r) {
    const auto answer = static_cast<proto::LoadingAnswer>(r.readU8());
    const uint64_t hold = answer == proto::LoadingAnswer::Covered ? r.readVarUInt() : 0;
    Member* m = member(client);
    if (!r.ok() || !m || answer > proto::LoadingAnswer::Playing) {
        r.fail();
        return;
    }
    switch (answer) {
        case proto::LoadingAnswer::Covered:
            for (Member::ToldHold& t : m->loadingHolds)
                if (t.hold == hold) t.covered = true;
            break;
        case proto::LoadingAnswer::Loading:
            m->loading = true;
            m->joinedAt = wallClock();  // loadingTimeout counts from here
            break;
        case proto::LoadingAnswer::Playing: playerLoaded(*m); break;
    }
}

void MapInstance::playerLoaded(Member& m) {
    m.loading = false;
    if (std::exchange(m.loadedOnce, true) || playerLoadedEvent_ < 0) return;
    const PlayerLoaded event{m.id};
    world_.events().emit(static_cast<uint32_t>(playerLoadedEvent_), &event, "Maps");
}

void MapInstance::updateLoading() {
    const double now = wallClock();
    if (settings_.loadingTimeout > 0.0f)
        for (auto& [id, m] : members_)
            if (m.loading && now - m.joinedAt > settings_.loadingTimeout) playerLoaded(m);
    // ended, and every player it was for knows
    std::erase_if(loadingHolds_, [&](const LoadingHold& h) {
        if (h.endedAt < 0.0) {
            return h.client != kNoClient && !members_.count(h.client);  // the player is gone
        }
        return std::none_of(members_.begin(), members_.end(), [&](const auto& entry) {
            const auto& told = entry.second.loadingHolds;
            return std::any_of(told.begin(), told.end(), [&](const Member::ToldHold& t) { return t.hold == h.id; });
        });
    });
}

// What changed about the loading screens of a player. ticking: the state of this tick goes out too (false: a paused server,
// whose world the players have already).
void MapInstance::writeLoading(Member& m, BitWriter& w, bool ticking) {
    constexpr double kArrivalLimit = 10.0;  // s: a crowd that never comes to an end holds no screen longer
    auto op = [&](proto::LoadingOp kind) {
        proto::writeMsg(w, Msg::Loading);
        w.writeU8(static_cast<uint8_t>(kind));
    };
    const bool everything = !ticking || m.waiting.empty();
    const double now = loadingHolds_.empty() && m.firstView ? 0.0 : wallClock();
    if (!m.firstView && (everything || now - m.joinedAt > kArrivalLimit)) {
        m.firstView = true;
        op(proto::LoadingOp::FirstView);
    }
    for (const LoadingHold& h : loadingHolds_) {
        if (h.client != kNoClient && h.client != m.id) continue;
        auto told = std::find_if(m.loadingHolds.begin(), m.loadingHolds.end(), [&](const Member::ToldHold& t) { return t.hold == h.id; });
        if (told == m.loadingHolds.end()) {
            if (h.endedAt >= 0.0) continue;
            op(proto::LoadingOp::Show);
            w.writeVarUInt(h.id);
            w.writeString(h.text);
            told = m.loadingHolds.insert(m.loadingHolds.end(), {h.id, -1.0f, h.textVersion, false});
        }
        if (told->text != h.textVersion) {
            told->text = h.textVersion;
            op(proto::LoadingOp::Text);
            w.writeVarUInt(h.id);
            w.writeString(h.text);
        }
        if (h.progress != told->progress) {
            told->progress = h.progress;
            op(proto::LoadingOp::Progress);
            w.writeVarUInt(h.id);
            w.writeFloat(h.progress);
        }
        if (h.endedAt >= 0.0 && (everything || now - h.endedAt > kArrivalLimit)) {
            op(proto::LoadingOp::Release);
            w.writeVarUInt(h.id);
            w.writeU32(ticking ? tick_ : 0);
            if (ticking) m.loadingTick = tick_;
            m.loadingHolds.erase(told);
        }
    }
}

// ---------------------------------------------------------------- replication

uint32_t MapInstance::sendInterval(EntityId e, float distSq) const {
    const ServerSettings::Crowd& crowd = settings_.crowd;
    const uint32_t far = std::max<uint32_t>(1, crowd.farSendInterval);
    if (far <= 1) return 1;
    const float near = std::max(0.0f, crowd.fullRateDistance);
    if (distSq <= near * near) return 1;  // also the player's own entities and global ones (distance 0)
    // what lag compensation rewinds and what a group shows closely: every tick
    if (historyShapeId_ != kInvalidComponent && world_.has(historyShapeId_, e)) return 1;
    if (groups_ && groups_->groupOf(e) != 0) return 1;
    const float span = settings_.interestRadius - near;
    const float t = span > 0.0f ? std::clamp((std::sqrt(distSq) - near) / span, 0.0f, 1.0f) : 1.0f;
    return 1 + static_cast<uint32_t>(std::lround(t * static_cast<float>(far - 1)));
}

uint64_t MapInstance::replicatedMask(const ComponentDesc& desc, bool isOwner) const {
    return desc.unreliableMask | desc.reliableMask | (isOwner ? desc.ownerOnlyMask : 0);
}

void MapInstance::writeComponentFull(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, bool isOwner) {
    uint64_t mask = replicatedMask(desc, isOwner);
    w.writeVarUInt(desc.id);
    proto::writeMask(w, desc, mask);
    proto::writeFields(w, desc, data, mask);
}

void MapInstance::writeSpawn(BitWriter& w, Member& c, EntityId e, bool simplified) {
    const bool isOwner = world_.owner(e) == c.id;
    ++stats_.spawns;
    EntityView& view = c.known[e];
    view = EntityView{};
    view.spawnTick = tick_;
    view.isOwner = isOwner;
    view.simplified = simplified;
    c.simplifiedCount += simplified;
    if (simplified) {  // the spawn brings the exact place; sheets go on from there
        const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
        view.crowdAcked = view.crowdLast = proto::crowdPose(t->position, t->rotation, settings_.crowd.simplifiedPrecision);
        view.crowdHas = true;
        view.crowdAckedTick = view.crowdSent = tick_;
    }
    auto sent = [&](ComponentId id) { return components_.get(id).replicated() && (!simplified || look_[id]); };

    const auto* comps = world_.componentsOf(e);
    uint32_t count = 0;
    for (ComponentId id : *comps)
        if (sent(id)) ++count;

    proto::writeMsg(w, Msg::Spawn);
    w.writeVarUInt(e);
    w.writeU32(tick_);
    w.writeBool(isOwner);
    w.writeVarUInt(count);
    for (ComponentId id : *comps) {
        const ComponentDesc& desc = components_.get(id);
        if (!sent(id)) continue;
        const auto* data = static_cast<const uint8_t*>(world_.get(id, e));
        writeComponentFull(w, desc, data, isOwner);
        CompShadow& shadow = view.comps[id];
        shadow.acked.assign(data, data + desc.size);
        shadow.reliableSent.assign(data, data + desc.size);
        shadow.ackedTick = tick_;
    }
}

void MapInstance::reclassify(EntityId e) {
    // Replicated at all? (ServerOnly never leaves the server, every client has its own Static copy.)
    bool replicated = false;
    if (const auto* comps = world_.componentsOf(e);
        comps && !(serverOnlyId_ != kInvalidComponent && world_.has(serverOnlyId_, e)) && !(staticId_ != kInvalidComponent && world_.has(staticId_, e)))
        for (ComponentId id : *comps)
            if (components_.get(id).replicated()) {
                replicated = true;
                break;
            }

    auto it = tracked_.find(e);
    if (it != tracked_.end()) {  // forget where it was
        const Tracked& old = it->second;
        if (old.placement == Placement::Grid) grid_.remove(e);
        else if (old.placement == Placement::Wide) wide_.erase(e);
        else globals_.erase(e);
        if (old.owner != kNoClient)
            if (auto o = owned_.find(old.owner); o != owned_.end() && o->second.erase(e) && o->second.empty()) owned_.erase(o);
        if (!replicated) tracked_.erase(it);
    }
    if (!replicated) return;

    Tracked& now = tracked_[e];
    now.owner = world_.owner(e);
    const auto* relevance = relevanceId_ != kInvalidComponent ? static_cast<const Relevance*>(world_.get(relevanceId_, e)) : nullptr;
    now.radius = relevance ? std::max(relevance->radius, 0.0f) : 0.0f;
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
    bool global = alwaysRelevantId_ != kInvalidComponent && world_.has(alwaysRelevantId_, e);
    for (size_t g = 0; !global && g < globalComponents_.size(); ++g) global = world_.has(globalComponents_[g], e);
    if (!t || global) {
        now.placement = Placement::Global;
        globals_.insert(e);
    } else if (now.radius > settings_.interestRadius) {
        now.placement = Placement::Wide;  // checked against every client: a grid query that big would cost everyone
        wide_.insert(e);
    } else {
        now.placement = Placement::Grid;
        grid_.update(e, t->position, now.radius);
    }
    if (now.owner != kNoClient) owned_[now.owner].insert(e);
}

void MapInstance::syncInterest() {
    // Entities created / destroyed, components added / removed, owners changed.
    for (EntityId e : world_.takeStructuralChanges()) {
        reclassify(e);
        if (world_.alive(e)) changedAt_.set(e, tick_);
        else changedAt_.erase(e);
    }
    // Relevance radii are plain fields: game code may change them any time.
    if (relevanceId_ != kInvalidComponent) {
        std::vector<EntityId> changed;
        world_.forEachWith(relevanceId_, [&](EntityId e, const void* data) {
            auto it = tracked_.find(e);
            if (it != tracked_.end() && std::max(static_cast<const Relevance*>(data)->radius, 0.0f) != it->second.radius) changed.push_back(e);
        });
        for (EntityId e : changed) reclassify(e);
    }
    bodyParts_.clear();
    placelessParts_.clear();
    const ColliderComponents& colliders = resolvedComponents<ColliderComponents>(components_);
    if (colliders.collider)
        world_.forEachWith(colliders.collider.id, [&](EntityId e, const void* data) {
            if (static_cast<const Collider*>(data)->body == kInvalidEntity) return;
            const EntityId body = colliderBody(world_, colliders, e);
            if (body == e || body == kInvalidEntity || !tracked_.count(body) || !tracked_.count(e)) return;
            bodyParts_.push_back({e, body});
            if (!world_.has(transformId_, e)) placelessParts_.insert(e);
        });
    // Positions: an entity changes its grid cell only when it crossed a cell border.
    world_.forEachWith(transformId_, [&](EntityId e, const void* data) {
        if (grid_.contains(e)) {
            auto it = tracked_.find(e);
            grid_.update(e, static_cast<const Transform*>(data)->position, it != tracked_.end() ? it->second.radius : 0.0f);
        }
    });
}

void MapInstance::noteChanges() {
    seen_.resize(components_.count());
    for (size_t c = 0; c < components_.count(); ++c) {
        const auto id = static_cast<ComponentId>(c);
        const ComponentDesc& desc = components_.get(id);
        if (!desc.replicated()) continue;
        const std::vector<EntityId>& entities = world_.entitiesWith(id);
        const auto* data = static_cast<const uint8_t*>(world_.denseData(id));
        const size_t stride = desc.stride, size = entities.size() * stride;
        Seen& seen = seen_[c];
        if (seen.entities == entities && (size == 0 || std::memcmp(seen.data.data(), data, size) == 0)) continue;
        seen.entities.resize(entities.size(), kInvalidEntity);
        seen.data.resize(size);
        const uint64_t fields = replicatedMask(desc, true);
        for (size_t i = 0; i < entities.size(); ++i) {
            const uint8_t* now = data + i * stride;
            uint8_t* before = seen.data.data() + i * stride;
            if (seen.entities[i] == entities[i]) {
                // (a value that is sent as the same bits did not change; the older one stays, so a slow drift is still noticed)
                if (std::memcmp(before, now, desc.size) == 0 || proto::diffFields(desc, now, before, fields) == 0) continue;
            }
            seen.entities[i] = entities[i];
            std::memcpy(before, now, stride);
            changedAt_.set(entities[i], tick_);
        }
    }
}

void MapInstance::flushMessages() {
    for (auto& [id, c] : members_) {
        BitWriter loading;
        writeLoading(c, loading, false);
        if (!loading.empty()) {
            loading.append(c.reliableRpcs);
            c.reliableRpcs = std::move(loading);
        }
        if (!c.reliableRpcs.empty()) {
            BitWriter reliable;
            reliable.append(c.reliableRpcs);
            proto::writeMsg(reliable, Msg::End);
            host_.send(c.id, Channel::Reliable, reliable.bytes());
            stats_.reliableBytes += reliable.byteCount();
            c.reliableRpcs.clear();
        }
        if (!c.unreliableRpcs.empty()) {
            BitWriter packet;
            proto::writeMsg(packet, Msg::Epoch);
            packet.writeVarUInt(host_.epochOf(c.id));
            packet.append(c.unreliableRpcs);
            proto::writeMsg(packet, Msg::End);
            host_.send(c.id, Channel::Unreliable, packet.bytes());
            stats_.unreliableBytes += packet.byteCount();
            c.unreliableRpcs.clear();
        }
    }
}

void MapInstance::setDrivenFields(EntityId entity, ComponentId component, uint64_t mask) {
    const uint64_t key = (uint64_t{entity} << 16) | component;
    if (drivenFields(entity, component) == mask) return;
    if (world_.alive(entity)) changedAt_.set(entity, tick_ + 1);  // the next tick looks at it again
    if (mask) driven_[key] = mask;
    else driven_.erase(key);
}

uint64_t MapInstance::drivenFields(EntityId entity, ComponentId component) const {
    if (driven_.empty()) return 0;
    auto it = driven_.find((uint64_t{entity} << 16) | component);
    return it == driven_.end() ? 0 : it->second;
}

void MapInstance::replicate() {
    syncInterest();
    // driven fields of entities that are gone
    if (!driven_.empty())
        for (auto it = driven_.begin(); it != driven_.end();) {
            if (!world_.has(static_cast<ComponentId>(it->first & 0xFFFF), static_cast<EntityId>(it->first >> 16))) it = driven_.erase(it);
            else ++it;
        }
    if (!members_.empty()) noteChanges();

    for (auto& [cid, c] : members_) {

        // --- who should this client see?
        std::unordered_map<EntityId, float> relevant;
        for (EntityId e : globals_)
            if (placelessParts_.empty() || !placelessParts_.count(e)) relevant[e] = 0.0f;
        if (auto it = owned_.find(c.id); it != owned_.end())
            for (EntityId e : it->second) relevant[e] = 0.0f;
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, c.viewer))) {
            // An entity comes into view within its radius and leaves beyond radius * hysteresis.
            const float view = settings_.interestRadius, hysteresis = settings_.interestHysteresis;
            auto consider = [&](EntityId e, float d2, float radius) {
                const float enter = radius > 0.0f ? radius : view;
                const float leave = enter * hysteresis;
                if (d2 <= enter * enter || (d2 <= leave * leave && c.known.count(e))) relevant.emplace(e, d2);
            };
            grid_.query(t->position, view * hysteresis, consider);
            for (EntityId e : wide_) {
                const auto* wt = static_cast<const Transform*>(world_.get(transformId_, e));
                if (!wt) continue;
                const float dx = wt->position.x - t->position.x, dz = wt->position.z - t->position.z;
                consider(e, dx * dx + dz * dz, tracked_[e].radius);
            }
        }
        for (const BodyPart& part : bodyParts_)
            if (auto it = relevant.find(part.body); it != relevant.end()) relevant.emplace(part.entity, float{it->second});

        BitWriter reliable;

        // --- despawn what is no longer relevant
        for (auto it = c.known.begin(); it != c.known.end();) {
            if (!relevant.count(it->first)) {
                proto::writeMsg(reliable, Msg::Despawn);
                reliable.writeVarUInt(it->first);
                it = c.known.erase(it);
            } else {
                ++it;
            }
        }

        // --- update known entities, spawn new ones
        struct Candidate {
            EntityId entity;
            float distSq;
            uint32_t starvation;
            std::vector<std::pair<ComponentId, uint64_t>> comps;
            float priority = 0.0f;  // the highest of its changed components (ServerSettings::crowd.priorities)
            uint32_t interval = 1;  // send it every Nth tick (its distance)
        };
        std::vector<Candidate> candidates;
        // 0: no budget (a local game: the network is in memory; its players over ENet have one). Without one,
        // everything goes every tick in full: there is no bandwidth to save.
        const bool crowd = host_.snapshotBudget(c.id, settings_.snapshotBudgetBytes) != 0;
        const bool deltas = crowd && settings_.crowd.deltaCompression;

        std::vector<CrowdDue> crowdPoses;  // far members of crowds whose place is due
        if (c.crowdInterval == 0) c.crowdInterval = std::max<uint32_t>(1, settings_.crowd.simplifiedInterval);
        c.simplifiedCount = 0;
        const bool spread = crowd && settings_.spawns.spread;
        std::vector<Arrival> arrivals;

        for (const auto& [e, d2] : relevant) {
            auto known = c.known.find(e);
            const bool simplified = crowd && simplifiedFor(c, e, d2, known != c.known.end() && known->second.simplified);
            if (known == c.known.end()) {
                // its own, global ones and members of groups at once (the distance of the first two is 0)
                if (spread && d2 > 0.0f && (!groups_ || groups_->groupOf(e) == 0)) arrivals.push_back({e, d2, simplified});
                else writeSpawn(reliable, c, e, simplified);
                continue;
            }
            EntityView& view = known->second;
            // At rest: the player has all of it, and nothing changed since (its components and owner neither: syncInterest).
            if (view.quiet != 0 && !simplified && changedAt_.find(e) <= view.quiet) continue;
            const size_t reliableBefore = reliable.bitCount();
            const bool isOwner = world_.owner(e) == c.id;
            const auto* comps = world_.componentsOf(e);

            if (view.isOwner != isOwner) {
                // Ownership changed: owner-only fields must be (re)sent, simplest is a re-spawn.
                proto::writeMsg(reliable, Msg::Despawn);
                reliable.writeVarUInt(e);
                writeSpawn(reliable, c, e, simplified);
                continue;
            }
            c.simplifiedCount += simplified;
            if (view.simplified != simplified) {
                // The loops below take away or add the components that are not its look. Coming closer, the place goes again in
                // full with them (reliable: an entity that stands still would keep its rounded one).
                view.simplified = simplified;
                view.quiet = 0;
                view.crowdHas = false;
                view.crowdSent = view.crowdAckedTick = view.simplifiedSince = tick_;
                if (!simplified) view.comps.erase(transformId_);
            }

            // removed components (and, simplified, everything but its look)
            for (auto it = view.comps.begin(); it != view.comps.end();) {
                if (!world_.has(it->first, e) || (simplified && !look_[it->first])) {
                    proto::writeMsg(reliable, Msg::RemoveComponent);
                    reliable.writeVarUInt(e);
                    reliable.writeVarUInt(it->first);
                    it = view.comps.erase(it);
                } else {
                    ++it;
                }
            }

            Candidate cand{e, d2, view.starvation, {}};
            for (ComponentId id : *comps) {
                const ComponentDesc& desc = components_.get(id);
                if (!desc.replicated() || (simplified && !look_[id])) continue;
                const auto* data = static_cast<const uint8_t*>(world_.get(id, e));
                auto shadowIt = view.comps.find(id);
                if (shadowIt == view.comps.end()) {  // added component
                    proto::writeMsg(reliable, Msg::AddComponent);
                    reliable.writeVarUInt(e);
                    reliable.writeU32(tick_);
                    writeComponentFull(reliable, desc, data, isOwner);
                    CompShadow& s = view.comps[id];
                    s.acked.assign(data, data + desc.size);
                    s.reliableSent.assign(data, data + desc.size);
                    s.ackedTick = tick_;
                    continue;
                }
                // computed by the owner itself (predicted game code): it gets the server's state in PredictionAck
                if (isOwner && predicted_.any() && predicted_.takesPart(world_, e, id)) continue;
                CompShadow& shadow = shadowIt->second;
                const uint64_t driven = drivenFields(e, id);  // computed by both sides: not sent
                uint64_t reliableFields = (desc.reliableMask | (isOwner ? desc.ownerOnlyMask : 0)) & ~driven;
                if (uint64_t mask = proto::diffFields(desc, data, shadow.reliableSent.data(), reliableFields)) {
                    proto::writeMsg(reliable, Msg::ReliableUpdate);
                    reliable.writeVarUInt(e);
                    reliable.writeVarUInt(id);
                    proto::writeMask(reliable, desc, mask);
                    proto::writeFields(reliable, desc, data, mask);
                    proto::copyFields(desc, shadow.reliableSent.data(), data, mask);
                }
                if (simplified && id == transformId_) {  // its place goes in the sheets
                    if (!driven) crowdDue(c, e, view, d2, crowdPoses);
                    continue;
                }
                // What differs from the value the client confirmed, and what was sent since and is not confirmed: a value that
                // went back to the confirmed one goes again too, the client may have the one in between (its confirmation lost).
                const uint64_t unreliableFields = desc.unreliableMask & ~driven;
                uint64_t mask = proto::diffFields(desc, data, shadow.acked.data(), unreliableFields);
                for (size_t i = 0; i < shadow.sentSince.size(); ++i)
                    if (shadow.sentSince[i] != 0) mask |= (uint64_t{1} << i) & unreliableFields;
                if (mask) cand.comps.emplace_back(id, mask);
            }
            if (cand.comps.empty()) {
                // (not what the player owns: the predicted components go another way)
                if (!simplified && !isOwner && reliable.bitCount() == reliableBefore) view.quiet = tick_;
                continue;
            }
            for (auto [id, mask] : cand.comps) cand.priority = std::max(cand.priority, priorities_[id]);
            if (crowd) {
                cand.interval = simplified ? c.crowdInterval : sendInterval(e, d2);
                // not yet: the client interpolates between the samples it has (the snapshot tells it the interval)
                if (cand.interval > 1 && view.lastSent != 0 && tick_ - view.lastSent < cand.interval) {
                    ++stats_.updatesDeferred;
                    continue;
                }
            }
            candidates.push_back(std::move(cand));
        }

        spawnArrivals(c, arrivals, relevant, reliable);
        writeLoading(c, reliable, true);  // after the spawns: "everything around you is there"

        // --- unreliable snapshot: members of high-fidelity groups first (their positions matter most), then by the
        // priority of what changed times the ticks it has waited (a low priority entity still comes once it waited
        // long enough), then closest, until the budget is used
        std::vector<uint8_t> grouped(candidates.size(), 0);
        if (groups_)
            for (size_t i = 0; i < candidates.size(); ++i) grouped[i] = groups_->groupOf(candidates[i].entity) != 0;
        std::vector<uint32_t> order(candidates.size());
        for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
        auto score = [](const Candidate& cand) { return cand.priority * static_cast<float>(cand.starvation + 1); };
        std::sort(order.begin(), order.end(), [&](uint32_t ia, uint32_t ib) {
            const Candidate &a = candidates[ia], &b = candidates[ib];
            if (grouped[ia] != grouped[ib]) return grouped[ia] > grouped[ib];
            const float sa = score(a), sb = score(b);
            if (sa != sb) return sa > sb;
            return a.distSq < b.distSq;
        });

        const uint32_t budget = budgetOf(c, reliable.byteCount());
        std::vector<CrowdSheet> sheets = makeCrowdSheets(crowdPoses);
        size_t sheetBits = 0;
        for (const CrowdSheet& s : sheets) sheetBits += s.bits.bitCount();

        BitWriter unreliable;
        SentSnapshot& record = c.history[tick_ % c.history.size()];
        record = SentSnapshot{};
        record.tick = tick_;
        bool snapshot = false, limited = false;
        // (an empty one while entities wait: its confirmation tells how the connection takes them; and until the player's
        // client has the tick at which a loading screen may go)
        if (!candidates.empty() || !sheets.empty() || !c.waiting.empty() || c.loadingTick != 0) {
            snapshot = true;
            proto::writeMsg(unreliable, sheets.empty() ? Msg::Snapshot : Msg::CrowdSnapshot);
            unreliable.writeU32(tick_);
            const size_t totalBits = budget ? size_t{budget} * 8 : SIZE_MAX;
            // the sheets of far crowds are sure of a quarter of the budget, and take what the others leave
            const size_t budgetBits = budget ? totalBits - std::min(sheetBits, totalBits / 4) : SIZE_MAX;
            BitWriter entityBits;
            bool truncated = false;
            for (uint32_t index : order) {
                Candidate& cand = candidates[index];
                EntityView& view = c.known[cand.entity];
                if (truncated) {
                    ++view.starvation;
                    continue;
                }
                entityBits.clear();
                entityBits.writeVarUInt(cand.entity);
                proto::writeSendInterval(entityBits, cand.interval);
                entityBits.writeVarUInt(cand.comps.size());
                uint32_t deltaFields = 0;
                for (auto [id, mask] : cand.comps) {
                    const ComponentDesc& desc = components_.get(id);
                    entityBits.writeVarUInt(id);
                    proto::writeMask(entityBits, desc, mask);
                    proto::DeltaBaseline baseline;
                    if (deltas) {
                        const CompShadow& shadow = view.comps[id];
                        if (shadow.fieldTicks.size() == desc.fields.size()) baseline = {shadow.acked.data(), shadow.fieldTicks.data(), tick_};
                    }
                    deltaFields += proto::writeSnapshotFields(entityBits, desc, static_cast<const uint8_t*>(world_.get(id, cand.entity)), mask, baseline);
                }
                // Always send at least one entity, even if it alone exceeds the budget.
                if (!record.entries.empty() && unreliable.bitCount() + entityBits.bitCount() > budgetBits) {
                    truncated = true;
                    ++view.starvation;
                    continue;
                }
                unreliable.append(entityBits);
                view.starvation = 0;
                view.lastSent = tick_;
                stats_.deltaFields += deltaFields;
                for (auto [id, mask] : cand.comps) {
                    const auto* data = static_cast<const uint8_t*>(world_.get(id, cand.entity));
                    const ComponentDesc& desc = components_.get(id);
                    CompShadow& shadow = view.comps[id];
                    if (shadow.sentSince.size() != desc.fields.size()) shadow.sentSince.assign(desc.fields.size(), 0);
                    // (reliableSent: unreliable fields have the value sent last there)
                    const uint64_t changed = proto::diffFields(desc, data, shadow.reliableSent.data(), mask);
                    for (size_t i = 0; i < desc.fields.size(); ++i)
                        if ((mask >> i & 1) && ((changed >> i & 1) || shadow.sentSince[i] == 0)) shadow.sentSince[i] = tick_;
                    proto::copyFields(desc, shadow.reliableSent.data(), data, mask);
                    record.entries.push_back(
                        SentEntry{cand.entity, id, mask, std::vector<uint8_t>(data, data + components_.get(id).size)});
                }
            }
            unreliable.writeVarUInt(kInvalidEntity);  // end of snapshot
            limited = truncated;
            if (!sheets.empty()) {
                size_t count = 0, bits = unreliable.bitCount();
                for (const CrowdSheet& s : sheets) {  // at least one, even if it alone exceeds the budget
                    if (count > 0 && bits + s.bits.bitCount() > totalBits) break;
                    bits += s.bits.bitCount();
                    ++count;
                }
                const size_t before = unreliable.bitCount();
                unreliable.writeFloat(settings_.crowd.simplifiedPrecision);
                proto::writeSendInterval(unreliable, c.crowdInterval);
                unreliable.writeVarUInt(count);
                for (size_t i = 0; i < count; ++i) {
                    const CrowdSheet& s = sheets[i];
                    unreliable.append(s.bits);
                    for (size_t k = 0; k < s.members.size(); ++k) {
                        s.views[k]->crowdLast = s.members[k].pose;
                        s.views[k]->crowdSent = tick_;
                    }
                    record.crowd.insert(record.crowd.end(), s.members.begin(), s.members.end());
                }
                stats_.crowdSheets += count;
                stats_.crowdPoses += record.crowd.size();
                stats_.crowdBytes += (unreliable.bitCount() - before + 7) / 8;
                limited |= count < sheets.size();
                // Places that wait much longer than they should: rather send all of them less often (the client is told, so
                // they still move smoothly) than some of them at random times. At most 4 times: beyond it, whoever waited
                // longest goes first.
                const uint32_t base = std::max<uint32_t>(1, settings_.crowd.simplifiedInterval);
                if (count < sheets.size() && sheets[count].waited > c.crowdInterval + c.crowdInterval / 2) {
                    c.crowdInterval = std::min(c.crowdInterval + 1, base * 4);
                    c.crowdCalm = 0;
                } else if (count < sheets.size()) {
                    c.crowdCalm = 0;
                } else if (++c.crowdCalm > 2 * c.crowdInterval && c.crowdInterval > base) {
                    --c.crowdInterval;
                    c.crowdCalm = 0;
                }
            }
            ++stats_.snapshotsSent;
            if (limited) ++stats_.snapshotsTruncated;
        }

        if (!c.predicted.empty()) writePredictionAcks(c, unreliable);
        if (groups_) writeGroups(c, reliable);
        if (c.inputAckDue && c.inputs) {  // the input stream: what the client may stop repeating
            proto::writeMsg(unreliable, Msg::InputAck);
            unreliable.writeVarUInt(c.inputs->next());
            c.inputAckDue = false;
        }
        // --- RPCs go after state, so handlers see up-to-date components
        reliable.append(c.reliableRpcs);
        unreliable.append(c.unreliableRpcs);
        c.reliableRpcs.clear();
        c.unreliableRpcs.clear();

        if (!reliable.empty()) {
            proto::writeMsg(reliable, Msg::End);
            host_.send(c.id, Channel::Reliable, reliable.bytes());
            stats_.reliableBytes += reliable.byteCount();
        }
        if (!unreliable.empty()) {
            // The map epoch first: a client that moved on drops what is left of this instance.
            BitWriter packet;
            proto::writeMsg(packet, Msg::Epoch);
            packet.writeVarUInt(host_.epochOf(c.id));
            packet.append(unreliable);
            proto::writeMsg(packet, Msg::End);
            host_.send(c.id, Channel::Unreliable, packet.bytes());
            stats_.unreliableBytes += packet.byteCount();
            if (snapshot) {
                c.budget.sent(tick_, packet.byteCount(), limited);
                c.spawnPacer.sent(tick_);
            }
        }
    }
}

}  // namespace me
