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
    // Follows InputState::cursorLocked (set by game code): hides the cursor and keeps it in the
    // window, so mouse movement only turns the camera.
    void applyCursor(SDL_Window* window, const InputState& s);
    // Follows InputState::textInput (set by a focused text field, package me.ui): turns the
    // window's text input (and IME) on or off, so typed text arrives in InputState::text.
    void applyTextInput(SDL_Window* window, const InputState& s);
    // The control pressed this frame, as a binding path ("Keyboard/Space", "Mouse/Left",
    // "Gamepad/South"), or "" (the editor's "Listen" when assigning bindings).
    static const char* pressedControl(const SDL_Event& e);

private:
    SDL_Gamepad* gamepad_ = nullptr;
    uint32_t gamepadId_ = 0;
    bool cursorLocked_ = false;
    bool textInput_ = false;
};

}  // namespace me::render
