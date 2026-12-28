// A stand-in of Steam's library for the tests, written from the public documentation: the functions this package uses, one
// player, connections between two ends in this process. It does what the documentation says a game may rely on (states,
// messages read by hand, a full send buffer), nothing more.
#include "FakeSteam.h"

#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../src/SteamFlat.h"

using namespace me::steam::flat;

#ifdef _WIN32
#define API extern "C" __declspec(dllexport)
#else
#define API extern "C" __attribute__((visibility("default")))
#endif

namespace {

FakeSteamControl g_control;
std::recursive_mutex g_mutex;

struct Callback {
    int32_t id;
    std::vector<uint8_t> data;
};
std::deque<Callback> g_callbacks;
Callback g_current;

struct End {
    uint32_t peer = 0;          // the other end
    uint32_t listenSocket = 0;  // the side that listens
    uint64_t remoteUser = 0;
    int32_t state = kStateConnecting;
    int32_t reason = 0;
    std::string debug;
    uint32_t group = 0;
    std::deque<std::pair<std::vector<uint8_t>, int32_t>> inbox;
    size_t unread = 0;
};
std::map<uint32_t, End> g_ends;
std::map<uint32_t, bool> g_sockets;
uint32_t g_next = 100;

std::map<std::string, std::string> g_presence;
std::map<std::string, int32_t> g_ints;
std::map<std::string, float> g_floats;
std::map<std::string, bool> g_achievements = {{"FIRST_WIN", false}};
int g_self;  // interfaces are only passed back

void post(int32_t id, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    g_callbacks.push_back({id, std::vector<uint8_t>(bytes, bytes + size)});
}
void changed(uint32_t connection) {
    uint8_t data[712] = {};  // the handle comes first; the rest is asked for with GetConnectionInfo
    std::memcpy(data, &connection, 4);
    post(kConnectionStatusChanged, data, sizeof(data));
}

void release(Message* message) {
    ++g_control.released;
    delete[] static_cast<uint8_t*>(message->data);
    delete message;
}

Message* take(uint32_t handle, End& end) {
    auto [data, flags] = std::move(end.inbox.front());
    end.inbox.pop_front();
    end.unread -= data.size();
    ++g_control.received;
    auto* message = new Message{};
    auto* bytes = new uint8_t[data.size() + 1];
    std::memcpy(bytes, data.data(), data.size());
    message->data = bytes;
    message->size = static_cast<int32_t>(data.size());
    message->connection = handle;
    message->flags = flags;
    message->release = release;
    return message;
}

}  // namespace

API FakeSteamControl* fakeSteamControl() { return &g_control; }
API void fakeSteamPost(int32_t id, const void* data, int32_t size) {
    std::scoped_lock guard(g_mutex);
    post(id, data, static_cast<size_t>(size));
}

// ---- starting

API bool SteamAPI_RestartAppIfNecessary(uint32_t) { return g_control.restart; }
API int32_t SteamAPI_InitFlat(char* message) {
    if (!g_control.running) return kInitNoSteam;
    if (!g_control.owned) {
        std::strcpy(message, "no license");
        return 1;
    }
    ++g_control.initialized;
    return kInitOk;
}
API void SteamAPI_Shutdown() { ++g_control.shutdowns; }
API void SteamAPI_ManualDispatch_Init() {}
API int32_t SteamAPI_GetHSteamPipe() { return 7; }
API void SteamAPI_ManualDispatch_RunFrame(int32_t) {}
API bool SteamAPI_ManualDispatch_GetNextCallback(int32_t pipe, void* out) {
    std::scoped_lock guard(g_mutex);
    if (pipe != 7 || g_callbacks.empty()) return false;
    g_current = std::move(g_callbacks.front());
    g_callbacks.pop_front();
    *static_cast<CallbackMsg*>(out) = CallbackMsg{1, g_current.id, g_current.data.data(), static_cast<int32_t>(g_current.data.size())};
    return true;
}
API void SteamAPI_ManualDispatch_FreeLastCallback(int32_t) { g_current = {}; }

// ---- interfaces: versions newer than any this package was written with
API void* SteamAPI_SteamUser_v027() { return &g_self; }
API void* SteamAPI_SteamFriends_v031() { return &g_self; }
API void* SteamAPI_SteamApps_v009() { return &g_self; }
API void* SteamAPI_SteamUtils_v011() { return &g_self; }
API void* SteamAPI_SteamUserStats_v014() { return &g_self; }
API void* SteamAPI_SteamNetworkingSockets_SteamAPI_v013() { return &g_self; }
API void* SteamAPI_SteamNetworkingUtils_SteamAPI_v005() { return &g_self; }

API uint64_t SteamAPI_ISteamUser_GetSteamID(void*) { return g_control.user; }
API uint32_t SteamAPI_ISteamUser_GetAuthTicketForWebApi(void*, const char* identity) {
    if (std::strcmp(identity, "multi-engine") != 0) return 0;
    std::vector<uint8_t> data(12 + 2560);  // GetTicketForWebApiResponse_t
    const uint32_t ticket = 9;
    const int32_t result = 1, size = 3;
    std::memcpy(data.data(), &ticket, 4);
    std::memcpy(data.data() + 4, &result, 4);
    std::memcpy(data.data() + 8, &size, 4);
    data[12] = 0xAB, data[13] = 0x01, data[14] = 0xFF;
    std::scoped_lock guard(g_mutex);
    post(168, data.data(), data.size());
    return ticket;
}
API void SteamAPI_ISteamUser_CancelAuthTicket(void*, uint32_t) {}

// ---- friends
API const char* SteamAPI_ISteamFriends_GetPersonaName(void*) { return "Host"; }
API const char* SteamAPI_ISteamFriends_GetFriendPersonaName(void*, uint64_t id) { return id == g_control.friendId ? "Zoë" : "[unknown]"; }
API int32_t SteamAPI_ISteamFriends_GetFriendRelationship(void*, uint64_t id) { return id == g_control.friendId ? kRelationshipFriend : 0; }
API int32_t SteamAPI_ISteamFriends_GetFriendCount(void*, int32_t) { return 1; }
API uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void*, int32_t, int32_t) { return g_control.friendId; }
API bool SteamAPI_ISteamFriends_GetFriendGamePlayed(void*, uint64_t, void* info) {
    std::memset(info, 0, 24);
    const uint64_t game = 480;
    std::memcpy(info, &game, 8);
    return true;
}
API const char* SteamAPI_ISteamFriends_GetFriendRichPresence(void*, uint64_t, const char* key) {
    if (std::strcmp(key, "connect") == 0) return "--connect steam:76561197960287931";
    return std::strcmp(key, "status") == 0 ? "In a mine" : "";
}
API bool SteamAPI_ISteamFriends_SetRichPresence(void*, const char* key, const char* value) {
    std::scoped_lock guard(g_mutex);
    if (value && *value) g_presence[key] = value;
    else g_presence.erase(key);
    g_control.presenceKeys = static_cast<int>(g_presence.size());
    std::snprintf(g_control.connectString, 256, "%s", g_presence["connect"].c_str());
    std::snprintf(g_control.statusText, 256, "%s", g_presence["status"].c_str());
    std::erase_if(g_presence, [](const auto& p) { return p.second.empty(); });
    return true;
}
API void SteamAPI_ISteamFriends_ClearRichPresence(void*) {
    std::scoped_lock guard(g_mutex);
    g_presence.clear();
    g_control.presenceKeys = 0;
    g_control.connectString[0] = g_control.statusText[0] = 0;
}
API void SteamAPI_ISteamFriends_ActivateGameOverlay(void*, const char*) {}
API void SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString(void*, const char* text) { std::snprintf(g_control.invited, 256, "%s", text); }
API bool SteamAPI_ISteamFriends_InviteUserToGame(void*, uint64_t, const char* text) {
    std::snprintf(g_control.invited, 256, "%s", text);
    return true;
}
API bool SteamAPI_ISteamUtils_IsOverlayEnabled(void*) { return true; }
API uint32_t SteamAPI_ISteamUtils_GetAppID(void*) { return 480; }

// ---- apps, statistics
API const char* SteamAPI_ISteamApps_GetCurrentGameLanguage(void*) { return "polish"; }
API bool SteamAPI_ISteamApps_BIsDlcInstalled(void*, uint32_t id) { return id == 481; }
API int32_t SteamAPI_ISteamApps_GetLaunchCommandLine(void*, char* out, int32_t size) {
    std::snprintf(out, static_cast<size_t>(size), "%s", g_control.launchCommand);
    return static_cast<int32_t>(std::strlen(g_control.launchCommand));
}
API bool SteamAPI_ISteamUserStats_GetAchievement(void*, const char* name, bool* unlocked) {
    const auto it = g_achievements.find(name);
    if (it != g_achievements.end()) *unlocked = it->second;
    return it != g_achievements.end();
}
API bool SteamAPI_ISteamUserStats_SetAchievement(void*, const char* name) {
    const auto it = g_achievements.find(name);
    if (it != g_achievements.end()) it->second = true;
    return it != g_achievements.end();
}
API bool SteamAPI_ISteamUserStats_ClearAchievement(void*, const char* name) {
    g_achievements[name] = false;
    return true;
}
API bool SteamAPI_ISteamUserStats_IndicateAchievementProgress(void*, const char*, uint32_t, uint32_t) { return true; }
API bool SteamAPI_ISteamUserStats_GetStatInt32(void*, const char* name, int32_t* value) {
    *value = g_ints[name];
    return true;
}
API bool SteamAPI_ISteamUserStats_SetStatInt32(void*, const char* name, int32_t value) {
    g_ints[name] = value;
    return true;
}
API bool SteamAPI_ISteamUserStats_GetStatFloat(void*, const char* name, float* value) {
    *value = g_floats[name];
    return true;
}
API bool SteamAPI_ISteamUserStats_SetStatFloat(void*, const char* name, float value) {
    g_floats[name] = value;
    return true;
}
API bool SteamAPI_ISteamUserStats_StoreStats(void*) {
    ++g_control.statsStored;
    return true;
}

// ---- the network
API void SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess(void*) { ++g_control.relayInits; }

API uint32_t SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P(void*, int32_t, int32_t options, const ConfigValue* option) {
    if (options != 1 || option->value != kConfigSendBufferSize || option->type != kConfigInt32) return 0;
    std::scoped_lock guard(g_mutex);
    ++g_control.listenSockets;
    g_sockets[++g_next] = true;
    return g_next;
}
API bool SteamAPI_ISteamNetworkingSockets_CloseListenSocket(void*, uint32_t socket) {
    std::scoped_lock guard(g_mutex);
    --g_control.listenSockets;
    return g_sockets.erase(socket) > 0;
}
API uint32_t SteamAPI_ISteamNetworkingSockets_ConnectP2P(void*, const Identity& to, int32_t, int32_t, const ConfigValue*) {
    std::scoped_lock guard(g_mutex);
    uint64_t target = 0;
    std::memcpy(&target, to.steamId, 8);
    const uint32_t mine = ++g_next, theirs = ++g_next;
    End& a = g_ends[mine];
    ++g_control.openConnections;
    a.remoteUser = target;
    if (target != g_control.user || g_sockets.empty()) {  // that player's game is not open
        a.state = kStateProblem;
        a.reason = 5003;
        a.debug = "Timed out attempting to connect";
        changed(mine);
        return mine;
    }
    ++g_control.openConnections;
    End& b = g_ends[theirs];
    g_ends[mine].peer = theirs;
    b.peer = mine;
    b.listenSocket = g_sockets.begin()->first;
    b.remoteUser = g_control.connectAs ? g_control.connectAs : g_control.user;
    changed(theirs);
    return mine;
}
API int32_t SteamAPI_ISteamNetworkingSockets_AcceptConnection(void*, uint32_t connection) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it == g_ends.end() || it->second.state != kStateConnecting) return 11;
    it->second.state = kStateConnected;
    changed(connection);
    if (const auto peer = g_ends.find(it->second.peer); peer != g_ends.end()) {
        peer->second.state = kStateConnected;
        changed(peer->first);
    }
    return kResultOk;
}
API bool SteamAPI_ISteamNetworkingSockets_CloseConnection(void*, uint32_t connection, int32_t reason, const char* debug, bool) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it == g_ends.end()) return false;
    if (const auto peer = g_ends.find(it->second.peer); peer != g_ends.end() && peer->second.state < kStateClosedByPeer) {
        peer->second.state = kStateClosedByPeer;
        peer->second.reason = reason;
        peer->second.debug = debug ? debug : "";
        changed(peer->first);
    }
    g_ends.erase(it);
    --g_control.openConnections;
    return true;
}
API int32_t SteamAPI_ISteamNetworkingSockets_SendMessageToConnection(void*, uint32_t connection, const void* data, uint32_t size, int32_t flags, int64_t*) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it == g_ends.end()) return 8;
    if (size > kMaxMessage) return 8;  // k_EResultInvalidParam
    if (it->second.state != kStateConnected) return 11;
    End& peer = g_ends[it->second.peer];
    if (peer.unread != 0 && peer.unread + size > g_control.sendRoom) return kResultLimitExceeded;
    const auto* bytes = static_cast<const uint8_t*>(data);
    peer.inbox.emplace_back(std::vector<uint8_t>(bytes, bytes + size), flags);
    peer.unread += size;
    return kResultOk;
}
API int32_t SteamAPI_ISteamNetworkingSockets_FlushMessagesOnConnection(void*, uint32_t) { return kResultOk; }
API int32_t SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection(void*, uint32_t connection, Message** out, int32_t max) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it == g_ends.end()) return -1;
    int32_t n = 0;
    while (n < max && !it->second.inbox.empty()) out[n++] = take(connection, it->second);
    return n;
}
API bool SteamAPI_ISteamNetworkingSockets_GetConnectionInfo(void*, uint32_t connection, ConnectionInfo* info) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it == g_ends.end()) return false;
    *info = {};
    info->remote.type = 16;
    info->remote.size = 8;
    std::memcpy(info->remote.steamId, &it->second.remoteUser, 8);
    info->listenSocket = it->second.listenSocket;
    info->state = it->second.state;
    info->endReason = it->second.reason;
    std::snprintf(info->endDebug, sizeof(info->endDebug), "%s", it->second.debug.c_str());
    return true;
}
API int32_t SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus(void*, uint32_t connection, RealTimeStatus* out, int32_t, void*) {
    std::scoped_lock guard(g_mutex);
    if (!g_ends.count(connection)) return 8;
    *out = {};
    out->ping = 42;
    out->qualityLocal = 0.75f;
    out->maxJitter = 3000;
    return kResultOk;
}
API uint32_t SteamAPI_ISteamNetworkingSockets_CreatePollGroup(void*) { return 5; }
API bool SteamAPI_ISteamNetworkingSockets_DestroyPollGroup(void*, uint32_t) { return true; }
API bool SteamAPI_ISteamNetworkingSockets_SetConnectionPollGroup(void*, uint32_t connection, uint32_t group) {
    std::scoped_lock guard(g_mutex);
    const auto it = g_ends.find(connection);
    if (it != g_ends.end()) it->second.group = group;
    return it != g_ends.end();
}
API int32_t SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnPollGroup(void*, uint32_t group, Message** out, int32_t max) {
    std::scoped_lock guard(g_mutex);
    int32_t n = 0;
    for (auto& [handle, end] : g_ends)
        while (end.group == group && n < max && !end.inbox.empty()) out[n++] = take(handle, end);
    return n;
}
API void SteamAPI_SteamNetworkingMessage_t_Release(Message* message) { message->release(message); }
