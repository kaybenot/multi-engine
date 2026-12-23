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
// Input.h). Every connected gamepad gets a slot of InputState::gamepads (the lowest free one, kept while it stays
// connected: slot i is local player i's gamepad); the single gamepad fields are all of them together. Sticks and
// triggers are read every frame. Fingers on a touch screen go into InputState::touches (SDL also turns the first
// finger into the mouse, so UI and mouse bindings work with touch; touchpads are not touch screens).
#include <cstdint>
#include <vector>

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
    // times the framebuffer scale), the view's size, the gamepads' sticks and triggers, and the touches in the
    // view's units.
    void update(InputState& s, float cursorX, float cursorY, float viewWidth, float viewHeight);
    // Where the view is in the window, as parts of the window's size (touch events come in those): the game client's
    // view is the whole window (the default), the editor's Game view a part of it.
    void setTouchArea(float x, float y, float width, float height) {
        touchArea_[0] = x;
        touchArea_[1] = y;
        touchArea_[2] = width;
        touchArea_[3] = height;
    }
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
    // Runs the gamepads' motors as the game asked this frame (InputState::Gamepad::rumble); without focus they rest.
    // Call after the game code and before InputState::endFrame.
    void applyRumble(const InputState& s);
    // The control pressed this frame, as a binding path ("Keyboard/Space", "Mouse/Left",
    // "Gamepad/South"), or "" (the editor's "Listen" when assigning bindings).
    static const char* pressedControl(const SDL_Event& e);

private:
    struct Pad {
        SDL_Gamepad* pad = nullptr;
        uint32_t id = 0;
        uint32_t features = 0;                   // InputGamepadFeature bits
        uint16_t rumble[kRumbleMotorCount] = {};  // what the motors run at
        uint64_t rumbleSent[2] = {0, 0};         // when SDL was told (SDL_GetTicks)
    };
    struct Finger {
        uint64_t finger = 0;      // SDL_FingerID
        uint32_t id = 0;          // InputState::Touch::id
        uint32_t phase = 0;       // InputTouchPhase bits since the last update()
        float x = 0.0f, y = 0.0f; // parts of the window
        float dx = 0.0f, dy = 0.0f;
        float pressure = 1.0f;
    };
    void openGamepad(uint32_t id, InputState& s);
    void closeGamepad(int slot, InputState& s);
    Finger* finger(uint64_t finger);

    Pad pads_[InputState::kMaxGamepads];
    std::vector<Finger> fingers_;
    uint32_t nextTouchId_ = 1;
    float touchArea_[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    int cursorMode_ = kCursorFree;      // what applyCursor set last
    int confined_[4] = {0, 0, 0, 0};    // the rectangle the cursor is confined to (x, y, w, h); w = 0: none
    bool textInput_ = false;
    bool started_ = false;              // the first update() told which device a phone's player has
};

}  // namespace me::render
