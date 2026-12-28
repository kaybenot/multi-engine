#include "me/steam/SteamTransport.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "SteamFlat.h"
#include "me/core/Log.h"
#include "me/steam/SteamApi.h"

namespace me::steam {

namespace {

// A message on the wire: one byte, then the engine's message, or a piece of one that is longer than Steam takes.
constexpr uint8_t kReliableBit = 1;  // the engine's channel (a long unreliable message travels reliably)
constexpr uint8_t kMoreBit = 2;      // more pieces follow
constexpr size_t kPiece = flat::kMaxMessage - 1;
// What Steam keeps of unsent data for a connection (its default is 512 KB: less than a big map's first state).
constexpr int32_t kSendBuffer = 4 * 1024 * 1024;
// A connection this far behind is over: the other side has stopped reading.
constexpr size_t kMaxWaiting = 64 * 1024 * 1024;
constexpr size_t kMaxFromServer = 256 * 1024 * 1024;

bool loadSockets(flat::Sockets& s, std::string* error) {
    SteamApi& api = SteamApi::instance();
    if (!api.start(error)) return false;
    bool ok = true;
    const auto find = [&](auto& function, const char* name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(api.function(name));
        if (!function) {
            ok = false;
            if (error) *error = std::string(SteamApi::libraryName()) + " has no " + name;
        }
    };
    s.self = api.interfaceOf("SteamNetworkingSockets");
    s.friends = api.interfaceOf("SteamFriends");
    find(s.createListenSocket, "SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P");
    find(s.connect, "SteamAPI_ISteamNetworkingSockets_ConnectP2P");
    find(s.accept, "SteamAPI_ISteamNetworkingSockets_AcceptConnection");
    find(s.close, "SteamAPI_ISteamNetworkingSockets_CloseConnection");
    find(s.closeListenSocket, "SteamAPI_ISteamNetworkingSockets_CloseListenSocket");
    find(s.send, "SteamAPI_ISteamNetworkingSockets_SendMessageToConnection");
    find(s.flush, "SteamAPI_ISteamNetworkingSockets_FlushMessagesOnConnection");
    find(s.receive, "SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection");
    find(s.info, "SteamAPI_ISteamNetworkingSockets_GetConnectionInfo");
    find(s.status, "SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus");
    find(s.createPollGroup, "SteamAPI_ISteamNetworkingSockets_CreatePollGroup");
    find(s.destroyPollGroup, "SteamAPI_ISteamNetworkingSockets_DestroyPollGroup");
    find(s.setPollGroup, "SteamAPI_ISteamNetworkingSockets_SetConnectionPollGroup");
    find(s.receiveOnGroup, "SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnPollGroup");
    find(s.releaseMessage, "SteamAPI_SteamNetworkingMessage_t_Release");
    find(s.relationship, "SteamAPI_ISteamFriends_GetFriendRelationship");
    if (!s.self || !s.friends) {
        ok = false;
        if (error) *error = std::string(SteamApi::libraryName()) + " has no Steam networking";
    }
    if (!ok) return false;
    // The way through Steam's relays takes a moment to find: from now on it is ready when somebody connects.
    if (void* utils = api.interfaceOf("SteamNetworkingUtils"))
        if (const auto relays = reinterpret_cast<void (*)(void*)>(api.function("SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess"))) relays(utils);
    return true;
}

flat::ConfigValue sendBufferOption() {
    flat::ConfigValue option{};
    option.value = flat::kConfigSendBufferSize;
    option.type = flat::kConfigInt32;
    option.int64 = 0;
    option.int32 = kSendBuffer;
    return option;
}

// One connection's messages both ways: pieces, and what Steam has no room for.
class Link {
public:
    uint32_t handle = 0;
    uint64_t bytesIn = 0, bytesOut = 0;

    // False: the other side is too far behind.
    bool send(const flat::Sockets& s, Channel channel, std::span<const uint8_t> data) {
        const uint8_t bit = channel == Channel::Reliable ? kReliableBit : 0;
        if (!bit && data.size() <= kPiece) {
            scratch_.resize(1 + data.size());
            scratch_[0] = bit;
            std::copy(data.begin(), data.end(), scratch_.begin() + 1);
            // no room: dropped, as an unreliable message may be
            if (s.send(s.self, handle, scratch_.data(), static_cast<uint32_t>(scratch_.size()), flat::kSendUnreliable, nullptr) == flat::kResultOk)
                bytesOut += scratch_.size();
            unflushed_ = true;
            return true;
        }
        size_t at = 0;
        do {
            const size_t n = std::min(kPiece, data.size() - at);
            const bool more = at + n < data.size();
            std::vector<uint8_t> piece(1 + n);
            piece[0] = static_cast<uint8_t>(bit | (more ? kMoreBit : 0));
            std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(at), n, piece.begin() + 1);
            at += n;
            waitingBytes_ += piece.size();
            waiting_.push_back(std::move(piece));
        } while (at < data.size());
        drain(s);
        return waitingBytes_ <= kMaxWaiting;
    }

    void flush(const flat::Sockets& s) {
        drain(s);
        if (unflushed_) s.flush(s.self, handle);
        unflushed_ = false;
    }

    // Takes a message of Steam; true with the engine's message once it is whole. tooLong: more than the limit.
    bool receive(const flat::Message& message, size_t limit, NetEvent& out, bool& tooLong) {
        const auto* bytes = static_cast<const uint8_t*>(message.data);
        if (!bytes || message.size < 1) return false;
        bytesIn += static_cast<uint64_t>(message.size);
        const uint8_t head = bytes[0];
        const std::span<const uint8_t> body(bytes + 1, static_cast<size_t>(message.size) - 1);
        // Pieces only come reliably, one message after the other, so an unreliable message cannot be in the middle of them.
        const bool ordered = (message.flags & flat::kSendReliable) != 0;
        if ((ordered ? partial_.size() : 0) + body.size() > limit) {
            tooLong = true;
            return false;
        }
        if (ordered && ((head & kMoreBit) || !partial_.empty())) {
            partial_.insert(partial_.end(), body.begin(), body.end());
            if (head & kMoreBit) return false;
            out.data = std::move(partial_);
            partial_ = {};
        } else {
            out.data.assign(body.begin(), body.end());
        }
        out.type = NetEvent::Type::Message;
        out.channel = head & kReliableBit ? Channel::Reliable : Channel::Unreliable;
        return true;
    }

    bool stats(const flat::Sockets& s, TransportStats& out) const {
        flat::RealTimeStatus status{};
        if (s.status(s.self, handle, &status, 0, nullptr) != flat::kResultOk) return false;
        out.roundTripMs = static_cast<float>(std::max(0, status.ping));
        out.jitterMs = static_cast<float>(std::max(0, status.maxJitter)) / 1000.0f;
        out.lossPercent = status.qualityLocal >= 0.0f ? std::clamp(1.0f - status.qualityLocal, 0.0f, 1.0f) * 100.0f : 0.0f;
        out.bytesIn = bytesIn;
        out.bytesOut = bytesOut;
        return true;
    }

private:
    void drain(const flat::Sockets& s) {
        while (!waiting_.empty()) {
            const std::vector<uint8_t>& piece = waiting_.front();
            const int32_t result = s.send(s.self, handle, piece.data(), static_cast<uint32_t>(piece.size()), flat::kSendReliable, nullptr);
            if (result == flat::kResultLimitExceeded) return;  // no room now: in this order later
            if (result == flat::kResultOk) bytesOut += piece.size();  // anything else: the connection is ending
            unflushed_ = true;
            waitingBytes_ -= piece.size();
            waiting_.pop_front();
        }
    }

    std::deque<std::vector<uint8_t>> waiting_;
    size_t waitingBytes_ = 0;
    std::vector<uint8_t> partial_, scratch_;
    bool unflushed_ = false;
};

std::string endText(const flat::ConnectionInfo& info) {
    const std::string text(info.endDebug, strnlen(info.endDebug, sizeof(info.endDebug)));
    if (info.endReason == flat::kEndNormal && text.empty()) return "the host closed the connection";
    return "Steam: " + (text.empty() ? "the connection ended (" + std::to_string(info.endReason) + ")" : text);
}

uint64_t steamIdOf(const flat::Identity& identity) {
    uint64_t id = 0;
    if (identity.type == 16) std::memcpy(&id, identity.steamId, 8);
    return id;
}

class SteamServer final : public ITransport, private SteamApi::ConnectionSink {
public:
    SteamServer(const flat::Sockets& sockets, const TransportListenOptions& options, bool friendsOnly)
        : s_(sockets), options_(options), friendsOnly_(friendsOnly), user_(SteamApi::instance().userId()) {
        SteamApi::instance().addSink(this);  // before the socket is there: nobody is missed
        const flat::ConfigValue option = sendBufferOption();
        group_ = s_.createPollGroup(s_.self);
        socket_ = s_.createListenSocket(s_.self, 0, 1, &option);
    }
    ~SteamServer() override {
        SteamApi::instance().removeSink(this);
        if (!SteamApi::instance().running()) return;  // its connections went with it
        for (auto& [id, peer] : peers_) s_.close(s_.self, peer.link.handle, flat::kEndNormal, "the game was closed", true);
        if (socket_) s_.closeListenSocket(s_.self, socket_);
        if (group_) s_.destroyPollGroup(s_.self, group_);
    }
    bool listening() const { return socket_ != 0; }

    void update() override {
        SteamApi::instance().pump();
        std::vector<uint32_t> changed;
        {
            std::scoped_lock guard(changedMutex_);
            changed.swap(changed_);
        }
        for (uint32_t handle : changed) look(handle);
    }

    bool poll(NetEvent& out) override {
        if (events_.empty()) receive();
        if (events_.empty()) return false;
        out = std::move(events_.front());
        events_.pop_front();
        return true;
    }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        const auto it = peers_.find(connection);
        if (it == peers_.end() || it->second.link.send(s_, channel, data)) return;
        logWarn("steam: a friend's connection stopped taking data and was closed");
        end(connection, "too far behind", "the connection stopped taking data");
    }

    void disconnect(ConnectionId connection) override { end(connection, "", ""); }

    void flush() override {
        for (auto& [id, peer] : peers_) peer.link.flush(s_);
    }

    bool stats(ConnectionId connection, TransportStats& out) const override {
        const auto it = peers_.find(connection);
        return it != peers_.end() && it->second.link.stats(s_, out);
    }

    bool reach(TransportReach& out) const override {
        out.platformAddress = std::string(kScheme) + ":" + std::to_string(user_);
        return true;
    }

private:
    struct Peer {
        Link link;
        bool connected = false;  // the engine was told
    };

    void connectionChanged(uint32_t connection) override {
        std::scoped_lock guard(changedMutex_);
        changed_.push_back(connection);
    }

    // The state of a connection now: a new one is taken or refused, one that ended is let go.
    void look(uint32_t handle) {
        flat::ConnectionInfo info{};
        if (!s_.info(s_.self, handle, &info) || info.listenSocket != socket_ || !socket_) return;
        const auto known = ids_.find(handle);
        if (known == ids_.end()) {
            if (info.state == flat::kStateConnecting) take(handle, info);
            return;
        }
        if (info.state == flat::kStateConnected) {
            connected(known->second);
        } else if (info.state == flat::kStateClosedByPeer || info.state == flat::kStateProblem) {
            receive();  // what it sent before it left
            if (const auto still = ids_.find(handle); still != ids_.end()) end(still->second, nullptr, endText(info));
        }
    }

    void take(uint32_t handle, const flat::ConnectionInfo& info) {
        const uint64_t id = steamIdOf(info.remote);
        const char* refusal = nullptr;
        if (friendsOnly_ && id != user_ && s_.relationship(s_.friends, id) != flat::kRelationshipFriend) refusal = "only friends of the host can join";
        else if (peers_.size() >= options_.maxConnections) refusal = "the game is full";
        else if (s_.accept(s_.self, handle) != flat::kResultOk) refusal = "the host could not take the connection";
        if (refusal) {
            logInfo("steam: {} was not let in: {}", id, refusal);
            s_.close(s_.self, handle, flat::kEndRefused, refusal, false);
            return;
        }
        s_.setPollGroup(s_.self, handle, group_);
        const ConnectionId connection = nextId_++;
        ids_[handle] = connection;
        peers_[connection].link.handle = handle;
    }

    void connected(ConnectionId connection) {
        Peer& peer = peers_[connection];
        if (std::exchange(peer.connected, true)) return;
        NetEvent event;
        event.type = NetEvent::Type::Connected;
        event.connection = connection;
        events_.push_back(std::move(event));
    }

    void receive() {
        flat::Message* messages[64];
        for (;;) {
            const int32_t n = s_.receiveOnGroup(s_.self, group_, messages, 64);
            for (int32_t i = 0; i < n; ++i) {
                const auto known = ids_.find(messages[i]->connection);
                if (known != ids_.end()) {
                    const ConnectionId connection = known->second;
                    connected(connection);  // its data was faster than the news of it
                    NetEvent event;
                    event.connection = connection;
                    bool tooLong = false;
                    if (peers_[connection].link.receive(*messages[i], options_.maxMessageBytes, event, tooLong)) events_.push_back(std::move(event));
                    if (tooLong) {
                        logWarn("steam: a friend sent a message longer than {} KB and was disconnected", options_.maxMessageBytes / 1024);
                        end(connection, "a message is too long", "a message is too long");
                    }
                }
                s_.releaseMessage(messages[i]);
            }
            if (n < 64) return;
        }
    }

    // debug: what the other side is told (null: it ended by itself); why: what the engine is told.
    void end(ConnectionId connection, const char* debug, std::string why) {
        const auto it = peers_.find(connection);
        if (it == peers_.end()) return;
        Peer& peer = it->second;
        if (debug) peer.link.flush(s_);  // a kick reason sent just before still goes out
        s_.close(s_.self, peer.link.handle, flat::kEndNormal, debug, debug != nullptr);
        const bool told = peer.connected;
        ids_.erase(peer.link.handle);
        peers_.erase(it);
        if (!told) return;
        NetEvent event;
        event.type = NetEvent::Type::Disconnected;
        event.connection = connection;
        event.data.assign(why.begin(), why.end());
        events_.push_back(std::move(event));
    }

    flat::Sockets s_;
    TransportListenOptions options_;
    bool friendsOnly_;
    uint64_t user_;
    uint32_t socket_ = 0, group_ = 0;
    std::unordered_map<ConnectionId, Peer> peers_;
    std::unordered_map<uint32_t, ConnectionId> ids_;  // Steam's handle -> ours
    ConnectionId nextId_ = 1;
    std::deque<NetEvent> events_;
    std::mutex changedMutex_;
    std::vector<uint32_t> changed_;
};

class SteamClient final : public ITransport {
public:
    SteamClient(const flat::Sockets& sockets, uint64_t steamId) : s_(sockets) {
        flat::Identity identity;
        std::memcpy(identity.steamId, &steamId, 8);
        const flat::ConfigValue option = sendBufferOption();
        link_.handle = s_.connect(s_.self, identity, 0, 1, &option);
    }
    ~SteamClient() override {
        if (!link_.handle || !SteamApi::instance().running()) return;
        link_.flush(s_);
        s_.close(s_.self, link_.handle, flat::kEndNormal, "the player left", true);
    }
    bool opened() const { return link_.handle != 0; }

    void update() override {
        SteamApi::instance().pump();
        if (!link_.handle) return;
        flat::ConnectionInfo info{};
        const bool known = s_.info(s_.self, link_.handle, &info);
        if (known && info.state == flat::kStateConnected) connected();
        const bool over = !known || info.state == flat::kStateClosedByPeer || info.state == flat::kStateProblem || info.state == flat::kStateNone;
        receive();  // also what came before the end: the reason of a kick
        if (over) end(known ? endText(info) : "the connection to Steam ended");
    }

    bool poll(NetEvent& out) override {
        if (events_.empty()) receive();
        if (events_.empty()) return false;
        out = std::move(events_.front());
        events_.pop_front();
        return true;
    }

    void send(ConnectionId, Channel channel, std::span<const uint8_t> data) override {
        if (link_.handle && !link_.send(s_, channel, data)) end("the host stopped taking data");
    }
    void disconnect(ConnectionId) override {
        if (link_.handle) link_.flush(s_);
        end("");
    }
    void flush() override {
        if (link_.handle) link_.flush(s_);
    }
    bool stats(ConnectionId, TransportStats& out) const override { return link_.handle && link_.stats(s_, out); }

private:
    void connected() {
        if (std::exchange(connected_, true)) return;
        NetEvent event;
        event.type = NetEvent::Type::Connected;
        event.connection = 1;
        events_.push_back(std::move(event));
    }

    void receive() {
        flat::Message* messages[64];
        while (link_.handle) {
            const int32_t n = s_.receive(s_.self, link_.handle, messages, 64);
            bool tooLong = false;
            for (int32_t i = 0; i < n; ++i) {
                NetEvent event;
                event.connection = 1;
                if (link_.receive(*messages[i], kMaxFromServer, event, tooLong)) {
                    connected();
                    events_.push_back(std::move(event));
                }
                s_.releaseMessage(messages[i]);
            }
            if (tooLong) end("a message is too long");
            if (n < 64) return;
        }
    }

    void end(const std::string& why) {
        if (!link_.handle) return;
        s_.close(s_.self, link_.handle, flat::kEndNormal, "", true);
        link_.handle = 0;
        NetEvent event;  // also when it never connected: the game tries again or says why
        event.type = NetEvent::Type::Disconnected;
        event.connection = 1;
        event.data.assign(why.begin(), why.end());
        events_.push_back(std::move(event));
    }

    flat::Sockets s_;
    Link link_;
    bool connected_ = false;
    std::deque<NetEvent> events_;
};

}  // namespace

uint64_t steamIdOf(std::string_view address) {
    if (!address.starts_with(kScheme) || address.size() <= kScheme.size() || address[kScheme.size()] != ':') return 0;
    const std::string_view digits = address.substr(kScheme.size() + 1);
    uint64_t id = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), id);
    return error == std::errc() && end == digits.data() + digits.size() ? id : 0;
}

std::unique_ptr<ITransport> listenSteam(const TransportListenOptions& options, bool friendsOnly, std::string* error) {
    flat::Sockets sockets;
    if (!loadSockets(sockets, error)) return nullptr;
    auto server = std::make_unique<SteamServer>(sockets, options, friendsOnly);
    if (server->listening()) return server;
    if (error) *error = "Steam gave no socket to listen on";
    return nullptr;
}

std::unique_ptr<ITransport> connectSteam(uint64_t steamId, std::string* error) {
    flat::Sockets sockets;
    if (!loadSockets(sockets, error)) return nullptr;
    auto client = std::make_unique<SteamClient>(sockets, steamId);
    if (client->opened()) return client;
    if (error) *error = "Steam gave no connection";
    return nullptr;
}

}  // namespace me::steam
