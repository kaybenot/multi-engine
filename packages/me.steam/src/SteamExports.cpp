// What C# (MultiEngine.Steam) calls: starting Steam, its messages, and its functions by name.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "me/core/Export.h"
#include "me/steam/SteamApi.h"

using me::steam::SteamApi;

// libraries: files to try before the settings', separated by new lines (null: none). Returns a SteamStatus; error: why.
extern "C" ME_EXPORT int32_t meSteamStart(uint32_t appId, const char* libraries, char* error, uint32_t capacity) {
    std::vector<std::string> list;
    for (std::string rest = libraries ? libraries : ""; !rest.empty();) {
        const size_t end = rest.find('\n');
        if (std::string one = rest.substr(0, end); !one.empty()) list.push_back(std::move(one));
        rest = end == std::string::npos ? std::string() : rest.substr(end + 1);
    }
    std::string why;
    SteamApi& api = SteamApi::instance();
    api.start(&why, appId, list);
    if (error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
    return static_cast<int32_t>(api.status());
}

extern "C" ME_EXPORT int32_t meSteamStatus() { return static_cast<int32_t>(SteamApi::instance().status()); }
extern "C" ME_EXPORT uint64_t meSteamUserId() { return SteamApi::instance().userId(); }
extern "C" ME_EXPORT void meSteamPump() { SteamApi::instance().pump(); }

// The next message: its size (copied into buffer when it fits, and only then taken), -1: none.
extern "C" ME_EXPORT int32_t meSteamNextMessage(int32_t* id, uint8_t* buffer, uint32_t capacity) {
    SteamApi& api = SteamApi::instance();
    if (const size_t size = api.nextMessageSize(); size > capacity) return static_cast<int32_t>(size);
    SteamApi::Message message;
    if (!api.nextMessage(message)) return -1;
    if (id) *id = message.id;
    if (!message.data.empty()) std::memcpy(buffer, message.data.data(), message.data.size());
    return static_cast<int32_t>(message.data.size());
}

extern "C" ME_EXPORT void* meSteamFunction(const char* name) { return SteamApi::instance().function(name); }
extern "C" ME_EXPORT void* meSteamInterface(const char* name) { return SteamApi::instance().interfaceOf(name); }
