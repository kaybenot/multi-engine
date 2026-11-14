#pragma once
// Project Settings > Network and > Prediction (ProjectSettings/Network.json, Prediction.json).
#include <nlohmann/json_fwd.hpp>

#include <cstdint>

namespace me {

struct ProjectSettings;
struct ServerSettings;
struct ClientSettings;

struct NetworkSettings {
    static constexpr const char* kSection = "Network";
    uint16_t port = 7777;
    uint32_t tickRate = 20;              // server simulation + send rate (Hz)
    float interestRadius = 120.0f;       // view distance: entities farther away are not sent
    uint32_t maxClients = 4096;
    uint32_t snapshotBudgetBytes = 1200; // unreliable bytes per client per tick
    float interpolationDelay = 0.1f;     // seconds clients stay behind the server (smoothness vs lag)
    // Sleeping cells (SimulationCells.h): parts of the world without players are not simulated.
    bool sleepCells = true;
    float simulationCellSize = 128.0f;   // m
    float sleepDelay = 10.0f;            // s without players nearby before a cell sleeps
    uint32_t farTickInterval = 4;        // awake cells no player sees: game code ticks every Nth tick
    // Map instances (ServerHost): ticked side by side on worker threads; ones without players less often.
    uint32_t instanceThreads = 0;        // 0: one per CPU core, 1: one after another on the server's thread
    uint32_t emptyInstanceTickInterval = 4;  // an instance without players ticks every Nth tick (1: always)
    // The handshake (me/replication/Auth.h, package me.auth): Hello within helloTimeout s, verified
    // within authTimeout s, at most maxPendingConnections connections doing either at once.
    float helloTimeout = 10.0f;
    float authTimeout = 15.0f;
    uint32_t maxPendingConnections = 64;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

struct PredictionSettings {
    static constexpr const char* kSection = "Prediction";
    bool enabled = true;                 // predict the player's own character on the client
    float correctionThreshold = 0.02f;   // m: difference to the server that triggers a correction
    float correctionSmoothing = 12.0f;   // 1/s: how fast corrections are blended in
    float snapDistance = 3.0f;           // m: bigger corrections (teleports) jump immediately

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// Runtime settings of a server / client host derived from the project's sections.
ServerSettings serverSettings(const ProjectSettings& settings);
ClientSettings clientSettings(const ProjectSettings& settings);

}  // namespace me
