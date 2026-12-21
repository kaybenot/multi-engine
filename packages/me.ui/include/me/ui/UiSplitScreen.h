#pragma once
// The game's UI on a split screen (package me.ui), without a world or ImGui so the tests can run it:
//
//   - which part of the screen a document is drawn in (UiDocument::camera, the cameras on the screen this frame);
//   - menu navigation per local player: the keyboard and every gamepad for documents of any player, gamepad slot i
//     (InputState::gamepads) for documents of local player i (UiDocument::player; player 0 also gets the keyboard),
//     and what the UI used taken out of the client's input, so the game does not see it.
#include <cstdint>
#include <span>
#include <vector>

#include "me/core/Input.h"

namespace me::ui {

// A camera on the screen this frame and its part of it (0..1 from the top-left corner).
struct UiScreenPart {
    uint32_t camera = 0;
    float x = 0.0f, y = 0.0f, width = 1.0f, height = 1.0f;
};

// The parts a document is drawn in, as indices into `parts` (the full-screen camera first, then the smaller parts in
// drawing order), or -1 for the whole view:
//   - a document with a camera: that camera's part (none while the camera does not draw: a player not yet joined);
//     with no cameras at all (nothing draws, previews), the whole view;
//   - a world-space document without one: the whole view with the screen's camera, or every part when only parts
//     draw (each player sees the plates through their camera);
//   - a screen-space document without one: the whole view.
void uiDocumentParts(uint32_t camera, bool worldSpace, std::span<const UiScreenPart> parts, std::vector<int>& out);

// Navigation input per document: read once a frame, asked by each document from the top one down.
class UiNavigation {
public:
    struct Nav {
        bool up = false, down = false, left = false, right = false, submit = false, cancel = false;
        bool any() const { return up || down || left || right || submit || cancel; }
    };
    // The frame's presses: arrow keys, Enter / Space / Escape (when keys count), every gamepad's d-pad and left stick
    // (crossing half way, repeating while held), South and East.
    void read(const InputState& in, float dt, bool keysIn);
    // What a document of `player` (-1: any) gets: what no document above it used.
    Nav forPlayer(int player) const;
    // That document used its navigation: documents below it do not get those presses.
    void used(int player);
    // Takes the used presses out of the client's input (the game does not see them).
    void apply(InputState& in) const;

private:
    static constexpr int kSources = 1 + InputState::kMaxGamepads;  // [0] every gamepad together, [1 + i] slot i
    static int source(int player) { return player < 0 ? 0 : player < InputState::kMaxGamepads ? 1 + player : -1; }
    Nav keys_;
    Nav pads_[kSources];
    bool keysTaken_ = false;
    bool padsTaken_[kSources] = {};
    // sticks last frame (navigation on edges, repeats while held)
    float stickX_[kSources] = {}, stickY_[kSources] = {};
    float repeat_[kSources] = {};
};

}  // namespace me::ui
