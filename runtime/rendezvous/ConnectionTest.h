#pragma once
// Host co-op over the internet without a game: two players try whether their routers let them connect, over the same
// transport a game uses (listenEnet, joinEnet). The log says which path was found.
#include <atomic>
#include <cstdint>
#include <string>

namespace me {

struct ConnectionTest {
    std::string service;     // the rendezvous service, "host[:port]"
    std::string code;        // the guest: the host's code
    uint16_t port = 7777;    // the host: its UDP port
    bool mapPort = true;     // the host: ask the router to forward the port, as a game does
    int seconds = 10;        // the guest: how long to measure
    bool relayOnly = false;  // the guest: do not try a direct path
};

// Opens a "game" that sends every message back, until `stop`. Returns the process's exit code.
int runTestHost(const ConnectionTest& test, const std::atomic<bool>& stop);
// Joins it, measures the round trip and the loss and prints them. 0: connected.
int runTestJoin(const ConnectionTest& test, const std::atomic<bool>& stop);

}  // namespace me
