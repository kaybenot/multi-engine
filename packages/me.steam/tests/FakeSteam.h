#pragma once
// The switches of the stand-in of Steam's library (FakeSteam.cpp), looked up by name like the library's own functions.
#include <cstdint>

struct FakeSteamControl {
    bool running = true;              // the Steam client runs
    bool owned = true;                // ... and the account owns the app
    bool restart = false;             // SteamAPI_RestartAppIfNecessary says yes
    uint64_t user = 76561197960287930ull;
    uint64_t connectAs = 0;           // whom the next connections come from (0: user)
    uint64_t friendId = 76561197960287931ull;
    uint32_t sendRoom = 512 * 1024;   // bytes a connection may have unread
    int initialized = 0, shutdowns = 0, relayInits = 0, released = 0, received = 0;
    int openConnections = 0, listenSockets = 0;
    char connectString[256] = {};     // the rich presence "connect"
    char statusText[256] = {};        // ... and "status"
    int presenceKeys = 0;
    int statsStored = 0;
    char launchCommand[256] = {};
    char invited[256] = {};           // what the overlay's invitation carries
};
// "fakeSteamControl": FakeSteamControl* ()
// "fakeSteamPost": void (int32_t callback, const void* data, int32_t size): a message for the game
