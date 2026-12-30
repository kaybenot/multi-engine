#pragma once
// Per-project settings (Edit > Project Settings in the editor), stored in the project as one
// JSON file per section, so they are easy to read in a diff and merge in git:
//
//   MyGame/ProjectSettings/Player.json       game name shown to players, window, version (core)
//   MyGame/ProjectSettings/Packages.json     enabled packages, installed packages (core)
//   MyGame/ProjectSettings/<Section>.json    sections owned by packages: Network and Prediction
//                                            (me.netcode), Physics (me.physics), Rendering
//                                            (me.rendering), Database (me.database), ...
//
// A package describes its section as a plain struct and reads it with get<T>():
//
//   struct PhysicsSettings {
//       static constexpr const char* kSection = "Physics";   // file name / key in game.json
//       Vec3 gravity{0, -9.81f, 0};
//       void read(const nlohmann::json& j);   // missing keys keep the defaults; clamp values
//       nlohmann::json write() const;
//   };
//   const PhysicsSettings& physics = settings.get<PhysicsSettings>();
//   PhysicsSettings changed = physics; changed.gravity.y = -20; settings.set(changed);
//
// A game build gets all sections in one place (game.json -> "settings"), so the server and the
// client use exactly what the project had when it was built.
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Only the declarations: most files that include this one never touch a section's JSON. The special members and
// section() are defined in ProjectSettings.cpp; set<T>() needs <nlohmann/json.hpp> where it is used.
#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me {

// Who plays the game and where its server runs (docs/design/singleplayer.md):
//   Multiplayer   a dedicated server + clients; the server's code never reaches players
//   Singleplayer  only a client, which runs the server in its own process (a local server)
//   Both          a client with a local server + a dedicated server
enum class GameType : uint8_t { Multiplayer, Singleplayer, Both };
// What a game client does when it starts: Auto = a local game on the start map (Singleplayer) or a
// connection to the server (Multiplayer, Both); Menu = nothing: it stays offline and the game's
// code decides (C#: Session.StartLocal / Session.Connect).
enum class StartMode : uint8_t { Auto, Menu };
const char* gameTypeName(GameType type);  // "multiplayer", "singleplayer", "both"
bool gameTypeFromName(std::string_view name, GameType& out);
const char* startModeName(StartMode mode);  // "auto", "menu"
bool startModeFromName(std::string_view name, StartMode& out);

// The loading screen of a game (Project Settings > Player > Loading screen, docs/design/loading-screens.md): what it looks
// like, what it waits for, and how much of a frame work cut into pieces (C#: Work.Yield) may take.
// How the engine draws its start screen and its loading screen: the game's own pictures and colors for both.
enum class ScreenMotion : uint8_t { Still, Zoom, Rise, Breathe };  // of the game's picture; it fades in and out with all of them
enum class ScreenProgress : uint8_t { Bar, Edge, Off };            // a bar, a line along the lower edge, nothing
// Sizes are those of a screen 900 pixels high and grow with it.
struct ScreenBarLook {
    ScreenProgress kind = ScreenProgress::Bar;
    float y = 0.82f;                  // where the bar and its captions are, down the screen, 0..1
    float width = 0.26f;              // a part of the screen's width (Bar)
    float thickness = 5.0f;           // pixels
    float rounding = 1.0f;            // of its ends, 0..1 (Bar)
    bool ownColors = false;           // false: ScreenLook::accentColor on a faint line
    uint32_t color = 0x2f6fed;        // 0xRRGGBB
    uint32_t trackColor = 0x262b35;   // of the part that is still to come
};
// The captions of the engine's steps: the game's own words. "" = the engine's, "@key" = a text of the game's translations.
struct ScreenCaptions {
    std::string files, map, models, world, shaders, loading;  // loading: a wait that says nothing about itself
    std::string firstLaunch;                                  // below the bar while the first launch prepares its shaders
};
struct ScreenTextLook {
    bool steps = true;        // what loads now, above the bar
    bool percent = false;     // and how far it is
    bool firstLaunch = true;  // the line below the bar
    uint64_t font = 0;        // a font asset (package me.ui); 0 = the engine's
    float size = 18.0f;       // pixels
    bool ownColor = false;    // false: light or dark, whatever the background needs
    uint32_t color = 0xffffff;
    ScreenCaptions captions;
};
struct ScreenLook {
    uint64_t picture = 0;                 // the game's logo or title in the middle (a texture); 0 = none
    float pictureSize = 0.5f;             // the part of the screen it fills at most, across and down, 0..1
    ScreenMotion motion = ScreenMotion::Zoom;
    uint64_t background = 0;              // a texture that covers the whole screen; 0 = the color alone
    bool backgroundDrift = true;          // it comes slowly closer
    uint32_t backgroundColor = 0x0b0e14;  // 0xRRGGBB; texts and the engine's logo are light on dark colors and dark on light ones
    uint32_t accentColor = 0x2f6fed;      // of the bar and the glow
    float glow = 0.5f;                    // a light in the middle of the plain background, 0..1
    ScreenBarLook bar;
    ScreenTextLook text;
};

struct LoadingScreenSettings {
    ScreenLook look;              // of the engine's picture (no document), and of the start screen
    uint64_t document = 0;        // the game's UI document (.meui) that is the picture; 0 = the engine's plain one
    bool builtIn = true;          // false: the engine draws none, the game's code does (C#: LoadingScreen.IsShown, Progress)
    float fadeIn = 0.2f;          // s; a change of map covers the picture at once
    float fadeOut = 0.4f;         // s
    float longestWait = 30.0f;    // s the engine waits for models, textures and the server's first view; 0 = no limit
    bool pauseLocalGame = true;   // alone in a local game the server stands still until the player sees the new map
    bool shareScreen = true;      // split screen: one picture for the whole window while everybody waits
    float frameMs = 4.0f;         // Work.Yield: ms a frame of a client while the game is visible ...
    float coveredFrameMs = 25.0f;  // ... and behind the screen
    float tickShare = 0.25f;      // Work.Yield on the server: part of a tick, 0..1
    float answerTimeout = 1.0f;   // s the server waits until a player's screen covers the picture before it goes on
    float loadingTimeout = 60.0f;  // s after which a player counts as playing whatever their client says; 0 = never
};

// The first picture of a built game (Project Settings > Player > Start screen, docs/design/start-screen.md): the engine's
// logo, while the game loads behind it. With something of the game's own in the middle (ScreenLook::picture or `document`)
// the logo is a small one in a corner. The engine's license (LICENSE) wants the logo here or in the game's menu.
enum class ScreenCorner : uint8_t { BottomRight, BottomLeft, TopRight, TopLeft };
struct StartScreenSettings {
    bool engineLogo = true;  // false: no start screen, the game shows the logo itself, e.g. in its main menu
    float seconds = 2.0f;    // at least this long, 1 or more; longer while the first launch prepares shaders or the map loads
    float fadeIn = 0.6f;     // s
    float fadeOut = 0.5f;    // s
    uint64_t document = 0;   // the game's UI document (.meui) that is the picture; 0 = the engine draws ScreenLook
    ScreenCorner corner = ScreenCorner::BottomRight;  // of the small logo
    float logoSize = 0.16f;  // width of the small logo, a part of the screen's width, 0.1 or more
};

struct PlayerSettings {
    LoadingScreenSettings loadingScreen;
    StartScreenSettings startScreen;
    std::string productName;      // window title / shown to players; empty = project name
    std::string company;
    std::string version = "0.1.0";
    // The game's picture in builds (a texture asset: .png, .jpg, ...): of its executable, window and taskbar button, and of
    // the browser tab of a web build. The editor makes every size from it (editor/src/GameIcon.h). 0 = the system's own.
    uint64_t icon = 0;
    int windowWidth = 1600;
    int windowHeight = 900;
    bool fullscreen = false;
    bool vsync = true;
    // HDR output on displays that have it (docs/design/hdr-output.md); brightness in nits, 0 = follow the display
    bool hdr = false;             // the player's choice comes before it (C#: DisplaySettings.ApplyHdr)
    float hdrPaperWhite = 0.0f;   // of a white surface in the scene
    float hdrPeak = 0.0f;         // of the brightest highlights
    float hdrUi = 0.0f;           // of the UI's white; 0 = as paper white
    int frameRateLimit = 0;       // at most this many frames per second; 0 = no limit (C#: DisplaySettings.FrameRateLimit)
    // Where game clients keep Prefs (C#): false = the player's user folder (%APPDATA%\Company\Game),
    // true = Saved/ next to the executable (portable games, USB sticks).
    bool prefsInGameFolder = false;
    // Diagnostics in game builds (the editor always has them): the debug HUD (C# DebugHud) and what is
    // built on it, e.g. a performance overlay players open with a key to report a problem with numbers.
    // Off: only a client started with --debug-hud shows it.
    bool debugHudInBuilds = false;
    // The game client's info line in the top-left corner of a game build: the game's name, where it plays and the FPS.
    // Off: only while the player has the debug overlay (F3) open.
    bool infoLineInBuilds = false;
    // The editor's Profiler > Remote may record game builds (client and dedicated server) on this computer:
    // HTTP on remoteProfilerPort with a token printed at start. Off: only with --remote-profiler.
    bool remoteProfiler = false;
    int remoteProfilerPort = 7790;
    // Game builds pack their content (Content/, its Audio/ and the client's shaders/) into content packages, .mepak
    // files compressed with zstd (me/core/ContentPackage.h). Off: loose files, as in the project.
    bool packContent = true;
    // zstd level of the packages: 1 (fast builds) .. 19 (smallest files); games unpack every level equally fast.
    int contentCompression = 9;
    // Web builds: also a build of the engine with threads, which the page uses when its web server sends the headers
    // browsers ask for (COOP, COEP); without them it plays the build without threads.
    bool webThreads = false;
    GameType gameType = GameType::Multiplayer;  // existing projects stay networked games
    StartMode startMode = StartMode::Auto;
    // Host co-op in a singleplayer game: the player may open their local game to friends (C# Session.OpenToNetwork),
    // and friends join it with Session.Connect. A game of type both always may; a multiplayer game has no local game.
    bool hostCoop = false;
    // Play mode in the editor (F5) only: unset = startMode. E.g. builds open the game's main menu (menu) while
    // F5 puts every test client into the game at once (auto).
    bool playStartModeSet = false;
    StartMode playStartMode = StartMode::Auto;
    StartMode playModeStart() const { return playStartModeSet ? playStartMode : startMode; }

    // The game client can run the server itself (a local game).
    bool hasLocalServer() const { return gameType != GameType::Multiplayer; }
    // The game has a dedicated server (its own build folder).
    bool hasDedicatedServer() const { return gameType != GameType::Singleplayer; }
    // A player may open their local game to friends (host co-op): type both, or singleplayer with hostCoop.
    bool allowsHostCoop() const { return gameType == GameType::Both || (gameType == GameType::Singleplayer && hostCoop); }
    // The game client plays on servers over the network: a dedicated server, or a friend's game (host co-op).
    bool connectsOverNetwork() const { return gameType != GameType::Singleplayer || hostCoop; }
};

// A package installed into the project (Packages/<id>) from git, a folder or a registry.
struct PackageRef {
    std::string id;
    std::string source;     // "git+https://...#tag", "file:../shared/inventory", "registry:<id>@<version>"
    std::string publicKey;  // "ed25519:...": the key it was installed signed with (updates must use it too)
};

struct PackageSettings {
    std::map<std::string, bool> enabled;  // packages switched on/off (missing = the package's default)
    std::vector<PackageRef> installed;    // project packages and where they come from
    std::string registry;                 // URL of a package index (JSON); empty = the engine's public registry
    bool requireSigned = false;           // project packages load native code only when signed
};

struct ProjectSettings {
    PlayerSettings player;
    PackageSettings packages;
    // Every other section, as JSON (name -> content). Packages read theirs with get<T>().
    std::map<std::string, nlohmann::json> sections;

    ProjectSettings();
    ~ProjectSettings();
    // Copies never share parsed sections (each keeps its own, see get()).
    ProjectSettings(const ProjectSettings& o);
    ProjectSettings& operator=(const ProjectSettings& o);

    // Loads every section found in `folder` (missing files keep the defaults).
    bool load(const std::filesystem::path& folder, std::string* error = nullptr);
    bool save(const std::filesystem::path& folder, std::string* error = nullptr) const;

    nlohmann::json toJson() const;              // { "Player": {...}, "Network": {...}, ... }
    void fromJson(const nlohmann::json& all);   // missing sections keep their values

    // A section as JSON (created empty on first use). Changing it through this reference is
    // seen by get<T>() too.
    nlohmann::json& section(const std::string& name);
    // A section is a file of its name in ProjectSettings/: no folders, nothing a file system refuses.
    static bool validSectionName(std::string_view name);
    const nlohmann::json* findSection(const std::string& name) const;

    // A package's typed section (see the top of this file). Parsed on first use and again after
    // the section changed; defaults when the project has not saved it yet. The reference stays
    // valid as long as these settings exist (it is updated in place).
    template <class T>
    const T& get() const {
        Cached& c = cache_[T::kSection];
        if (!c.value) c.value = std::make_shared<T>();
        T& value = *static_cast<T*>(c.value.get());
        if (c.stale) {
            T fresh;
            if (const nlohmann::json* j = findSection(T::kSection)) fresh.read(*j);
            value = std::move(fresh);
            c.stale = false;
        }
        return value;
    }
    template <class T>
    void set(const T& value) {
        sections[T::kSection] = value.write();
        markChanged(T::kSection);  // read back (and validated) on the next get()
    }

    static constexpr const char* kFolder = "ProjectSettings";

private:
    struct Cached {
        std::shared_ptr<void> value;
        bool stale = true;
    };
    void markChanged(const std::string& name) {
        auto it = cache_.find(name);
        if (it != cache_.end()) it->second.stale = true;
    }
    void markAllChanged() {
        for (auto& [name, c] : cache_) c.stale = true;
    }
    mutable std::map<std::string, Cached> cache_;
};

// Adds to a settings section what it lacks of `wanted` and changes nothing that is there: keys of objects, elements of lists
// (an object with a "name" goes into the one of the same name). What a package's sample needs is put into a project this way.
void addMissingSettings(nlohmann::json& section, const nlohmann::json& wanted);

}  // namespace me
