#pragma once
// The part of the Steamworks flat interface this package uses, declared from its public documentation
// (partner.steamgames.com/doc/api): the engine carries nothing of the SDK. 64-bit platforms only. Structures the library
// writes keep its layout; the tests check their sizes against the documented ones.
#include <cstddef>
#include <cstdint>

namespace me::steam::flat {

// ESteamAPIInitResult
constexpr int32_t kInitOk = 0, kInitNoSteam = 2;

// EResult
constexpr int32_t kResultOk = 1, kResultLimitExceeded = 25;

// The messages (callbacks) handled here.
constexpr int32_t kConnectionStatusChanged = 1221;

// EFriendRelationship
constexpr int32_t kRelationshipFriend = 3;

// ESteamNetworkingConnectionState
constexpr int32_t kStateNone = 0, kStateConnecting = 1, kStateFindingRoute = 2, kStateConnected = 3, kStateClosedByPeer = 4, kStateProblem = 5;

// k_nSteamNetworkingSend_*
constexpr int32_t kSendUnreliable = 0, kSendReliable = 8;
constexpr uint32_t kMaxMessage = 512 * 1024;  // k_cbMaxSteamNetworkingSocketsMessageSizeSend

// ESteamNetworkingConfigValue / ESteamNetworkingConfigDataType
constexpr int32_t kConfigSendBufferSize = 9, kConfigInt32 = 1;

// ESteamNetConnectionEnd: 1000 to 1999 are the application's own, for a normal end.
constexpr int32_t kEndNormal = 1000, kEndRefused = 1001;

struct CallbackMsg {
    int32_t user;
    int32_t callback;
    uint8_t* param;
    int32_t size;
};

struct Identity {  // SteamNetworkingIdentity (packed)
    int32_t type = 16;  // k_ESteamNetworkingIdentityType_SteamID
    int32_t size = 8;
    uint8_t steamId[8] = {};
    uint8_t rest[120] = {};
};
static_assert(sizeof(Identity) == 136 && alignof(Identity) == 4);

struct ConnectionInfo {  // SteamNetConnectionInfo_t
    Identity remote;
    int64_t userData;
    uint32_t listenSocket;
    uint8_t address[18];
    uint16_t pad;
    uint32_t popRemote, popRelay;
    int32_t state;
    int32_t endReason;
    char endDebug[128];
    char description[128];
    int32_t flags;
    uint32_t reserved[63];
};
static_assert(offsetof(ConnectionInfo, listenSocket) == 144 && offsetof(ConnectionInfo, state) == 176 && offsetof(ConnectionInfo, endDebug) == 184 &&
              sizeof(ConnectionInfo) == 696);

struct RealTimeStatus {  // SteamNetConnectionRealTimeStatus_t
    int32_t state;
    int32_t ping;
    float qualityLocal, qualityRemote;  // 0..1, the packets that arrived; -1: not known
    float outPackets, outBytes, inPackets, inBytes;  // per second
    int32_t sendRate;
    int32_t pendingUnreliable, pendingReliable, sentUnackedReliable;
    int64_t queueTime;
    int32_t maxJitter;  // microseconds; -1: not known
    uint32_t reserved[15];
};
static_assert(offsetof(RealTimeStatus, queueTime) == 48 && sizeof(RealTimeStatus) == 120);

struct Message {  // SteamNetworkingMessage_t
    void* data;
    int32_t size;
    uint32_t connection;
    Identity peer;
    int64_t connectionUserData;
    int64_t received;
    int64_t number;
    void (*freeData)(Message*);
    void (*release)(Message*);
    int32_t channel;
    int32_t flags;
    int64_t userData;
    uint16_t lane;
    uint16_t pad;
};
static_assert(offsetof(Message, connectionUserData) == 152 && offsetof(Message, release) == 184 && offsetof(Message, userData) == 200);

struct ConfigValue {  // SteamNetworkingConfigValue_t
    int32_t value;
    int32_t type;
    union {
        int32_t int32;
        int64_t int64;
    };
};
static_assert(sizeof(ConfigValue) == 16);

// ISteamNetworkingSockets and what goes with it, found by name when the network is first used.
struct Sockets {
    void* self = nullptr;
    void* friends = nullptr;
    uint32_t (*createListenSocket)(void*, int32_t virtualPort, int32_t options, const ConfigValue*) = nullptr;
    uint32_t (*connect)(void*, const Identity&, int32_t virtualPort, int32_t options, const ConfigValue*) = nullptr;
    int32_t (*accept)(void*, uint32_t connection) = nullptr;
    bool (*close)(void*, uint32_t connection, int32_t reason, const char* debug, bool linger) = nullptr;
    bool (*closeListenSocket)(void*, uint32_t socket) = nullptr;
    int32_t (*send)(void*, uint32_t connection, const void* data, uint32_t size, int32_t flags, int64_t* number) = nullptr;
    int32_t (*flush)(void*, uint32_t connection) = nullptr;
    int32_t (*receive)(void*, uint32_t connection, Message** out, int32_t max) = nullptr;
    bool (*info)(void*, uint32_t connection, ConnectionInfo*) = nullptr;
    int32_t (*status)(void*, uint32_t connection, RealTimeStatus*, int32_t lanes, void*) = nullptr;
    uint32_t (*createPollGroup)(void*) = nullptr;
    bool (*destroyPollGroup)(void*, uint32_t group) = nullptr;
    bool (*setPollGroup)(void*, uint32_t connection, uint32_t group) = nullptr;
    int32_t (*receiveOnGroup)(void*, uint32_t group, Message** out, int32_t max) = nullptr;
    void (*releaseMessage)(Message*) = nullptr;
    int32_t (*relationship)(void*, uint64_t steamId) = nullptr;
};

}  // namespace me::steam::flat
