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
// In the middle is the engine's logo, or what the game puts there (its picture, ScreenLook::picture, or its UI document),
// and then the engine's logo is a small one in a corner. Background, colors and the bar are the loading screen's ScreenLook.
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

class SceneRenderer;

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
        const PackageSet* packages = nullptr;                   // the game's document and texts (null: none)
        std::string note;                                       // a line below the bar ("" none)
        SceneRenderer* renderer = nullptr;                      // the game's pictures (null: none)
        int32_t place = -1;                                     // of its document (LoadingPicture::place)
        bool preview = false;                                   // LoadingPicture::preview
    };
    void draw(const Picture& picture);

private:
    enum class Phase : uint8_t { Off, Up, Leaving };
    enum class Middle : uint8_t { Logo, Picture, Document };

    // The middle can be drawn. False: still on its way. What is missing gives way to the engine's logo.
    bool middleReady(const Picture& picture);
    float leastSeconds() const;

    Phase phase_ = Phase::Off;
    Middle middle_ = Middle::Logo;
    StartScreenSettings settings_;
    LoadingScreen* screen_ = nullptr;
    uint64_t hold_ = 0;
    float dt_ = 0.0f;
    float waited_ = 0.0f;   // s for the game's picture, behind the plain background
    float seen_ = 0.0f;     // s since the first frame that showed the middle
    float left_ = 0.0f;     // s since it began to leave
    float bar_ = 0.0f;      // 0..1: how much of the bar is to be seen
    std::string step_;      // the last text over it: it stays while the bar goes
    bool drawn_ = false;    // the middle was drawn
    bool opened_ = false;   // the background was
    bool revealsLoading_ = false;  // it leaves to the game's own loading screen
};

enum class LogoInk : uint8_t { OnDark, OnLight };
// How long the logo's parts take to come together (drawEngineLogo's `age`).
inline constexpr float kLogoArrives = 0.8f;
// The logo with "Made with" over it, as large as fits into width x height around the middle (cx, cy), over any picture.
// age: s since it began to appear, its parts come one after another; kLogoArrives and later: all of it.
void drawEngineLogo(ImDrawList* draw, float cx, float cy, float width, float height, LogoInk ink, float alpha, float age = kLogoArrives);

}  // namespace me::render
