#pragma once
// Per-project settings (Edit > Project Settings in the editor), stored in the project as one
// JSON file per section, so they are easy to read in a diff and merge in git:
//
//   MyGame/ProjectSettings/Player.json       game name shown to players, window, version
//   MyGame/ProjectSettings/Network.json      port, tick rate, view distance, interpolation
//   MyGame/ProjectSettings/Prediction.json   client-side prediction of the player's character
//   MyGame/ProjectSettings/Physics.json      gravity, simulation rate, limits
//   MyGame/ProjectSettings/Rendering.json    camera field of view, background colour
//   MyGame/ProjectSettings/Packages.json     enabled engine modules, installed packages
//   MyGame/ProjectSettings/<Other>.json      sections owned by modules (kept as JSON)
//
// A game build gets all sections in one place (game.json -> "settings"), so the server and the
// client use exactly what the project had when it was built.
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Types.h"

namespace me {

struct ServerSettings;
struct ClientSettings;

struct PlayerSettings {
    std::string productName;      // window title / shown to players; empty = project name
    std::string company;
    std::string version = "0.1.0";
    int windowWidth = 1600;
    int windowHeight = 900;
    bool fullscreen = false;
    bool vsync = true;
};

struct NetworkSettings {
    uint16_t port = 7777;
    uint32_t tickRate = 20;              // server simulation + send rate (Hz)
    float interestRadius = 120.0f;       // view distance: entities farther away are not sent
    uint32_t maxClients = 4096;
    uint32_t snapshotBudgetBytes = 1200; // unreliable bytes per client per tick
    float interpolationDelay = 0.1f;     // seconds clients stay behind the server (smoothness vs lag)
};

struct PredictionSettings {
    bool enabled = true;                 // predict the player's own character on the client
    float correctionThreshold = 0.02f;   // m: difference to the server that triggers a correction
    float correctionSmoothing = 12.0f;   // 1/s: how fast corrections are blended in
    float snapDistance = 3.0f;           // m: bigger corrections (teleports) jump immediately
};

struct PhysicsSettings {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    float simulationRate = 60.0f;        // internal collision steps per second
    uint32_t maxBodies = 65536;          // server limit (clients use a quarter)
    float characterPushStrength = 200.0f;  // N: how hard characters push dynamic bodies
};

// How the renderer lights the scene. Only clustered forward exists today; the setting is there
// so other paths (plain forward, deferred) can be added without changing projects.
enum class RenderPath : uint8_t { ClusteredForward };

struct RenderingSettings {
    float fieldOfView = 60.0f;           // degrees (vertical)
    float clearColor[3] = {0.11f, 0.12f, 0.14f};
    RenderPath renderPath = RenderPath::ClusteredForward;
    uint32_t maxLights = 4096;           // point / spot / area lights drawn per frame (nearest first)
};
const char* renderPathName(RenderPath path);  // "clusteredForward" (as saved)

// A package installed into the project (Packages/<id>): C# scripts and content from git,
// a folder or a registry.
struct PackageRef {
    std::string id;
    std::string source;  // "git+https://...#tag", "file:../shared/inventory", "registry:<id>@<version>"
};

struct PackageSettings {
    std::map<std::string, bool> modules;  // engine modules switched on/off (missing = module default)
    std::vector<PackageRef> packages;
    std::string registry;                 // URL of a package index (JSON); empty = none
};

struct ProjectSettings {
    PlayerSettings player;
    NetworkSettings network;
    PredictionSettings prediction;
    PhysicsSettings physics;
    RenderingSettings rendering;
    PackageSettings packages;
    // Sections this version of the engine does not know (module settings): name -> JSON.
    std::map<std::string, nlohmann::json> sections;

    // Loads every section found in `folder` (missing files keep the defaults).
    bool load(const std::filesystem::path& folder, std::string* error = nullptr);
    bool save(const std::filesystem::path& folder, std::string* error = nullptr) const;

    nlohmann::json toJson() const;              // { "Player": {...}, "Network": {...}, ... }
    void fromJson(const nlohmann::json& all);   // missing sections keep their values

    // A module's own section (created empty on first use).
    nlohmann::json& section(const std::string& name) { return sections[name]; }
    const nlohmann::json* findSection(const std::string& name) const;

    // Runtime settings derived from the sections above.
    ServerSettings serverSettings() const;
    ClientSettings clientSettings() const;

    static constexpr const char* kFolder = "ProjectSettings";
};

}  // namespace me
