#pragma once
// The first picture of a built game: "Made with Multi Engine", while the game loads behind it (Project Settings > Player >
// Start screen, docs/design/start-screen.md). The game client draws it over everything else.
//
//   StartScreen start;
//   start.begin(settings, *session.loadingScreen());    // before the session starts
//   per frame:
//     start.update(dt);                                  // before the session's update
//     frame.drawLoadingScreens(area without `draw` while start.covers());
//     start.draw({...});
//
// While it is up it holds the player's loading screen, so the game waits as behind any other one: its input actions read as
// released, a local game's world stands still, and LoadingScreenHidden comes when the player sees the game.
//
// It leaves when it was seen long enough. What still loads then goes on behind the game's own loading screen, or here, with
// the bar, when the game has none.
#include <cstdint>
#include <string>

#include "me/runtime/ProjectSettings.h"

struct ImDrawList;

namespace me {
class LoadingScreen;
class PackageSet;
}

namespace me::render {

class StartScreen {
public:
    ~StartScreen() { end(); }
    // Nothing without StartScreenSettings::engineLogo. `screen` has to outlive this, or end() comes before.
    void begin(const StartScreenSettings& settings, LoadingScreen& screen);
    void update(float dt);
    void end();  // at once

    bool shown() const { return phase_ != Phase::Off; }
    // Nothing else is to be seen: loading screens below need no picture.
    bool covers() const { return phase_ == Phase::Up || (phase_ == Phase::Leaving && !revealsLoading_); }

    struct Picture {
        ImDrawList* draw = nullptr;
        float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;  // ImGui coordinates
        const PackageSet* packages = nullptr;                   // translate the game's own texts (null: none)
        std::string note;                                       // a line below the bar ("" none)
    };
    void draw(const Picture& picture);

private:
    enum class Phase : uint8_t { Off, Up, Leaving };

    Phase phase_ = Phase::Off;
    LoadingScreen* screen_ = nullptr;
    uint64_t hold_ = 0;
    float seconds_ = 0.0f;  // how long it stays at least
    float seen_ = 0.0f;     // s since the first frame that showed it
    float left_ = 0.0f;     // s since it began to leave
    bool drawn_ = false;
    bool revealsLoading_ = false;  // it leaves to the game's own loading screen
};

// The logo with "Made with" over it, as large as fits into width x height around the middle (cx, cy). ink: 1 = its colors,
// 0 = the color of the background (0xRRGGBB) it is drawn on. The background has to be plain: it is seen in the letters' holes.
void drawEngineLogo(ImDrawList* draw, float cx, float cy, float width, float height, uint32_t background, float ink, float alpha);

}  // namespace me::render
