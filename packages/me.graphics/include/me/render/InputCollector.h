#pragma once
// Turns SDL events into a me::InputState: the game client's window and the editor's Game view.
//
//   InputCollector collector;
//   app.pollEvents([&](const SDL_Event& e) { collector.handleEvent(e, input); });
//   collector.update(input, x, y, width, height);   // once per frame, before the game code runs
//   ... game code ...
//   input.endFrame();
//
// Keys are SDL scancodes (physical positions), mouse buttons and gamepad buttons are bits (see
// Input.h). The gamepad is the one used last; sticks and triggers are read every frame.
#include <cstdint>

#include "me/core/Input.h"

union SDL_Event;
struct SDL_Gamepad;
struct SDL_Rect;
struct SDL_Window;

namespace me::render {

class InputCollector {
public:
    InputCollector() = default;
    ~InputCollector();
    InputCollector(const InputCollector&) = delete;
    InputCollector& operator=(const InputCollector&) = delete;

    // Keys, buttons, wheel, mouse motion, gamepads coming and going. Focus is not changed here
    // (the owner decides what has focus: the whole window, or a view inside the editor).
    void handleEvent(const SDL_Event& e, InputState& s);
    // Once per frame: the cursor relative to the view (window pixels, e.g. ImGui coordinates
    // times the framebuffer scale), the view's size and the gamepad's sticks and triggers.
    void update(InputState& s, float cursorX, float cursorY, float viewWidth, float viewHeight);
    // Follows InputState::cursorMode (set by game code) while the view has focus; without focus the
    // cursor is free. Locked: the cursor is hidden and held, so mouse movement only turns the camera;
    // when the lock ends it comes back in the middle of the view. Confined: it cannot leave the view.
    // `view`: the part of the window the game is drawn in, in window coordinates (the editor's Game
    // view); null = the whole window.
    void applyCursor(SDL_Window* window, const InputState& s, const SDL_Rect* view = nullptr);
    // True while the cursor is hidden and held for the game (the last applyCursor).
    bool cursorLocked() const { return cursorMode_ == kCursorLocked; }
    // Follows InputState::textInput (set by a focused text field, package me.ui): turns the
    // window's text input (and IME) on or off, so typed text arrives in InputState::text.
    void applyTextInput(SDL_Window* window, const InputState& s);
    // The control pressed this frame, as a binding path ("Keyboard/Space", "Mouse/Left",
    // "Gamepad/South"), or "" (the editor's "Listen" when assigning bindings).
    static const char* pressedControl(const SDL_Event& e);

private:
    SDL_Gamepad* gamepad_ = nullptr;
    uint32_t gamepadId_ = 0;
    int cursorMode_ = kCursorFree;      // what applyCursor set last
    int confined_[4] = {0, 0, 0, 0};    // the rectangle the cursor is confined to (x, y, w, h); w = 0: none
    bool textInput_ = false;
};

}  // namespace me::render
