#include "me/render/InputCollector.h"

#include <algorithm>

#include <SDL3/SDL.h>

#include "me/core/InputControls.h"

namespace me::render {

namespace {

int mouseBit(uint8_t button) {
    switch (button) {
        case SDL_BUTTON_LEFT: return kMouseLeft;
        case SDL_BUTTON_RIGHT: return kMouseRight;
        case SDL_BUTTON_MIDDLE: return kMouseMiddle;
        case SDL_BUTTON_X1: return kMouseBack;
        case SDL_BUTTON_X2: return kMouseForward;
        default: return -1;
    }
}

float axisValue(SDL_Gamepad* pad, SDL_GamepadAxis axis) {
    return std::clamp(static_cast<float>(SDL_GetGamepadAxis(pad, axis)) / 32767.0f, -1.0f, 1.0f);
}

}  // namespace

InputCollector::~InputCollector() {
    if (gamepad_) SDL_CloseGamepad(gamepad_);
}

void InputCollector::handleEvent(const SDL_Event& e, InputState& s) {
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.scancode < InputState::kKeyCount && !e.key.repeat) {
                s.pressed[e.key.scancode] = 1;
                s.keys[e.key.scancode] = 1;
            } else if (e.key.repeat) {
                s.addRepeat(static_cast<int>(e.key.scancode));
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (s.textInput) s.addText(e.text.text);
            break;
        case SDL_EVENT_KEY_UP:
            if (e.key.scancode < InputState::kKeyCount && s.keys[e.key.scancode]) {
                s.keys[e.key.scancode] = 0;
                s.released[e.key.scancode] = 1;
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            s.mouseDeltaX += e.motion.xrel;
            s.mouseDeltaY += e.motion.yrel;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const int bit = mouseBit(e.button.button);
            if (bit < 0) break;
            s.mouseButton(bit, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            s.wheel += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
            s.wheelX += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.x : e.wheel.x;
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (!gamepad_) {
                gamepad_ = SDL_OpenGamepad(e.gdevice.which);
                gamepadId_ = gamepad_ ? e.gdevice.which : 0;
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (gamepad_ && e.gdevice.which == gamepadId_) {
                SDL_CloseGamepad(gamepad_);
                gamepad_ = nullptr;
                gamepadId_ = 0;
                s.gamepadReleased |= s.gamepadButtons;
                s.gamepadButtons = 0;
                for (float& a : s.gamepadAxes) a = 0.0f;
                // another one that is still plugged in takes over
                int count = 0;
                if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
                    for (int i = 0; i < count && !gamepad_; ++i)
                        if (ids[i] != e.gdevice.which && (gamepad_ = SDL_OpenGamepad(ids[i]))) gamepadId_ = ids[i];
                    SDL_free(ids);
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            if (e.gbutton.button >= kGamepadButtonCount) break;
            if (e.gbutton.which != gamepadId_) {  // the gamepad used last is the one that plays
                if (SDL_Gamepad* other = SDL_GetGamepadFromID(e.gbutton.which)) {
                    gamepad_ = other;
                    gamepadId_ = e.gbutton.which;
                }
            }
            const uint32_t bit = 1u << e.gbutton.button;
            if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                s.gamepadButtons |= bit;
                s.gamepadPressed |= bit;
            } else if (s.gamepadButtons & bit) {
                s.gamepadButtons &= ~bit;
                s.gamepadReleased |= bit;
            }
            break;
        }
        default: break;
    }
}

void InputCollector::update(InputState& s, float cursorX, float cursorY, float viewWidth, float viewHeight) {
    s.mouseX = cursorX;
    s.mouseY = cursorY;
    s.viewWidth = viewWidth;
    s.viewHeight = viewHeight;
    s.gamepadConnected = gamepad_ ? 1 : 0;
    if (!gamepad_ || !s.focused) return;
    s.gamepadAxes[kGamepadLeftX] = axisValue(gamepad_, SDL_GAMEPAD_AXIS_LEFTX);
    s.gamepadAxes[kGamepadLeftY] = -axisValue(gamepad_, SDL_GAMEPAD_AXIS_LEFTY);  // SDL: + is down
    s.gamepadAxes[kGamepadRightX] = axisValue(gamepad_, SDL_GAMEPAD_AXIS_RIGHTX);
    s.gamepadAxes[kGamepadRightY] = -axisValue(gamepad_, SDL_GAMEPAD_AXIS_RIGHTY);
    s.gamepadAxes[kGamepadLeftTrigger] = std::max(0.0f, axisValue(gamepad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    s.gamepadAxes[kGamepadRightTrigger] = std::max(0.0f, axisValue(gamepad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
}

void InputCollector::applyCursor(SDL_Window* window, const InputState& s, const SDL_Rect* view) {
    if (!window) return;
    int mode = s.focused != 0 ? s.cursorMode : kCursorFree;
    if (mode != kCursorLocked && mode != kCursorConfined) mode = kCursorFree;
    SDL_Rect rect{0, 0, 0, 0};
    if (view) rect = *view;
    else SDL_GetWindowSize(window, &rect.w, &rect.h);

    if (mode != cursorMode_) {
        const bool wasLocked = cursorMode_ == kCursorLocked;
        cursorMode_ = mode;
        if (wasLocked != (mode == kCursorLocked)) {
            SDL_SetWindowRelativeMouseMode(window, mode == kCursorLocked);
            // The lock ended: SDL shows the cursor where the hidden one drifted to. It comes back in the
            // middle of the view instead; never while another application has the keyboard (its cursor).
            if (wasLocked && rect.w > 0 && rect.h > 0 && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS))
                SDL_WarpMouseInWindow(window, static_cast<float>(rect.x) + static_cast<float>(rect.w) * 0.5f,
                                      static_cast<float>(rect.y) + static_cast<float>(rect.h) * 0.5f);
        }
        if (mode != kCursorConfined && confined_[2] > 0) {
            SDL_SetWindowMouseRect(window, nullptr);
            confined_[2] = 0;
        }
    }
    // confined: the view may move or change size (the window resized, the editor's panels dragged)
    if (mode == kCursorConfined && rect.w > 0 && rect.h > 0 &&
        (rect.x != confined_[0] || rect.y != confined_[1] || rect.w != confined_[2] || rect.h != confined_[3])) {
        SDL_SetWindowMouseRect(window, &rect);
        confined_[0] = rect.x;
        confined_[1] = rect.y;
        confined_[2] = rect.w;
        confined_[3] = rect.h;
    }
}

void InputCollector::applyTextInput(SDL_Window* window, const InputState& s) {
    const bool on = s.textInput != 0 && s.focused != 0;
    if (on == textInput_ || !window) return;
    textInput_ = on;
    if (on) SDL_StartTextInput(window);
    else SDL_StopTextInput(window);
}

const char* InputCollector::pressedControl(const SDL_Event& e) {
    const InputControlInfo* c = nullptr;
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) c = keyboardControl(e.key.scancode);
    else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && mouseBit(e.button.button) >= 0)
        c = mouseButtonControl(static_cast<uint32_t>(mouseBit(e.button.button)));
    else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) c = gamepadButtonControl(e.gbutton.button);
    else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e.gaxis.value > 24000 || e.gaxis.value < -24000)) {
        switch (e.gaxis.axis) {
            case SDL_GAMEPAD_AXIS_LEFTX:
            case SDL_GAMEPAD_AXIS_LEFTY: c = findInputControl("Gamepad/LeftStick"); break;
            case SDL_GAMEPAD_AXIS_RIGHTX:
            case SDL_GAMEPAD_AXIS_RIGHTY: c = findInputControl("Gamepad/RightStick"); break;
            case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: c = findInputControl("Gamepad/LeftTrigger"); break;
            case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: c = findInputControl("Gamepad/RightTrigger"); break;
            default: break;
        }
    }
    return c ? c->path : "";
}

}  // namespace me::render
