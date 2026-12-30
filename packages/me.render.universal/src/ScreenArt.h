#pragma once
// What the start screen (StartScreen.cpp) and the engine's loading screen (LoadingPicture.cpp) are made of: the game's
// background and picture, the bar with its texts (me::ScreenLook). Everything is laid out in parts of the area it gets, so
// the small preview in Project Settings looks like the game.
#include <cstdint>
#include <string>

#include <imgui.h>

#include "me/runtime/ProjectSettings.h"

namespace me {
class PackageSet;
}

namespace me::render {

class SceneRenderer;

struct ScreenArea {
    ImDrawList* draw = nullptr;
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;  // ImGui coordinates
    SceneRenderer* renderer = nullptr;                      // the pictures; null: none
    bool preview = false;                                   // everything keeps its proportions, also what is too small to read then
};

// 0..1 in, 0..1 out, slow at both ends.
float smoothStep(float t);
ImU32 screenColor(uint32_t rgb, float alpha);
// Dark texts and the logo for light backgrounds.
bool lightBackground(const ScreenLook& look);
// Everything added to the list since `first` (VtxBuffer.Size back then) shows with this opacity.
void fadeDrawn(ImDrawList& draw, int first, float alpha);

enum class PictureState : uint8_t { None, Loading, Ready };  // None: not set, or its file is missing
PictureState pictureState(SceneRenderer* renderer, uint64_t texture);

// `time`: s since the screen came up. scrimAbove: something is written near the upper edge too.
void drawScreenBackground(const ScreenArea& area, const ScreenLook& look, double time, bool scrimAbove = false);
// The game's picture around the middle (cy: a part of the height). Nothing while it loads.
void drawScreenPicture(const ScreenArea& area, const ScreenLook& look, double time, float cy);
struct ScreenBar {
    std::string step, note;   // above and below the bar
    float progress = 0.0f;    // 0..1
    bool busy = false;        // nobody knows how long: a light runs along the bar
    double time = 0.0;
    ImFont* font = nullptr;   // of the texts; null: the UI's
};
// The font asset the game chose for them; null: none, or no package knows it.
ImFont* captionFont(const PackageSet* packages, const ScreenTextLook& look);
void drawScreenBar(const ScreenArea& area, const ScreenLook& look, const ScreenBar& bar);

}  // namespace me::render
