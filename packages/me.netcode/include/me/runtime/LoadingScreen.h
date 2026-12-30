#pragma once
// The loading screen of one person at this computer (docs/design/loading-screens.md): it is up while somebody holds it. A
// hold is a reason to wait with a text and a progress. The engine takes holds for a change of map (LoadingStage), the game's
// code on the client (C#: LoadingScreen.Run / Show) and on the server (Net.LoadingScreen) takes its own; when the last one
// is released and what the camera sees is loaded, the screen goes.
//
//   LoadingScreen& screen = client.loadingScreen();
//   const uint64_t hold = screen.hold(LoadingScreen::Owner::Game, "@loading.city");
//   screen.setProgress(hold, 0.5f);
//   screen.release(hold);
//
// This class is the state. Whoever shows the client's picture draws it (render::ClientFrame in the game client and the
// editor's Game view: with the game's UI document, else a plain picture) and says so every frame with present(). A client
// whose picture nobody shows (a test, another test client of the editor) never waits for a screen to cover anything.
//
// Program order of a frame: update(dt) once, then the game's code, then the drawing side: present(), the picture, drawn().
//
// Main thread only. It outlives the client's world: the session keeps one per person (GameSession, PlaySession), so the
// screen stays while a menu's client is replaced by a game's.
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "me/runtime/ProjectSettings.h"

namespace me {

// The engine's own steps of a change of map, in the order they are named on the screen.
enum class LoadingStage : uint8_t { Files, Scenes, Models, View, Shaders, Count };

// A value game code gave the document (C#: LoadingScreen.SetVar), read there as $name.
struct LoadingVar {
    enum class Kind : uint8_t { Text, Number, Bool } kind = Kind::Text;
    std::string text;
    double number = 0.0;  // Bool: 0 or 1
    bool operator==(const LoadingVar&) const = default;
};

class LoadingScreen {
public:
    // Who took a hold: a game's end with its world (or a hot reload), the server's with the connection or the map.
    enum class Owner : uint8_t { Engine, Game, Server };

    void setSettings(const LoadingScreenSettings& settings) { settings_ = settings; }
    const LoadingScreenSettings& settings() const { return settings_; }

    // ---- holds
    // text: what happens now ("@key" is translated by the game's texts); "" keeps the last one's.
    uint64_t hold(Owner owner, std::string text = {});
    // 0..1; a hold that never says anything counts as "nobody knows how long" (busy()).
    void setProgress(uint64_t hold, float progress);
    void setText(uint64_t hold, std::string text);
    void release(uint64_t hold);
    void releaseAll(Owner owner);
    bool holds(uint64_t hold) const;
    bool heldBy(Owner owner) const;  // (Engine: also a stage of a change of map)

    // ---- a change of map
    // Covers the picture at once and starts the engine's stages. Again for the same map while it still loads: goes on.
    void beginMap(const std::string& map);
    // How far a stage is (1: done). Never goes back. Nothing without beginMap().
    void stage(LoadingStage stage, float progress);
    bool waitsFor(LoadingStage stage) const { return mapping_ && stages_[static_cast<size_t>(stage)] < 1.0f; }
    bool changingMap() const { return mapping_; }
    // The change of map will not happen (the connection closed).
    void cancelMap();
    const std::string& map() const { return map_; }  // "" without a change of map

    // ---- time
    void update(float dt);
    double time() const { return time_; }

    // ---- what there is to see
    // Up in any way: held, waiting for the view, fading.
    bool shown() const { return phase_ != Phase::Hidden; }
    // The player does not see the game: the picture is (or is about to be) behind the screen. False from the moment it
    // starts to fade out.
    bool covers() const { return phase_ == Phase::Up || phase_ == Phase::Settling; }
    // The screen covers the whole picture, and a frame with it was drawn: work that stops the picture may start.
    // True without a screen that anybody draws.
    bool covered() const { return covers() && (alpha_ >= 1.0f || !settings_.builtIn) && (drawn_ || !presented()); }
    // Every hold is released and the engine waits until the camera's surroundings are loaded.
    bool settling() const { return phase_ == Phase::Settling; }
    float alpha() const { return alpha_; }
    float progress() const { return progress_; }  // never goes back while the screen is up
    float easedProgress() const { return eased_; }  // the same for a bar: it runs after progress() instead of jumping
    double upFor() const { return time_ - upSince_; }  // s since the screen came up
    bool busy() const { return busy_; }           // the step does not know how far it is
    const std::string& step() const { return step_; }
    uint64_t document() const { return mapDocument_ ? mapDocument_ : settings_.document; }
    // The document of the map being loaded (MapDefinition::loadingScreen; 0: the project's).
    void setMapDocument(uint64_t document) { mapDocument_ = document; }
    void setVar(const std::string& name, LoadingVar value) { vars_[name] = std::move(value); }
    const std::map<std::string, LoadingVar>& vars() const { return vars_; }

    // ---- the side that draws
    // Every frame before the picture: somebody shows this client. Without it for a while the screen counts as undrawn.
    void present() { presented_ = kPresentedUpdates; }
    bool presented() const { return presented_ > 0; }
    void drawn() { drawn_ = drawn_ || (covers() && (alpha_ >= 1.0f || !settings_.builtIn)); }
    // The view was drawn behind the screen while it settles: how many things it still waits for. missing: their names for
    // the log, asked for only when the longest wait has passed.
    void viewWaits(size_t things, const std::function<std::string()>& missing = nullptr);
    // True once when only the view is waited for: its picture starts over behind the screen (no history of the old place).
    bool takeCut() { return std::exchange(cut_, false); }

    // ---- input
    // A key, button or finger went down this frame while the screen covered the picture (the game's actions do not see it).
    void setAnyKey(bool pressed) { anyKey_ = pressed; }
    bool anyKey() const { return anyKey_; }

private:
    enum class Phase : uint8_t { Hidden, Up, Settling, FadingOut };
    struct Hold {
        uint64_t id = 0;
        Owner owner = Owner::Game;
        std::string text;
        float progress = -1.0f;  // < 0: it has not said
        double since = 0.0;
        bool named = false;      // the log has named it
    };
    static constexpr int kPresentedUpdates = 10;

    Hold* find(uint64_t hold);
    bool stagesDone() const;
    void rise(bool atOnce);
    void measure();
    void nameLongWaits();

    LoadingScreenSettings settings_;
    std::vector<Hold> holds_;
    uint64_t nextId_ = 1;
    bool mapping_ = false;
    std::string map_;
    std::array<float, static_cast<size_t>(LoadingStage::Count)> stages_{};
    double mapSince_ = 0.0;
    bool late_ = false;  // the engine's own waits took longestWait
    uint64_t mapDocument_ = 0;
    // the shares of the holds that came and went since the screen is up
    float doneWeight_ = 0.0f;
    Phase phase_ = Phase::Hidden;
    float alpha_ = 0.0f, progress_ = 0.0f, eased_ = 0.0f;
    double upSince_ = 0.0;
    bool busy_ = false;
    std::string step_;
    double time_ = 0.0, settlingSince_ = 0.0;
    int quietViews_ = 0;        // pictures in a row that waited for nothing
    size_t viewThings_ = 0, viewMost_ = 0;
    int presented_ = 0;
    bool drawn_ = false, cut_ = false, anyKey_ = false;
    std::map<std::string, LoadingVar> vars_;
};

// The lowest of what several people's screens say, for one picture that covers all of them.
const LoadingScreen* slowestLoadingScreen(const std::vector<const LoadingScreen*>& screens);

}  // namespace me
