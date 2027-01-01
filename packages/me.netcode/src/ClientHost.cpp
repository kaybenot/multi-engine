#include "me/replication/ClientHost.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <utility>

#include "me/core/JobSystem.h"  // kThreads
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/maps/CellStreamer.h"
#include "me/maps/MapFiles.h"
#include "me/maps/Maps.h"
#include "me/maps/Preload.h"
#include "me/replication/CrowdSheets.h"
#include "me/replication/Protocol.h"
#include "me/replication/ServerHost.h"  // combinedSchemaHash

namespace me {

using proto::Msg;

ClientHost::ClientHost(std::unique_ptr<ITransport> transport, const ComponentRegistry& components,
                       const RpcRegistry& rpcs, ClientSettings settings)
    : transport_(std::move(transport)),
      components_(components),
      rpcs_(rpcs),
      settings_(settings),
      world_(components) {
    world_.useLocalIdRange();
    realtime_ = settings_.realtime;
    predictedComponents_.init(components);
    if (predictedComponents_.any()) realtime_ = true;  // predicted game code lives on the network time axis
    // Field names and kinds as C# describes MultiEngine.MapChanged.
    mapChangedEvent_ = world_.events().registerType<MapChanged>(kMapChangedName, {
        FieldDesc{"Map", offsetof(MapChanged, map), sizeof(MapChanged::map), FieldKind::String},
        FieldDesc{"Instance", offsetof(MapChanged, instance), sizeof(uint32_t), FieldKind::UInt},
    });
    screenShownEvent_ = world_.events().registerType<LoadingScreenChanged>(kLoadingScreenShownName, {
        FieldDesc{"Map", offsetof(LoadingScreenChanged, map), sizeof(LoadingScreenChanged::map), FieldKind::String}});
    screenHiddenEvent_ = world_.events().registerType<LoadingScreenChanged>(kLoadingScreenHiddenName, {
        FieldDesc{"Map", offsetof(LoadingScreenChanged, map), sizeof(LoadingScreenChanged::map), FieldKind::String}});
    ownScreen_ = std::make_unique<LoadingScreen>();
    screen_ = ownScreen_.get();
    transformId_ = components.idOf(kTransformName);
    attachmentId_ = components.idOf(kAttachmentName);
    characterId_ = components.idOf(kCharacterControllerName);
}

ClientHost::ClientHost(TransportFactory connect, const ComponentRegistry& components, const RpcRegistry& rpcs, ClientSettings settings)
    : ClientHost(std::unique_ptr<ITransport>{}, components, rpcs, settings) {
    connect_ = std::move(connect);
    phase_ = Phase::Offline;
}

namespace {
// The client that reports the performance statistics (the editor may run several clients).
std::atomic<ClientHost*> g_perfClient{nullptr};
}  // namespace

ClientHost::~ClientHost() {
    listener_.reset();  // gameplay goes first: it may still look at the world / physics
    systems_.clear();   // then the packages' systems, while everything they unhook from (handlers, hooks) is still there
    // Nobody is left to release what this world and its server held.
    endPreloadsOf(this);
    screen_->releaseAll(LoadingScreen::Owner::Game);
    screen_->releaseAll(LoadingScreen::Owner::Server);
    ClientHost* self = this;
    g_perfClient.compare_exchange_strong(self, nullptr);
}

bool ClientHost::hostTransform(EntityId e, Transform& out) const {
    if (sampleTransform(e, out)) return true;
    const auto* stored = transformId_ != kInvalidComponent ? static_cast<const Transform*>(world_.get(transformId_, e)) : nullptr;
    if (stored) out = *stored;
    return stored != nullptr;
}

void ClientHost::hostPlayers(std::vector<Vec3>& out) const {
    if (Transform t; predicted_ != kInvalidEntity && hostTransform(predicted_, t)) out.push_back(t.position);
}

void ClientHost::reportPerformance() {
    ClientHost* none = nullptr;
    if (g_perfClient.load(std::memory_order_relaxed) != this && !g_perfClient.compare_exchange_strong(none, this)) return;
    perf::set(perf::Stat::Entities, static_cast<double>(world_.entityCount()));
    TransportStats ts;
    const bool connected = transport_ && transportUp_ && !closed_ && transport_->stats(1, ts);
    if (!connected) {
        for (perf::Stat s : {perf::Stat::Ping, perf::Stat::Jitter, perf::Stat::PacketLoss, perf::Stat::BytesIn, perf::Stat::BytesOut,
                             perf::Stat::SnapshotAge, perf::Stat::InterpolationDelay})
            perf::set(s, 0.0);
        perfRate_ = {};
        return;
    }
    // ping: commands confirmed by the server (what the player feels), else the transport's round trip
    perf::set(perf::Stat::Ping, predictionStats_.roundTripMs > 0 ? predictionStats_.roundTripMs : ts.roundTripMs);
    perf::set(perf::Stat::Jitter, ts.jitterMs);
    perf::set(perf::Stat::PacketLoss, ts.lossPercent);
    PerfRate& r = perfRate_;
    if (r.start < 0) {
        r.start = time_;
        r.in = ts.bytesIn;
        r.out = ts.bytesOut;
    } else if (const double span = time_ - r.start; span >= 0.5) {
        r.inRate = static_cast<float>(static_cast<double>(ts.bytesIn - std::min(ts.bytesIn, r.in)) / span);
        r.outRate = static_cast<float>(static_cast<double>(ts.bytesOut - std::min(ts.bytesOut, r.out)) / span);
        r.start = time_;
        r.in = ts.bytesIn;
        r.out = ts.bytesOut;
    }
    perf::set(perf::Stat::BytesIn, r.inRate);
    perf::set(perf::Stat::BytesOut, r.outRate);
    perf::set(perf::Stat::SnapshotAge, lastSnapshotAt_ >= 0 ? (time_ - lastSnapshotAt_) * 1000.0 : 0.0);
    perf::set(perf::Stat::InterpolationDelay,
              tickRate_ && latestTick_ ? std::max(0.0, (static_cast<double>(latestTick_) - renderTick_) * 1000.0 / tickRate_) : 0.0);
}

void ClientHost::setListener(std::unique_ptr<IClientListener> listener) { listener_ = std::move(listener); }

void ClientHost::disconnect() {
    if (closed_) return;
    if (transport_) transport_->disconnect(1);
    closed_ = true;
    screen_->cancelMap();  // nothing more comes
    screen_->releaseAll(LoadingScreen::Owner::Server);
    serverHolds_.clear();
    connected_ = false;
    phase_ = Phase::Closed;
}

void ClientHost::close(std::string code, std::string reason) {
    const bool wasConnected = connected_;
    connected_ = false;
    closed_ = true;
    screen_->cancelMap();  // nothing more comes
    screen_->releaseAll(LoadingScreen::Owner::Server);
    serverHolds_.clear();
    phase_ = Phase::Closed;
    rejectCode_ = std::move(code);
    closeReason_ = std::move(reason);
    if (listener_ && (wasConnected || !rejectCode_.empty())) listener_->onDisconnected(closeReason_);
}

bool ClientHost::takeCredential() {
    if (!credentials_) {
        provider_.clear();
        credential_.clear();
        return true;
    }
    switch (credentials_->poll(provider_, credential_)) {
        case ICredentialSource::State::Ready:
            if (credential_.size() > proto::kMaxCredentialBytes) {
                logError("the {} credential has {} bytes (at most {})", provider_, credential_.size(), proto::kMaxCredentialBytes);
                close(reject::kAuthFailed, "the credential is too big");
                return false;
            }
            return true;
        case ICredentialSource::State::None:
            provider_.clear();
            credential_.clear();
            return true;
        case ICredentialSource::State::Pending:
        case ICredentialSource::State::NeedsUser: return false;
    }
    return false;
}

void ClientHost::sendHello() {
    BitWriter w;
    proto::writeMsg(w, Msg::Hello);
    w.writeU32(proto::kVersion);
    w.writeBits(combinedSchemaHash(components_, rpcs_), 64);
    w.writeString(provider_);
    w.writeBlob(credential_);
    proto::writeMsg(w, Msg::End);
    transport_->send(1, Channel::Reliable, w.bytes());
    helloSent_ = true;
    phase_ = Phase::Authenticating;
    std::fill(credential_.begin(), credential_.end(), uint8_t{0});  // not kept around longer than needed
    credential_.clear();
}

// The Transform of what this client made and attached (a prefab with parts, put into the world by its game code): where it is drawn.
// The server writes those of its own entities. Without this the parts stay where the prefab was made for everyone who reads the
// component: the game's code, collisions, light that is worked out while the game runs.
static void placeOwnAttached(ClientHost& client, ComponentId attachment, ComponentId transform) {
    if (attachment == kInvalidComponent || transform == kInvalidComponent) return;
    World& world = client.world();
    for (const EntityId e : world.entitiesWith(attachment)) {
        if (e < kFirstLocalEntity) continue;
        Transform at;
        if (auto* own = static_cast<Transform*>(world.get(transform, e)); own && client.sampleTransform(e, at)) *own = at;
    }
}

void ClientHost::runOffline(float dt) {
    // The game's code without a server: a login screen in the start map's ClientOnly entities.
    updateLoading();
    world_.events().dispatch();
    systems_.each([&](HostSystem& system) { system.preUpdate(world_, dt); });
    if (listener_) {
        ME_PROFILE_SCOPE("Gameplay (client, offline)");
        listener_->onTick(dt);
    }
    systems_.each([&](HostSystem& system) { system.update(world_, dt); });
    if (world_.events().pending()) world_.events().dispatch();
    placeOwnAttached(*this, attachmentId_, transformId_);
}

void ClientHost::requestPause(bool pause) {
    proto::writeMsg(outReliable_, Msg::PauseRequest);
    outReliable_.writeU8(pause ? 1 : 0);
}

void ClientHost::sendRpc(RpcId id, std::span<const uint8_t> payload, bool reliable) {
    BitWriter& w = reliable ? outReliable_ : outUnreliable_;
    proto::writeMsg(w, Msg::RpcToServer);
    w.writeU32(id);
    w.writeBlob(payload);
}

InputState& ClientHost::input() {
    // The simulated mouse / keyboard went in once, in update(), before the UI took what it uses (E45): writing them
    // again here would undo that. The simulated actions are refreshed (a release takes effect at once).
    InputState& state = input_ ? *input_ : noInput_;
    writeSimulatedActions(state);
    return state;
}

void ClientHost::beginInputFrame() {
    if (!input_) noInput_.clear();  // game code may have written into it
    InputState& state = input_ ? *input_ : noInput_;
    writeSimulatedActions(state);
    writeSimulatedDevices(state);
}

void ClientHost::writeSimulatedActions(InputState& state) {
    state.simulatedCount = 0;
    if (screen_->covers()) return;  // the player sees no game: the actions wait (each is seen for a frame at least)
    for (SimulatedHold& hold : simulated_) {
        if (state.simulatedCount >= static_cast<uint32_t>(InputState::kSimulatedCount)) break;
        InputState::SimulatedAction& slot = state.simulated[state.simulatedCount++];
        std::memset(slot.name, 0, sizeof(slot.name));
        std::memcpy(slot.name, hold.action.data(), std::min(hold.action.size(), sizeof(slot.name) - 1));
        slot.x = hold.x;
        slot.y = hold.y;
        hold.seen = true;
    }
}

void ClientHost::writeSimulatedDevices(InputState& state) {
    // the simulated mouse / keyboard: its values replace the device's, once a frame (beginInputFrame)
    state.simulatedDevices = (simPointer_ ? kSimulatedPointer : 0u) | (simKeyboard_ ? kSimulatedKeyboard : 0u);
    if (simPointer_) {
        state.mouseX = simX_;
        state.mouseY = simY_;
        state.mouseDeltaX = simX_ - simLastX_;
        state.mouseDeltaY = simY_ - simLastY_;
        state.mouseButtons = simButtons_;
        state.mousePressed = simPressed_;
        state.mouseReleased = simReleased_;
        state.wheel = simWheel_;
        state.wheelX = simWheelX_;
    }
    if (simKeyboard_) {
        for (int k : simKeys_) state.keys[k] = 1;
        for (int k : simKeysPressed_) state.pressed[k] = 1;
        for (int k : simKeysReleased_) state.released[k] = 1, state.keys[k] = 0;
        state.textLength = 0;
        state.text[0] = 0;
        state.addText(simText_.c_str());
    }
}

void ClientHost::queueSimulated(SimulatedStep step) {
    if (step.kind == SimulatedStep::Kind::Text && step.text.size() > 60) {  // InputState::text holds 63 bytes a frame
        size_t at = 0;
        while (at < step.text.size()) {
            size_t n = std::min<size_t>(60, step.text.size() - at);
            while (at + n < step.text.size() && n > 0 && (static_cast<unsigned char>(step.text[at + n]) & 0xC0) == 0x80) --n;  // whole UTF-8
            SimulatedStep part = step;
            part.text = step.text.substr(at, n);
            simSteps_.push_back(std::move(part));
            at += n;
        }
        return;
    }
    simSteps_.push_back(std::move(step));
}

void ClientHost::advanceSimulatedDevices() {
    // last frame's edges are over
    simPressed_ = simReleased_ = 0;
    simWheel_ = simWheelX_ = 0;
    simKeysPressed_.clear();
    simKeysReleased_.clear();
    simText_.clear();
    simLastX_ = simX_;
    simLastY_ = simY_;
    if (simSteps_.empty()) return;
    SimulatedStep step = std::move(simSteps_.front());
    simSteps_.pop_front();
    using Kind = SimulatedStep::Kind;
    switch (step.kind) {
        case Kind::Move:
            simPointer_ = true;
            simX_ = step.x;
            simY_ = step.y;
            break;
        case Kind::Button: {
            simPointer_ = true;
            const uint32_t bit = 1u << std::clamp(step.code, 0, 31);
            if (step.down && !(simButtons_ & bit)) simButtons_ |= bit, simPressed_ |= bit;
            else if (!step.down && (simButtons_ & bit)) simButtons_ &= ~bit, simReleased_ |= bit;
            break;
        }
        case Kind::Wheel:
            simPointer_ = true;
            simWheelX_ = step.x;
            simWheel_ = step.y;
            break;
        case Kind::Key: {
            simKeyboard_ = true;
            const int k = std::clamp(step.code, 0, InputState::kKeyCount - 1);
            const bool held = std::find(simKeys_.begin(), simKeys_.end(), k) != simKeys_.end();
            if (step.down && !held) simKeys_.push_back(k), simKeysPressed_.push_back(k);
            else if (!step.down && held) std::erase(simKeys_, k), simKeysReleased_.push_back(k);
            break;
        }
        case Kind::Text:
            simKeyboard_ = true;
            simText_ = step.text;
            break;
        case Kind::Wait:
            if (step.code == -1) simPointer_ = simKeyboard_ = false;  // the frame after Release: the player's devices again
            break;
        case Kind::Release: {
            simReleased_ = simButtons_;  // whatever was held goes up with a proper edge
            simButtons_ = 0;
            simKeysReleased_ = simKeys_;
            simKeys_.clear();
            SimulatedStep end;
            end.code = -1;
            simSteps_.push_front(end);
            break;
        }
    }
}

void ClientHost::simulateAction(const std::string& action, float x, float y, double seconds) {
    if (action.empty()) return;
    auto it = std::find_if(simulated_.begin(), simulated_.end(), [&](const SimulatedHold& h) { return h.action == action; });
    if (it == simulated_.end()) {
        if (simulated_.size() >= static_cast<size_t>(InputState::kSimulatedCount)) simulated_.erase(simulated_.begin());
        simulated_.push_back({action});
        it = simulated_.end() - 1;
    }
    it->x = std::isfinite(x) ? x : 0.0f;
    it->y = std::isfinite(y) ? y : 0.0f;
    it->until = seconds > 0.0 ? time_ + seconds : 0.0;
    it->seen = false;
}

void ClientHost::releaseSimulated(const std::string& action) {
    std::erase_if(simulated_, [&](const SimulatedHold& h) { return action.empty() || h.action == action; });
}

void ClientHost::update(float dt) {
    time_ += dt;
    frameDt_ = dt;
    advanceSimulatedDevices();  // the simulated mouse / keyboard: this frame's step
    struct Report {  // on every path out
        ClientHost& host;
        ~Report() { host.reportPerformance(); }
    } report{*this};
    // timed holds end once game code has seen them (a short press is never lost on a slow frame)
    std::erase_if(simulated_, [&](const SimulatedHold& h) { return h.until > 0.0 && h.seen && time_ >= h.until; });
    beginInputFrame();  // the simulated devices, before the UI (a system's preUpdate) masks what it takes
    if (ownScreen_) ownScreen_->update(dt);  // (the session updates the ones it keeps)
    // Behind a loading screen the player's input does nothing: a view without focus reads every device as released. Game
    // code may still ask for a key ("press any key"). The device is as it was when this frame's game code is done.
    struct CoveredInput {
        InputState& state;
        const bool covered;
        const decltype(InputState::focused) focused;
        const decltype(InputState::simulatedDevices) simulated;
        ~CoveredInput() {
            if (covered) state.focused = focused, state.simulatedDevices = simulated;
        }
    } coveredInput{input_ ? *input_ : noInput_, screen_->covers(), (input_ ? *input_ : noInput_).focused,
                   (input_ ? *input_ : noInput_).simulatedDevices};
    if (coveredInput.covered) {
        screen_->setAnyKey((coveredInput.focused || coveredInput.simulated) && coveredInput.state.anyPressed());
        coveredInput.state.focused = 0;
        coveredInput.state.simulatedDevices = 0;
    }
    // Local events: whatever is still queued is delivered and the frame ends, on every path out.
    struct EventFrame {
        EventBus& events;
        ~EventFrame() {
            static const perf::MetricId clientEvents = perf::metric("Scripts: client events", perf::Unit::Count, perf::Kind::PerFrame, "Scripts");
            perf::add(clientEvents, events.emittedThisFrame());
            events.endFrame();
        }
    } eventFrame{world_.events()};
    if (closed_) return;

    if (phase_ == Phase::Offline) {
        if (!takeCredential()) {
            if (!closed_) runOffline(dt);
            return;
        }
        std::string error;
        transport_ = connect_ ? connect_(&error) : nullptr;
        if (!transport_) {
            close("", error.empty() ? "cannot connect" : error);
            return;
        }
        phase_ = Phase::Connecting;
        credentialReady_ = true;  // Hello goes out as soon as the transport is up
    }

    receiveMessages();
    if (!awaited_.map.empty() && !closed_) tryEnterMap();
    updateLoading();

    // Early data for entities whose spawn never arrived (e.g. despawned in between).
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (time_ - it->second.receivedAt > settings_.pendingTimeout) it = pending_.erase(it);
        else ++it;
    }

    world_.events().dispatch();  // what spawn / change / RPC handlers emitted
    if (!connected_) return;
    updateClock();

    // Render time follows an estimate of the server clock (advanced locally, pulled forward by
    // every tick we hear about), a fixed delay behind it, so there are (almost) always two
    // samples to interpolate between.
    // A paused server: the clock (and with it the interpolation) stands still.
    if (!serverStill()) serverTickEstimate_ += static_cast<double>(dt) * tickRate_;
    if (latestTick_ > serverTickEstimate_) serverTickEstimate_ = latestTick_;
    holdServerClock(dt);
    renderTick_ = serverTickEstimate_ - settings_.interpolationDelay * tickRate_;
    updateRates(dt);
    updateViews(dt);  // groups, elastic stops (nothing to do without them)

    if (streamer_) {  // the map's cells around the camera, before game code looks at the world
        lastCenter_ = streamingCenter();
        streamer_->update(world_, lastCenter_);
    }
    {  // The own character first, by this frame's time and what the player last wanted: the game code that puts the camera
       // on it then sees it where this frame shows it. Moved after the game code, the camera stood where the frame before
       // had been, and its steps had the lengths of other frames than the pictures: a jerk at every uneven frame.
        ME_PROFILE_SCOPE("Prediction");
        predict(dt);
    }
    showPredicted();  // snapshots may have overwritten the own character with older server state
    systems_.each([&](HostSystem& system) { system.preUpdate(world_, dt); });  // e.g. the UI takes its clicks first
    if (listener_) {
        ME_PROFILE_SCOPE("Gameplay (client)");
        listener_->onTick(dt);
    }
    systems_.each([&](HostSystem& system) { system.update(world_, dt); });
    if (world_.events().pending()) {
        ME_PROFILE_SCOPE("Events");
        world_.events().dispatch();
    }
    if (!predictedEntities_.empty()) decayPredictionOffsets(dt);
    placeOwnAttached(*this, attachmentId_, transformId_);
    ME_PROFILE_SCOPE("Network: send");
    flush();
}

void ClientHost::receiveMessages() {
    ME_PROFILE_SCOPE("Network: receive");
    transport_->update();
    NetEvent ev;
    while (!closed_ && transport_->poll(ev)) {
        switch (ev.type) {
            case NetEvent::Type::Connected: {
                transportUp_ = true;
                phase_ = Phase::Authenticating;
                // A client made with a transport asks for its credential now; one made offline has it.
                if (credentialReady_ || takeCredential()) sendHello();
                break;
            }
            case NetEvent::Type::Disconnected:
                // the transport may say why (an encryption mismatch, a wrong server key)
                if (!closed_) close("", ev.data.empty() ? std::string("connection closed") : std::string(ev.data.begin(), ev.data.end()));
                break;
            case NetEvent::Type::Message: {
                static const perf::MetricId messages = perf::metric("Network: messages received", perf::Unit::Count, perf::Kind::PerFrame, "Network");
                static const perf::MetricId reliableIn = perf::metric("Network: reliable bytes received", perf::Unit::Bytes, perf::Kind::PerFrame, "Network");
                static const perf::MetricId unreliableIn = perf::metric("Network: unreliable bytes received", perf::Unit::Bytes, perf::Kind::PerFrame, "Network");
                perf::add(messages, 1);
                perf::add(ev.channel == Channel::Reliable ? reliableIn : unreliableIn, static_cast<double>(ev.data.size()));
                stats_.bytesReceived += ev.data.size();
                handleMessage(ev.channel, ev.data);
                break;
            }
        }
    }
    // A client made with a transport whose credential was not ready when the connection came up.
    if (!closed_ && transportUp_ && !helloSent_ && takeCredential()) sendHello();
}

void ClientHost::receive() {
    if (closed_ || !transport_ || phase_ == Phase::Offline) return;
    receiveMessages();
    if (!connected_) return;
    // the newest tick is shown at once (no dt passed: the clock does not move, it only catches up)
    if (latestTick_ > serverTickEstimate_) serverTickEstimate_ = latestTick_;
    noteServerTick();
    renderTick_ = serverTickEstimate_ - settings_.interpolationDelay * tickRate_;
    showPredicted();  // the snapshots wrote the server's older state over the own character
}

void ClientHost::noteServerTick() {
    if (latestTick_ == clockPace_.seen) return;
    clockPace_.seen = latestTick_;
    clockPace_.lead = std::min(clockPace_.lead, serverTickEstimate_ - latestTick_);
    ++clockPace_.ticks;
}

// The estimate of the server's clock runs by this client's time, and a newer tick only ever pulls it forward. A server
// that lost time (a local server drops the ticks of a long hitch, a dedicated one was busy, the way to it got longer)
// left it ahead for good: the interpolation then asked for states that were not there yet and showed the newest one
// again and again, so everything the server moves went on in steps of a tick beside the predicted character. What a
// second shows decides: every tick came late, and there was nothing to interpolate towards. Less of both is a late
// packet, or a tick and a frame that meet at another moment each time.
void ClientHost::holdServerClock(float dt) {
    constexpr double kWindow = 1.0;       // seconds
    constexpr int kFewest = 5;            // ticks that say something about the way they come
    constexpr double kTolerance = 0.05;   // ticks
    ClockPace& pace = clockPace_;
    if (serverStill()) {
        pace = {};
        pace.seen = latestTick_;
        return;
    }
    noteServerTick();
    const double delay = settings_.interpolationDelay * tickRate_;
    pace.beyond = std::max(pace.beyond, serverTickEstimate_ - delay - latestTick_);
    pace.time += dt;
    if (pace.time >= kWindow && pace.ticks >= kFewest) {
        const double ahead = std::min(pace.lead, pace.beyond);
        pace.excess = ahead > kTolerance ? ahead : 0.0;
        pace.time = 0.0;
        pace.ticks = 0;
        pace.lead = ClockPace{}.lead;
        pace.beyond = ClockPace{}.beyond;
    }
    if (serverTickEstimate_ <= latestTick_) pace.excess = 0.0;  // the ticks come sooner again
    if (pace.excess <= 0.0) return;
    // At half the speed of time at most: what is shown never goes backwards.
    const double step = std::min(pace.excess, static_cast<double>(dt) * tickRate_ * 0.5);
    serverTickEstimate_ -= step;
    pace.excess -= step;
    pace.lead -= step;  // what this second has shown so far, by the clock as it is now
    pace.beyond -= step;
}

void ClientHost::flush() {
    if (realtime_ && connected_) writeRealtime();
    if (ackDirty_) {
        proto::writeMsg(outUnreliable_, Msg::Ack);
        outUnreliable_.writeU32(ackNewest_);
        outUnreliable_.writeU32(ackBits_);
        ackDirty_ = false;
    }
    if (!outUnreliable_.empty()) {
        // The map epoch first: the server drops what was meant for a map this client already left.
        BitWriter packet;
        proto::writeMsg(packet, Msg::Epoch);
        packet.writeVarUInt(epoch_);
        packet.append(outUnreliable_);
        proto::writeMsg(packet, Msg::End);
        transport_->send(1, Channel::Unreliable, packet.bytes());
        outUnreliable_.clear();
    }
    if (!outReliable_.empty()) {
        proto::writeMsg(outReliable_, Msg::End);
        transport_->send(1, Channel::Reliable, outReliable_.bytes());
        outReliable_.clear();
    }
    transport_->flush();
}

// ---------------------------------------------------------------- incoming

void ClientHost::handleMessage(Channel channel, std::span<const uint8_t> data) {
    BitReader r(data);
    // Unreliable messages start with the map epoch: what is left of an instance this client left is dropped.
    // So is what still comes from it while the files of the next map are awaited.
    if (channel == Channel::Unreliable &&
        (!awaited_.map.empty() || static_cast<Msg>(r.readU8()) != Msg::Epoch || static_cast<uint32_t>(r.readVarUInt()) != epoch_ || !r.ok()))
        return;
    while (r.ok()) {
        auto type = static_cast<Msg>(r.readU8());
        if (!r.ok() || type == Msg::End) return;
        switch (type) {
            case Msg::Welcome: {
                const ClientId id = static_cast<ClientId>(r.readVarUInt());
                const uint32_t rate = static_cast<uint32_t>(r.readVarUInt());
                PlayerAccount account;
                account.accountId = r.readString(512);
                account.displayName = r.readString(512);
                account.provider = r.readString(64);
                const std::span<const uint8_t> ticket = r.readBlob(proto::kMaxCredentialBytes);
                if (!r.ok()) break;
                id_ = id;
                tickRate_ = std::max<uint32_t>(1, rate);
                account_ = std::move(account);
                connected_ = true;
                phase_ = Phase::Connected;
                if (credentials_) credentials_->welcomed(account_, ticket);
                if (listener_) listener_->onConnected(id_);
                break;
            }
            case Msg::ChangeMap: changeMap(r); break;
            case Msg::SimulationState: {
                const uint8_t state = r.readU8();
                const float scale = r.readFloat();
                const Tick tick = r.readU32();
                if (!r.ok()) break;
                if ((state != 0) != serverStill()) clock_.clearSamples();  // the offset changes on purpose
                serverPaused_ = (state & proto::kSimulationPaused) != 0;
                serverHeld_ = (state & proto::kSimulationHeld) != 0;
                serverTimeScale_ = scale;
                // the clock goes on from where the server stopped (it did not tick meanwhile)
                if (tick > latestTick_) latestTick_ = tick;
                serverTickEstimate_ = std::max(serverTickEstimate_, static_cast<double>(tick));
                break;
            }
            case Msg::Loading: readLoading(r); break;
            case Msg::ServerStats: {  // the server chose to send its statistics (IInstanceHost::sendServerStats)
                const float tickMs = r.readFloat(), rate = r.readFloat(), target = r.readFloat();
                const uint32_t entities = r.readU32(), players = r.readU32();
                const float bytesPerClient = r.readFloat();
                if (!r.ok() || g_perfClient.load(std::memory_order_relaxed) != this) break;
                perf::set(perf::Stat::ServerTickTime, tickMs);
                perf::set(perf::Stat::ServerTickRate, rate);
                perf::set(perf::Stat::ServerTargetRate, target);
                perf::set(perf::Stat::ServerEntities, entities);
                perf::set(perf::Stat::ServerPlayers, players);
                perf::set(perf::Stat::ServerBytesPerClient, bytesPerClient);
                break;
            }
            case Msg::Reject: {
                std::string code = r.readString(64);
                std::string reason = r.readString();
                std::string details = r.readString(64 * 1024);
                if (!r.ok() && code.empty()) code = reject::kVersion;  // a server of another protocol version
                // A player already in the game was removed (kicked, banned): a warning. Refused at the door: an error.
                if (code == reject::kKicked || phase_ == Phase::Connected) logWarn("removed by the server: {} ({})", reason, code);
                else logError("the server refused the connection: {} ({})", reason, code);
                if (credentials_) credentials_->rejected(code, reason, details);
                close(std::move(code), std::move(reason));
                return;
            }
            case Msg::Spawn: readSpawn(r); break;
            case Msg::Despawn: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                if (!r.ok()) break;
                if (world_.alive(e)) {
                    if (listener_) listener_->onEntityDespawned(e);
                    world_.destroy(e);
                }
                forgetEntity(e);
                break;
            }
            case Msg::AddComponent: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                Tick tick = r.readU32();
                ComponentId id;
                uint64_t mask;
                if (!readComponentInto(r, e, tick, &id, &mask) || !world_.alive(e)) break;
                // a crowd member that came closer: its exact place, on the way from its last rounded one
                if (id == transformId_) {
                    const auto rate = rates_.find(e);
                    recordTransform(e, tick, rate != rates_.end() ? 2 * rate->second.interval : 1);
                }
                if (listener_) listener_->onComponentChanged(e, id, mask);
                break;
            }
            case Msg::RemoveComponent: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                ComponentId id = static_cast<ComponentId>(r.readVarUInt());
                if (!r.ok()) break;
                if (world_.has(id, e)) {
                    world_.remove(id, e);
                    baseline_.erase(key(e, id));
                    if (listener_) listener_->onComponentRemoved(e, id);
                }
                break;
            }
            case Msg::ReliableUpdate: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                ComponentId id = static_cast<ComponentId>(r.readVarUInt());
                if (!r.ok() || id >= components_.count()) {
                    r.fail();
                    break;
                }
                const ComponentDesc& desc = components_.get(id);
                uint64_t mask = proto::readMask(r, desc);
                auto* dst = static_cast<uint8_t*>(world_.get(id, e));
                if (!dst) {
                    scratch_.assign(desc.size, 0);
                    dst = scratch_.data();
                }
                if (proto::readFields(r, desc, dst, mask) && dst != scratch_.data()) {
                    // reliable Transform fields join the interpolation history at the newest known tick
                    if (id == transformId_ && latestTick_) recordTransform(e, latestTick_);
                    if (listener_) listener_->onComponentChanged(e, id, mask);
                }
                break;
            }
            case Msg::Snapshot: applySnapshot(r, false); break;
            case Msg::CrowdSnapshot: applySnapshot(r, true); break;
            case Msg::CharacterAck: readCharacterAck(r); break;
            case Msg::TimeResponse: {
                const int64_t t0 = r.readVarInt();
                const NetTime serverTime = r.readVarInt();
                if (!r.ok()) break;
                // read once a frame: the answer came at some moment of the last frame, on average half a frame ago
                clock_.addSample(t0, serverTime, localMicros() - static_cast<int64_t>(frameDt_ * 0.5e6));
                break;
            }
            case Msg::PredictionAck: readPredictionAck(r); break;
            case Msg::Groups: readGroups(r); break;
            case Msg::Extension: {
                const uint32_t extension = r.readU32();
                const std::span<const uint8_t> payload = r.readBlob(SIZE_MAX);
                if (!r.ok()) break;
                if (auto it = extensionHandlers_.find(extension); it != extensionHandlers_.end()) {
                    BitReader inner(payload);
                    it->second(inner);
                }
                break;
            }
            case Msg::InputAck: {
                const uint32_t next = static_cast<uint32_t>(r.readVarUInt());
                if (!r.ok()) break;
                inputStream_.acknowledge(next);
                break;
            }
            case Msg::RpcToClient: {
                RpcId id = r.readU32();
                auto payload = r.readBlob(SIZE_MAX);
                if (!r.ok()) break;
                const RpcDesc* desc = rpcs_.find(id);
                if (!desc || desc->direction != RpcDirection::ToClient) {
                    logWarn("server sent unknown rpc {:#x}", id);
                    break;
                }
                if (listener_) listener_->onRpc(id, payload);
                break;
            }
            default:
                logWarn("unexpected message type {} from server", static_cast<int>(type));
                return;
        }
    }
    if (!r.ok()) logWarn("malformed message from server");
}

bool ClientHost::readComponentInto(BitReader& r, EntityId e, Tick baseline, ComponentId* outId, uint64_t* outMask) {
    ComponentId id = static_cast<ComponentId>(r.readVarUInt());
    if (!r.ok() || id >= components_.count()) {
        r.fail();
        return false;
    }
    const ComponentDesc& desc = components_.get(id);
    uint64_t mask = proto::readMask(r, desc);
    uint8_t* data = world_.alive(e) ? static_cast<uint8_t*>(world_.add(id, e)) : nullptr;
    if (!data) {
        scratch_.assign(desc.size, 0);
        data = scratch_.data();
    }
    if (!proto::readFields(r, desc, data, mask)) return false;
    if (data != scratch_.data()) {
        baseline_[key(e, id)] = baseline;
        applyPending(e, id, baseline);
    }
    *outId = id;
    *outMask = mask;
    return true;
}

bool ClientHost::readSpawn(BitReader& r) {
    EntityId e = static_cast<EntityId>(r.readVarUInt());
    Tick tick = r.readU32();
    bool isOwner = r.readBool();
    uint64_t count = r.readVarUInt();
    if (!r.ok() || e == kInvalidEntity || count > components_.count()) {
        r.fail();
        return false;
    }
    if (world_.alive(e)) {  // should not happen, but never trust stale state
        world_.destroy(e);
        forgetEntity(e);
    }
    world_.createWithId(e);
    world_.setOwner(e, isOwner ? id_ : kNoClient);
    for (uint64_t i = 0; i < count; ++i) {
        ComponentId id;
        uint64_t mask;
        if (!readComponentInto(r, e, tick, &id, &mask)) return false;
    }
    latestTick_ = std::max(latestTick_, tick);
    recordTransform(e, tick);
    if (listener_) listener_->onEntitySpawned(e);
    return true;
}

// ---------------------------------------------------------------- maps

void ClientHost::preloadMap(const std::string& map, std::shared_ptr<const PreparedMap> prepared) {
    if (!mapScenes_ || map == loadedMap_) return;
    if (mapGate_ && !mapGate_(map)) return;
    if (!prepared) prepared = mapScenes_->get(map, MapPart::Client);
    if (streamer_) {  // the old map's cells go with it
        streamer_->unloadAll(world_);
        streamer_.reset();
    }
    for (EntityId e : mapEntities_) world_.destroy(e);
    mapEntities_ = prepared->place(world_, false);
    loadedMap_ = map;
    for (const std::string& w : prepared->warnings) logWarn("{}: {}", map, w);
    if (mapPlaced_) mapPlaced_(*this, map);
}

void ClientHost::setCellStreamer(std::unique_ptr<CellStreamer> streamer) {
    if (streamer_) streamer_->unloadAll(world_);
    streamer_ = std::move(streamer);
}

Vec3 ClientHost::streamingCenter() const {
    // the camera with the highest priority (package me.rendering's Camera, found by name), not one that draws into a
    // render texture (a security camera far away)
    if (const ComponentDesc* camera = components_.find("MultiEngine.Camera")) {
        uint32_t priorityOffset = UINT32_MAX, textureOffset = UINT32_MAX;
        for (const FieldDesc& f : camera->fields) {
            if (f.name == "priority" && f.size == sizeof(int32_t)) priorityOffset = f.offset;
            if (f.name == "targetTexture" && f.size == sizeof(uint64_t)) textureOffset = f.offset;
        }
        EntityId best = kInvalidEntity;
        int32_t bestPriority = INT32_MIN;
        for (EntityId e : world_.entitiesWith(camera->id)) {
            const auto* data = static_cast<const uint8_t*>(world_.get(camera->id, e));
            if (textureOffset != UINT32_MAX) {
                uint64_t texture = 0;
                std::memcpy(&texture, data + textureOffset, sizeof(texture));
                if (texture != 0) continue;
            }
            int32_t priority = 0;
            if (priorityOffset != UINT32_MAX) std::memcpy(&priority, data + priorityOffset, sizeof(priority));
            if (world_.has(transformId_, e) && (best == kInvalidEntity || priority > bestPriority)) {
                best = e;
                bestPriority = priority;
            }
        }
        Transform t;
        if (best != kInvalidEntity && sampleTransform(best, t)) return t.position;
    }
    if (hasPredictedPose_) return predictedPose_.position;
    return lastCenter_;
}

void ClientHost::changeMap(BitReader& r) {
    const uint32_t epoch = static_cast<uint32_t>(r.readVarUInt());
    std::string map = r.readString();
    r.readBits(64);  // the map's asset id (maps are found by name)
    const uint32_t instance = static_cast<uint32_t>(r.readVarUInt());
    const Tick tick = r.readU32();
    if (!r.ok() || epoch <= epoch_ || (!awaited_.map.empty() && epoch <= awaited_.epoch)) return;
    // Everything from the old instance goes (its ids mean nothing in the new one). Game code still sees the
    // old map (and epoch) meanwhile: C# keeps the map by epoch ([OnMaps]), so both change together below.
    std::vector<EntityId> replicated;
    world_.forEachEntity([&](EntityId e) {
        if (e < kFirstLocalEntity) replicated.push_back(e);
    });
    for (EntityId e : replicated) {
        if (listener_) listener_->onEntityDespawned(e);
        world_.destroy(e);
    }
    pending_.clear();
    baseline_.clear();
    deltas_.clear();
    rates_.clear();
    history_.clear();
    ackNewest_ = 0;
    ackBits_ = 0;
    ackDirty_ = false;
    outUnreliable_.clear();  // acks and commands of the old instance
    resetPrediction();
    resetRealtime();
    latestTick_ = tick;
    serverTickEstimate_ = tick;
    clockPace_ = {};
    clockPace_.seen = tick;
    renderTick_ = tick - settings_.interpolationDelay * tickRate_;
    // the old instance's screens end with it, and the new map's covers the picture before the map is loaded
    for (const auto& [number, hold] : serverHolds_) screen_->release(hold.hold);
    serverHolds_.clear();
    reportedLoading_ = -1;
    readySent_ = false;
    if (!map.empty()) {
        screen_->beginMap(map);
        if (const MapDefinition* def = maps_ ? maps_->find(map) : nullptr) screen_->setMapDocument(def->loadingScreen);
    }
    if (map != awaited_.map) prepared_.reset();
    awaited_ = {std::move(map), epoch, instance};
    if (awaited_.map.empty()) enterMap();
    else tryEnterMap();  // else update() asks again
}

// Once the files of the awaited map are there and read, and the player sees the loading screen (the change shows).
void ClientHost::tryEnterMap() {
    const bool there = awaited_.map == loadedMap_ || !mapGate_ || mapGate_(awaited_.map);
    screen_->stage(LoadingStage::Files, there || !mapFiles() ? 1.0f : std::min(mapFiles()->prepare(awaited_.map), 0.99f));
    if (!there) return;
    if (screen_->presented()) {  // somebody looks at it: read while the picture moves on
        if (!kThreads && !screen_->covered()) return;  // (reading stops the picture)
        if (mapScenes_ && !prepared_ && awaited_.map != loadedMap_ && !(prepared_ = mapScenes_->request(awaited_.map, MapPart::Client))) return;
        if (!screen_->covered()) return;
    }
    enterMap();
}

void ClientHost::enterMap() {
    // The new map's own entities (the same map in another instance: they stay).
    const Awaited to = std::exchange(awaited_, {});
    outUnreliable_.clear();
    epoch_ = to.epoch;
    map_ = to.map;
    instance_ = to.instance;
    preloadMap(map_, std::exchange(prepared_, nullptr));
    screen_->stage(LoadingStage::Files, 1.0f);
    screen_->stage(LoadingStage::Scenes, 1.0f);
    mapReady_ = false;
    mapChangedAt_ = time_;
    if (listener_) listener_->onMapChanged(map_, instance_);
    if (mapChangedEvent_ >= 0) {
        MapChanged event;
        std::strncpy(event.map, map_.c_str(), sizeof(event.map) - 1);
        event.instance = instance_;
        world_.events().emit(static_cast<uint32_t>(mapChangedEvent_), &event, "Maps");
    }
    // After whatever was queued for the old map (the server drops that), sent with the next flush.
    proto::writeMsg(outReliable_, Msg::Ready);
    outReliable_.writeVarUInt(epoch_);
}

// ---------------------------------------------------------------- the loading screen

void ClientHost::setLoadingScreen(LoadingScreen* screen) {
    if (!screen || screen == screen_) return;
    screen_ = screen;
    ownScreen_.reset();
}

bool waitsBehindLoadingScreen(const ClientHost& client) {
    const LoadingScreen& screen = *client.screen_;
    return client.connected_ && !client.map_.empty() && client.awaited_.map.empty() && client.mapReady_ && screen.presented() &&
           screen.changingMap() && screen.covers() && !screen.heldBy(LoadingScreen::Owner::Game) && !screen.heldBy(LoadingScreen::Owner::Server);
}

void ClientHost::readLoading(BitReader& r) {
    const auto op = static_cast<proto::LoadingOp>(r.readU8());
    if (op == proto::LoadingOp::FirstView) {
        if (r.ok()) mapReady_ = true;
        return;
    }
    const uint64_t number = r.readVarUInt();
    const std::string text = op == proto::LoadingOp::Show || op == proto::LoadingOp::Text ? r.readString(proto::kMaxLoadingText) : std::string();
    const float progress = op == proto::LoadingOp::Progress ? r.readFloat() : 0.0f;
    const Tick tick = op == proto::LoadingOp::Release ? r.readU32() : 0;
    if (!r.ok()) return;
    if (op == proto::LoadingOp::Show) {
        ServerHold& hold = serverHolds_[number];
        if (hold.hold) screen_->release(hold.hold);
        hold = ServerHold{};
        hold.hold = screen_->hold(LoadingScreen::Owner::Server, text);
        return;
    }
    const auto it = serverHolds_.find(number);
    if (it == serverHolds_.end()) return;
    switch (op) {
        case proto::LoadingOp::Progress: screen_->setProgress(it->second.hold, progress); break;
        case proto::LoadingOp::Text: screen_->setText(it->second.hold, text); break;
        case proto::LoadingOp::Release:
            it->second.released = true;
            it->second.until = tick;
            it->second.releasedAt = time_;
            break;
        default: r.fail(); break;
    }
}

// Every frame after the messages: what the server is told, which of its holds end, the events of the game's code.
void ClientHost::updateLoading() {
    constexpr double kReleaseLimit = 5.0;  // s: the state the server spoke of never came
    for (auto it = serverHolds_.begin(); it != serverHolds_.end();) {
        ServerHold& hold = it->second;
        if (!hold.answered && screen_->covered()) {
            hold.answered = true;
            proto::writeMsg(outReliable_, Msg::LoadingState);
            outReliable_.writeU8(static_cast<uint8_t>(proto::LoadingAnswer::Covered));
            outReliable_.writeVarUInt(it->first);
        }
        // The state of that tick is here, and it is what the interpolation shows: nobody sees the jump to the new place.
        const bool there = hold.until == 0 || (ackNewest_ >= hold.until && (serverStill() || renderTick_ >= static_cast<double>(hold.until)));
        if (hold.released && (there || time_ - hold.releasedAt > kReleaseLimit)) {
            screen_->release(hold.hold);
            it = serverHolds_.erase(it);
        } else {
            ++it;
        }
    }
    if (awaited_.map.empty() && !map_.empty() && mapReady()) screen_->stage(LoadingStage::View, 1.0f);
    if (!screen_->presented()) {  // nobody loads models for this client
        screen_->stage(LoadingStage::Models, 1.0f);
        screen_->stage(LoadingStage::Shaders, 1.0f);
    }
    if (connected_ && epoch_ > 0 && awaited_.map.empty()) {
        const int8_t loading = screen_->covers() ? 1 : 0;
        if (!readySent_) readySent_ = true;  // (this frame's message ends with Ready for the server)
        else if (loading != reportedLoading_) {
            reportedLoading_ = loading;
            proto::writeMsg(outReliable_, Msg::LoadingState);
            outReliable_.writeU8(static_cast<uint8_t>(loading ? proto::LoadingAnswer::Loading : proto::LoadingAnswer::Playing));
        }
    }
    if (const bool up = screen_->covers(); up != screenWasUp_) {
        screenWasUp_ = up;
        LoadingScreenChanged event;
        std::strncpy(event.map, screen_->map().c_str(), sizeof(event.map) - 1);
        if (const int32_t type = up ? screenShownEvent_ : screenHiddenEvent_; type >= 0)
            world_.events().emit(static_cast<uint32_t>(type), &event, "Loading screen");
    }
}

void ClientHost::applyPending(EntityId e, ComponentId c, Tick baseline) {
    auto it = pending_.find(key(e, c));
    if (it == pending_.end()) return;
    if (it->second.tick > baseline) {
        const ComponentDesc& desc = components_.get(c);
        proto::copyFields(desc, static_cast<uint8_t*>(world_.get(c, e)), it->second.bytes.data(), it->second.mask);
        baseline_[key(e, c)] = it->second.tick;
    }
    pending_.erase(it);
}

bool ClientHost::applySnapshot(BitReader& r, bool withCrowd) {
    Tick tick = r.readU32();
    if (!r.ok()) return false;
    // Snapshots can arrive out of order. An older one carries nothing the newer one did not
    // (the server always sends every field the client has not confirmed), so it is skipped.
    const bool apply = tick > ackNewest_;
    if (apply && clock_.synced()) {  // how old the newest state is when it comes (the Engaged delay of groups)
        const double age = static_cast<double>(netNow_ - tickToTime(tick, tickRate_));
        if (!stateAgeKnown_) stateAge_ = age, stateAgeKnown_ = true;
        stateAgeDev_ += (std::abs(age - stateAge_) - stateAgeDev_) * 0.05;
        stateAge_ += (age - stateAge_) * 0.05;
    }

    struct Changed {
        EntityId e;
        ComponentId c;
        uint64_t mask;
    };
    std::vector<Changed> changed;
    std::vector<std::pair<EntityId, uint32_t>> moved;  // entity, its send interval
    bool unconfirmed = false;  // a difference to a value this client does not have (it then does not acknowledge)

    while (r.ok()) {
        EntityId e = static_cast<EntityId>(r.readVarUInt());
        if (!r.ok() || e == kInvalidEntity) break;
        const uint32_t interval = proto::readSendInterval(r);
        if (apply) {
            if (interval > 1) rates_[e].interval = interval;
            else if (auto rate = rates_.find(e); rate != rates_.end()) rate->second.interval = 1;
        }
        uint64_t count = r.readVarUInt();
        if (count > components_.count()) {
            r.fail();
            break;
        }
        for (uint64_t i = 0; i < count && r.ok(); ++i) {
            ComponentId id = static_cast<ComponentId>(r.readVarUInt());
            if (!r.ok() || id >= components_.count()) {
                r.fail();
                break;
            }
            const ComponentDesc& desc = components_.get(id);
            uint64_t mask = proto::readMask(r, desc);

            auto* live = static_cast<uint8_t*>(world_.get(id, e));
            auto base = baseline_.find(key(e, id));
            // numeric fields may be differences to what an earlier snapshot brought (proto::DeltaHistory); an applied
            // snapshot is acknowledged, so its values are recorded whether they reach the component or not
            proto::DeltaHistory* history = proto::deltaLaneCount(desc) > 0 ? &deltas_[key(e, id)] : nullptr;
            uint64_t missing = 0;
            if (apply && live && base != baseline_.end() && tick > base->second) {
                if (!proto::readSnapshotFields(r, desc, live, mask, tick, history, true, &missing)) break;
                if (missing) unconfirmed = true;
                changed.push_back({e, id, mask & ~missing});
                if (id == transformId_) moved.emplace_back(e, interval);
                continue;
            }
            scratch_.assign(desc.size, 0);
            if (!proto::readSnapshotFields(r, desc, scratch_.data(), mask, tick, history, apply, &missing)) break;
            if (apply && missing) unconfirmed = true;
            mask &= ~missing;
            if (apply && !live && mask) {
                // The reliable Spawn/AddComponent has not arrived yet (channels are independent).
                // Keep the data; it is applied when the component appears.
                PendingComp& p = pending_[key(e, id)];
                if (p.bytes.empty()) p.bytes.assign(desc.size, 0);
                proto::copyFields(desc, p.bytes.data(), scratch_.data(), mask);
                p.mask |= mask;
                p.tick = tick;
                p.receivedAt = time_;
            }
        }
    }
    if (!r.ok() || (withCrowd && !applyCrowd(r, tick, apply))) return false;

    if (!apply) {
        ++stats_.snapshotsDiscarded;
        return true;
    }
    if (unconfirmed) {
        // Should not happen (the server only names values this client acknowledged), but if it does: what could be read
        // is applied, and the tick is not acknowledged, so the server keeps to older values (or sends them in full).
        ++stats_.snapshotsUnconfirmed;
    } else {
        // Acknowledge: newest applied tick + bitfield of the 32 ticks before it.
        if (ackNewest_ == 0 || tick - ackNewest_ > 32) {
            ackBits_ = 0;
        } else {
            uint32_t shift = tick - ackNewest_;
            ackBits_ = (shift < 32 ? (ackBits_ << shift) : 0) | (1u << (shift - 1));
        }
        ackNewest_ = tick;
        ackDirty_ = true;
    }
    latestTick_ = std::max(latestTick_, tick);
    ++stats_.snapshotsApplied;
    lastSnapshotAt_ = time_;
    // what the server can no longer name (kDeltaWindow): the values of entities that have not changed for a while
    if ((tick & 63) == 0)
        for (auto it = deltas_.begin(); it != deltas_.end();) {
            if (tick - it->second.newest >= proto::kDeltaWindow) it = deltas_.erase(it);
            else ++it;
        }

    for (auto [e, interval] : moved) recordTransform(e, tick, interval);
    if (listener_)
        for (const Changed& c : changed)
            if (world_.alive(c.e)) listener_->onComponentChanged(c.e, c.c, c.mask);
    return true;
}

bool ClientHost::applyCrowd(BitReader& r, Tick tick, bool apply) {
    const float precision = r.readFloat();
    const uint32_t interval = proto::readSendInterval(r);
    const uint64_t sheets = r.readVarUInt();
    if (!r.ok() || !(precision > 0.0f) || !std::isfinite(precision)) {
        r.fail();
        return false;
    }
    constexpr uint64_t kPosition = 1, kRotation = 2;  // Transform's fields (registerBuiltins)
    const std::function<void(const proto::CrowdEntry&)> place = [&](const proto::CrowdEntry& m) {
        if (!apply) return;
        const WorldPosition position = proto::crowdPosition(m.pose, precision);
        const Quat rotation = proto::crowdRotation(m.pose);
        auto* live = static_cast<Transform*>(world_.get(transformId_, m.entity));
        if (!live) {  // its reliable Spawn has not arrived yet: applied with it (as in applySnapshot)
            PendingComp& p = pending_[key(m.entity, transformId_)];
            if (p.bytes.empty()) p.bytes.assign(components_.get(transformId_).size, 0);
            Transform t;
            std::memcpy(&t, p.bytes.data(), sizeof(t));
            t.position = position;
            t.rotation = rotation;
            std::memcpy(p.bytes.data(), &t, sizeof(t));
            p.mask |= kPosition | kRotation;
            p.tick = tick;
            p.receivedAt = time_;
            return;
        }
        const auto base = baseline_.find(key(m.entity, transformId_));
        if (base == baseline_.end() || tick <= base->second) return;
        live->position = position;
        live->rotation = rotation;
        rates_[m.entity].interval = std::max<uint32_t>(1, interval);
        // twice the interval: one lost on the way is bridged too, instead of standing still and catching up
        recordTransform(m.entity, tick, 2 * interval);
        if (listener_) listener_->onComponentChanged(m.entity, transformId_, kPosition | kRotation);
    };
    for (uint64_t i = 0; i < sheets; ++i)
        if (!proto::readCrowdSheet(r, place)) return false;
    return true;
}

// ---------------------------------------------------------------- interpolation

void ClientHost::recordTransform(EntityId e, Tick tick, uint32_t interval) {
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
    if (!t) return;
    auto& h = history_[e];
    if (!h.empty()) {
        if (h.back().tick >= tick) {
            if (h.back().tick == tick) h.back().transform = *t;
            return;
        }
        // The server only sends changes. After a pause, hold the old position until the
        // tick right before the new one, otherwise the entity would slowly slide.
        // An entity sent every Nth tick moved all along: interpolated from its last sample if that was N ticks ago.
        if (h.back().tick + std::max<uint32_t>(interval, 1) < tick || (interval <= 1 && h.back().tick + 1 < tick))
            h.push_back({tick - 1, h.back().transform});
    }
    h.push_back({tick, *t});
    const double keepFrom = std::min(renderTick_, viewTick(e));  // a group may show it behind the interpolation time
    while (h.size() > 2 && h[1].tick <= keepFrom) h.pop_front();
    // (more than the interpolation needs: a clock that stands still must not collect samples forever)
    const size_t most = std::max<size_t>(64, static_cast<size_t>((settings_.interpolationDelay + 2.0) * tickRate_));
    while (h.size() > most) h.pop_front();
}

bool ClientHost::sampleTransform(EntityId e, Transform& out) const { return sampleTransform(e, out, 0); }

void ClientHost::applyDrivenTransform(EntityId e, Transform& out) const {
    if (drivenTransform_.empty()) return;
    auto it = drivenTransform_.find(e);  // parts a clip drives here: as the component holds them now
    const auto* t = it != drivenTransform_.end() ? static_cast<const Transform*>(world_.get(transformId_, e)) : nullptr;
    if (!t) return;
    if (it->second & 1) out.position = t->position;
    if (it->second & 2) out.rotation = t->rotation;
    if (it->second & 4) out.scale = t->scale;
}

void ClientHost::setTransformDriven(EntityId e, uint8_t parts) {
    if (parts) drivenTransform_[e] = parts;
    else drivenTransform_.erase(e);
}

uint8_t ClientHost::transformDriven(EntityId e) const {
    auto it = drivenTransform_.find(e);
    return it == drivenTransform_.end() ? 0 : it->second;
}

bool ClientHost::sampleTransformAt(EntityId e, NetTime time, Transform& out) const {
    if (owns(e)) return sampleTransform(e, out);  // its own entities are shown now: that is where they are
    auto it = history_.find(e);
    if (it == history_.end() || it->second.empty()) return sampleTransform(e, out);
    const auto& h = it->second;
    const double rt = static_cast<double>(time) * static_cast<double>(tickRate_) / 1e6;
    if (rt <= h.front().tick) {
        out = h.front().transform;
        return true;
    }
    for (size_t i = 0; i + 1 < h.size(); ++i)
        if (rt >= h[i].tick && rt < h[i + 1].tick) {
            const float f = static_cast<float>((rt - h[i].tick) / static_cast<double>(h[i + 1].tick - h[i].tick));
            out = h[i].transform;
            out.position = lerp(h[i].transform.position, h[i + 1].transform.position, f);
            out.rotation = slerp(h[i].transform.rotation, h[i + 1].transform.rotation, f);
            return true;
        }
    out = h.back().transform;
    return true;
}

void ClientHost::showEntityAt(EntityId e, const Transform& pose) {
    shownPoses_[e] = pose;
    showPose(e, pose);
}

void ClientHost::showPose(EntityId e, const Transform& pose) {
    auto* t = world_.alive(e) ? static_cast<Transform*>(world_.get(transformId_, e)) : nullptr;
    if (!t) return;
    t->position = pose.position;
    t->rotation = pose.rotation;
}

bool ClientHost::sampleTransform(EntityId e, Transform& out, int depth) const {
    if (!shownPoses_.empty()) {
        if (const auto it = shownPoses_.find(e); it != shownPoses_.end()) {
            out = it->second;
            return true;
        }
    }
    if (e == predicted_ && hasPredictedPose_) {  // own character: predicted, not interpolated
        out = predictedPose_;
        return true;
    }
    if (!predictedEntities_.empty()) {  // computed by predicted game code: the live state, plus a fading correction
        Vec3 offset;
        if (predictionOffset(e, offset)) {
            const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
            if (!t) return false;
            out = *t;
            out.position = out.position + offset;
            return true;
        }
    }
    if (const auto* a = attachmentId_ != kInvalidComponent ? static_cast<const Attachment*>(world_.get(attachmentId_, e)) : nullptr;
        a && a->parent != e && depth < kMaxAttachmentDepth && world_.alive(a->parent)) {
        Transform parent;
        const auto* own = static_cast<const Transform*>(world_.get(transformId_, e));
        if (own && sampleTransform(a->parent, parent, depth + 1)) {
            Vec3 bonePosition;
            Quat boneRotation;
            if (a->bone[0] && attachmentBoneLocator() && attachmentBoneLocator()(world_, a->parent, a->bone, bonePosition, boneRotation)) {
                Attachment bone;  // the bone, in the parent's space
                bone.localPosition = {bonePosition.x * parent.scale.x, bonePosition.y * parent.scale.y, bonePosition.z * parent.scale.z};
                bone.localRotation = boneRotation;
                parent = attachedTransform(parent, bone, parent);
            }
            out = attachedTransform(parent, *a, *own);
            return true;
        }
    }
    auto it = history_.find(e);
    if (it == history_.end() || it->second.empty()) {
        const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
        if (!t) return false;
        out = *t;
        return true;
    }
    const auto& h = it->second;
    const double rt = viewTick(e);
    if (rt <= h.front().tick) {
        out = h.front().transform;
        applyDrivenTransform(e, out);
        return true;
    }
    for (size_t i = 0; i + 1 < h.size(); ++i) {
        if (rt >= h[i].tick && rt < h[i + 1].tick) {
            float t = static_cast<float>((rt - h[i].tick) / static_cast<double>(h[i + 1].tick - h[i].tick));
            // Everything from the history, never from the live component: a rotation that came in
            // a newer message must not show up ahead of the position it belongs with.
            const Transform& a = h[i].transform;
            const Transform& b = h[i + 1].transform;
            out = a;
            out.position = lerp(a.position, b.position, t);
            out.rotation = slerp(a.rotation, b.rotation, t);
            out.scale = lerp(a.scale, b.scale, t);
            applyDrivenTransform(e, out);
            return true;
        }
    }
    out = h.back().transform;
    applyDrivenTransform(e, out);
    return true;
}

void ClientHost::forgetEntity(EntityId e) {
    history_.erase(e);
    rates_.erase(e);
    // deltas_ stay: a snapshot after a re-spawn may have come before the reliable Despawn / Spawn (they age out)
    drivenTransform_.erase(e);
    shownPoses_.erase(e);
    for (ComponentId c = 0; c < components_.count(); ++c) {
        baseline_.erase(key(e, c));
        pending_.erase(key(e, c));
    }
}



void ClientHost::updateRates(float dt) {
    // eases in a few tenths of a second: an entity coming closer is not seen jumping ahead
    const float k = std::min(1.0f, dt * 3.0f);
    for (auto it = rates_.begin(); it != rates_.end();) {
        EntityRate& rate = it->second;
        const float target = static_cast<float>(rate.interval - 1);
        // (falling back at half the speed of time at most: never backwards)
        rate.lag += std::min((target - rate.lag) * k, dt * static_cast<float>(tickRate_) * 0.5f);
        if (std::abs(target - rate.lag) < 0.01f) rate.lag = target;
        if (rate.interval <= 1 && rate.lag == 0.0f) it = rates_.erase(it);
        else ++it;
    }
}

// ---------------------------------------------------------------- network time and the input stream

void ClientHost::enableRealtime() {
    if (realtime_) return;
    realtime_ = true;
    nextTimeRequestAt_ = time_;
}

void ClientHost::updateClock() {
    if (clock_.synced() || clock_.samples() > 0) {
        // never backwards, also when the first sample replaces the estimate below
        netNow_ = std::max(netNow_, clock_.update(localMicros(), serverStill()));
        return;
    }
    // not synchronized yet: the newest tick heard about (late by the one-way latency)
    netNow_ = std::max(netNow_, tickToTime(static_cast<Tick>(std::max(0.0, serverTickEstimate_)), tickRate_));
}

bool ClientHost::recordInput(uint16_t channel, const void* data, uint8_t size) {
    enableRealtime();
    return inputStream_.record(netNow_, channel, data, size);
}

void ClientHost::writeRealtime() {
    // the clock: often while it settles, then a few times a second (the window keeps the best of 16)
    if (time_ >= nextTimeRequestAt_) {
        proto::writeMsg(outUnreliable_, Msg::TimeRequest);
        outUnreliable_.writeVarInt(localMicros());
        nextTimeRequestAt_ = time_ + (clock_.samples() < ClockSync::kWindow ? 0.05 : 0.25);
    }
    // the input stream: every frame (at most inputSendRate a second) once the clock is known, so the server's
    // watermark follows the client's time even when nothing is pressed; always in a frame that sent movement
    // commands, so they arrive with the inputs of their time (the server waits for those: commandsWaitForInputs)
    const bool withCommands = commandsSent_;
    commandsSent_ = false;
    if (!clock_.synced()) return;
    const double interval = settings_.inputSendRate > 0.0f ? 1.0 / settings_.inputSendRate : 0.0;
    if (!withCommands && lastStreamAt_ >= 0.0 && time_ - lastStreamAt_ < interval * 0.999) return;
    lastStreamAt_ = time_;
    proto::writeMsg(outUnreliable_, Msg::InputStream);
    inputStream_.write(outUnreliable_, netNow_);
}

void ClientHost::resetRealtime() {
    predictedEntities_.clear();
    clock_.reset();
    inputStream_.reset();
    netNow_ = 0;
    lastStreamAt_ = -1.0;
    nextTimeRequestAt_ = time_;
}

}  // namespace me
