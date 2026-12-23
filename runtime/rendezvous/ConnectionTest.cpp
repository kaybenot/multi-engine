#include "ConnectionTest.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "me/core/Log.h"
#include "me/net/EnetTransport.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace me {

namespace {

constexpr auto kStep = std::chrono::milliseconds(2);
constexpr double kSendInterval = 0.05;   // 20 messages a second, like a game's snapshots
constexpr size_t kMessageBytes = 200;
constexpr double kConnectSeconds = 30.0;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Waits kStep. An ordinary sleep on Windows takes up to 16 ms, on both ends, which would end up in the round trip shown.
void pause() {
#if defined(_WIN32)
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(kStep).count() / 100;  // relative, in 100 ns
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
#endif
    std::this_thread::sleep_for(kStep);
}

}  // namespace

int runTestHost(const ConnectionTest& test, const std::atomic<bool>& stop) {
    EnetServerSettings settings;
    settings.port = test.port;
    settings.maxClients = 16;
    settings.rendezvous = test.service;
    std::string error;
    auto transport = listenEnet(settings, &error);
    if (!transport) {
        logError("{}", error);
        return 1;
    }
    if (test.mapPort) {
        PortMappingOptions mapping;
        mapping.port = test.port;
        mapping.description = "Multi Engine connection test";
        transport = withPortMapping(std::move(transport), std::move(mapping));
    }
    std::string code;
    while (!stop) {
        transport->update();
        TransportReach reach;
        if (transport->reach(reach) && reach.joinCode != code) {
            code = reach.joinCode;
            if (!code.empty()) std::printf("\nCODE: %s   (your friend: --test-join %s %s)   Ctrl+C ends the test\n\n", code.c_str(), test.service.c_str(), code.c_str());
        }
        NetEvent event;
        while (transport->poll(event)) {
            if (event.type == NetEvent::Type::Connected) logInfo("connection {} works", event.connection);
            else if (event.type == NetEvent::Type::Disconnected) logInfo("connection {} ended", event.connection);
            else transport->send(event.connection, event.channel, event.data);
        }
        transport->flush();
        std::fflush(stdout);
        pause();
    }
    return 0;
}

int runTestJoin(const ConnectionTest& test, const std::atomic<bool>& stop) {
    std::string error;
    auto transport = joinEnet({.rendezvous = test.service, .code = test.code, .punch = !test.relayOnly}, EnetClientSettings{}, &error);
    if (!transport) {
        logError("{}", error);
        return 1;
    }
    const double started = now();
    double connected = 0.0, nextSend = 0.0;
    uint32_t sent = 0;
    std::vector<float> roundTrips;
    bool closed = false;
    while (!stop && !closed) {
        const double time = now();
        if (connected == 0.0 && time - started > kConnectSeconds) break;
        const double measured = connected == 0.0 ? 0.0 : time - connected;
        if (measured > test.seconds + 1.0) break;  // a second for the last answers
        if (connected != 0.0 && measured < test.seconds && time >= nextSend) {
            nextSend = time + kSendInterval;
            std::vector<uint8_t> message(kMessageBytes, 0);
            std::memcpy(message.data(), &time, sizeof(time));
            transport->send(1, Channel::Unreliable, message);
            ++sent;
        }
        transport->update();
        NetEvent event;
        while (transport->poll(event)) {
            if (event.type == NetEvent::Type::Connected) {
                connected = now();
                logInfo("connected after {:.1f} s, measuring for {} s", connected - started, test.seconds);
            } else if (event.type == NetEvent::Type::Disconnected) {
                closed = true;
            } else if (event.data.size() == kMessageBytes) {
                double then = 0.0;
                std::memcpy(&then, event.data.data(), sizeof(then));
                roundTrips.push_back(static_cast<float>((now() - then) * 1000.0));
            }
        }
        transport->flush();
        pause();
    }
    if (connected == 0.0) {
        std::printf("\nRESULT: no connection\n");
        return 1;
    }
    std::sort(roundTrips.begin(), roundTrips.end());
    if (roundTrips.empty()) {
        std::printf("\nRESULT: connected, but no message came back%s\n", closed ? " (the connection was lost)" : "");
        return 1;
    }
    const auto at = [&](double part) { return roundTrips[static_cast<size_t>(part * static_cast<double>(roundTrips.size() - 1))]; };
    const double lost = sent > roundTrips.size() ? 100.0 * static_cast<double>(sent - roundTrips.size()) / sent : 0.0;
    std::printf("\nRESULT: connected%s, round trip %.0f ms (95%%: %.0f ms), %.1f%% of %u messages lost\n", closed ? " and then lost" : "", at(0.5), at(0.95), lost, sent);
    return closed ? 1 : 0;
}

}  // namespace me
