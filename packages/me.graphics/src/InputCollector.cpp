#include "me/render/InputCollector.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <SDL3/SDL.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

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
    for (Pad& p : pads_)
        if (p.pad) SDL_CloseGamepad(p.pad);
}

namespace {

int32_t gamepadType(SDL_Gamepad* pad) {
    switch (SDL_GetGamepadType(pad)) {
        case SDL_GAMEPAD_TYPE_STANDARD:
        case SDL_GAMEPAD_TYPE_STEAM: return kGamepadTypeStandard;
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE: return kGamepadTypeXbox;
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return kGamepadTypePlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        case SDL_GAMEPAD_TYPE_GAMECUBE: return kGamepadTypeNintendo;
        default: return kGamepadTypeUnknown;
    }
}

uint32_t gamepadFeatures(SDL_Gamepad* pad) {
    const SDL_PropertiesID props = SDL_GetGamepadProperties(pad);
    return (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false) ? kGamepadHasRumble : 0u) |
           (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false) ? kGamepadHasTriggerRumble : 0u);
}

// A phone or tablet: its player starts with touch, before the first finger comes down (on-screen controls show at once).
bool touchFirst() {
#ifdef __EMSCRIPTEN__
    return MAIN_THREAD_EM_ASM_INT({ return (navigator.maxTouchPoints > 0 && window.matchMedia && window.matchMedia("(pointer: coarse)").matches) ? 1 : 0; }) != 0;
#elif defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    return true;
#else
    return false;
#endif
}

// How long SDL runs the motors without hearing from us, and how often it does: a game that hangs stops rumbling.
constexpr uint32_t kRumbleHoldMs = 1000, kRumbleRefreshMs = 400;

}  // namespace

void InputCollector::openGamepad(uint32_t id, InputState& s) {
    for (const Pad& p : pads_)
        if (p.pad && p.id == id) return;  // already has a slot
    for (int i = 0; i < InputState::kMaxGamepads; ++i) {
        if (pads_[i].pad) continue;
        SDL_Gamepad* pad = SDL_OpenGamepad(id);
        if (!pad) return;
        pads_[i] = Pad{};
        pads_[i].pad = pad;
        pads_[i].id = id;
        pads_[i].features = gamepadFeatures(pad);
        InputState::Gamepad& g = s.gamepads[i];
        g = InputState::Gamepad{};
        g.connected = 1;
        g.type = gamepadType(pad);
        g.id = id;
        g.features = pads_[i].features;
        return;
    }
    // every slot is taken: it gets one when another gamepad goes
}

void InputCollector::closeGamepad(int slot, InputState& s) {
    Pad& p = pads_[slot];
    if (p.pad) SDL_CloseGamepad(p.pad);
    p = Pad{};
    InputState::Gamepad& g = s.gamepads[slot];
    const uint32_t held = g.buttons;
    g = InputState::Gamepad{};
    g.released = held;  // what was held goes up (no stuck buttons)
}

InputCollector::Finger* InputCollector::finger(uint64_t id) {
    for (Finger& f : fingers_)
        if (f.finger == id && !(f.phase & kTouchEnded)) return &f;
    return nullptr;
}

void InputCollector::handleEvent(const SDL_Event& e, InputState& s) {
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.scancode < InputState::kKeyCount && !e.key.repeat) {
                s.pressed[e.key.scancode] = 1;
                s.keys[e.key.scancode] = 1;
                s.usedDevice(kDeviceKeyboardMouse);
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
            if (e.button.which != SDL_TOUCH_MOUSEID) s.usedDevice(kDeviceKeyboardMouse);  // (a finger also clicks the mouse)
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (e.wheel.which != SDL_TOUCH_MOUSEID) s.usedDevice(kDeviceKeyboardMouse);
            s.wheel += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
            s.wheelX += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.x : e.wheel.x;
            break;
        case SDL_EVENT_GAMEPAD_ADDED: openGamepad(e.gdevice.which, s); break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            for (int i = 0; i < InputState::kMaxGamepads; ++i) {
                if (!pads_[i].pad || pads_[i].id != e.gdevice.which) continue;
                closeGamepad(i, s);
                // one that is still plugged in without a slot (all were taken) takes it
                int count = 0;
                if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
                    for (int k = 0; k < count && !pads_[i].pad; ++k)
                        if (ids[k] != e.gdevice.which) openGamepad(ids[k], s);
                    SDL_free(ids);
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            if (e.gbutton.button >= kGamepadButtonCount) break;
            for (int i = 0; i < InputState::kMaxGamepads; ++i) {
                if (!pads_[i].pad || pads_[i].id != e.gbutton.which) continue;
                InputState::Gamepad& g = s.gamepads[i];
                const uint32_t bit = 1u << e.gbutton.button;
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                    g.buttons |= bit;
                    g.pressed |= bit;
                    s.usedDevice(kDeviceGamepad, i);
                } else if (g.buttons & bit) {
                    g.buttons &= ~bit;
                    g.released |= bit;
                }
            }
            break;
        }
        case SDL_EVENT_FINGER_DOWN: {
            // touch screens only: a touchpad's fingers move the mouse
            if (SDL_GetTouchDeviceType(e.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) break;
            if (finger(e.tfinger.fingerID)) break;
            if (fingers_.size() >= static_cast<size_t>(InputState::kMaxTouches)) break;
            Finger f;
            f.finger = e.tfinger.fingerID;
            f.id = nextTouchId_++;
            if (nextTouchId_ == 0) nextTouchId_ = 1;
            f.phase = kTouchDown | kTouchBegan;
            f.x = e.tfinger.x;
            f.y = e.tfinger.y;
            f.pressure = e.tfinger.pressure > 0.0f ? e.tfinger.pressure : 1.0f;
            fingers_.push_back(f);
            s.usedDevice(kDeviceTouch);
            break;
        }
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            Finger* f = finger(e.tfinger.fingerID);
            if (!f) break;
            f->dx += e.tfinger.x - f->x;
            f->dy += e.tfinger.y - f->y;
            if (e.tfinger.x != f->x || e.tfinger.y != f->y) f->phase |= kTouchMoved;
            f->x = e.tfinger.x;
            f->y = e.tfinger.y;
            if (e.tfinger.pressure > 0.0f) f->pressure = e.tfinger.pressure;
            if (e.type != SDL_EVENT_FINGER_MOTION) f->phase = (f->phase & ~kTouchDown) | kTouchEnded;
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
    if (!started_) {
        started_ = true;
        if (touchFirst()) s.usedDevice(kDeviceTouch);
    }
    for (int i = 0; i < InputState::kMaxGamepads; ++i) {
        SDL_Gamepad* pad = pads_[i].pad;
        InputState::Gamepad& g = s.gamepads[i];
        // (every frame: the owner may have cleared the state, e.g. the editor's Game view switching clients)
        g.connected = pad ? 1 : 0;
        g.id = pad ? pads_[i].id : 0;
        g.type = pad ? gamepadType(pad) : kGamepadTypeUnknown;
        g.features = pads_[i].features;
        if (!pad || !s.focused) {
            for (float& a : g.axes) a = 0.0f;
            continue;
        }
        g.axes[kGamepadLeftX] = axisValue(pad, SDL_GAMEPAD_AXIS_LEFTX);
        g.axes[kGamepadLeftY] = -axisValue(pad, SDL_GAMEPAD_AXIS_LEFTY);  // SDL: + is down
        g.axes[kGamepadRightX] = axisValue(pad, SDL_GAMEPAD_AXIS_RIGHTX);
        g.axes[kGamepadRightY] = -axisValue(pad, SDL_GAMEPAD_AXIS_RIGHTY);
        g.axes[kGamepadLeftTrigger] = std::max(0.0f, axisValue(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        g.axes[kGamepadRightTrigger] = std::max(0.0f, axisValue(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        for (float a : g.axes)
            if (std::fabs(a) > 0.5f) s.usedDevice(kDeviceGamepad, i);  // (half way: not a worn stick's drift)
    }
    s.mergeGamepads();

    // touches: from parts of the window into the view's units
    const float ax = touchArea_[0], ay = touchArea_[1];
    const float aw = touchArea_[2] > 0.0f ? touchArea_[2] : 1.0f, ah = touchArea_[3] > 0.0f ? touchArea_[3] : 1.0f;
    s.touchCount = 0;
    for (Finger& f : fingers_) {
        if (!s.focused) f.phase = (f.phase & ~kTouchDown) | kTouchEnded;  // without focus nothing touches
        InputState::Touch& t = s.touches[s.touchCount++];
        t.id = f.id;
        t.phase = f.phase;
        t.x = (f.x - ax) / aw * viewWidth;
        t.y = (f.y - ay) / ah * viewHeight;
        t.deltaX = f.dx / aw * viewWidth;
        t.deltaY = f.dy / ah * viewHeight;
        t.pressure = f.pressure;
    }
    // the next frame: ended touches are gone, edges and movement start over
    std::erase_if(fingers_, [](const Finger& f) { return (f.phase & kTouchEnded) != 0; });
    for (Finger& f : fingers_) {
        f.phase &= ~(kTouchBegan | kTouchMoved);
        f.dx = f.dy = 0.0f;
    }
}

void InputCollector::applyRumble(const InputState& s) {
    const uint64_t now = SDL_GetTicks();
    for (int i = 0; i < InputState::kMaxGamepads; ++i) {
        Pad& p = pads_[i];
        if (!p.pad) continue;
        uint16_t want[kRumbleMotorCount];
        bool changed[2] = {false, false}, runs[2] = {false, false};  // the grips, the triggers
        for (uint32_t m = 0; m < kRumbleMotorCount; ++m) {
            const float v = s.focused ? s.gamepads[i].rumble[m] : 0.0f;
            want[m] = static_cast<uint16_t>((v > 0.0f ? std::min(v, 1.0f) : 0.0f) * 65535.0f);
            changed[m / 2] |= want[m] != p.rumble[m];
            runs[m / 2] |= want[m] != 0;
        }
        // (each pair on its own: grips that change every frame must not keep steady triggers from being refreshed)
        const auto due = [&](int pair) { return changed[pair] || (runs[pair] && now - p.rumbleSent[pair] >= kRumbleRefreshMs); };
        if ((p.features & kGamepadHasRumble) && due(0)) {
            SDL_RumbleGamepad(p.pad, want[kRumbleLow], want[kRumbleHigh], runs[0] ? kRumbleHoldMs : 0);
            p.rumbleSent[0] = now;
        }
        if ((p.features & kGamepadHasTriggerRumble) && due(1)) {
            SDL_RumbleGamepadTriggers(p.pad, want[kRumbleLeftTrigger], want[kRumbleRightTrigger], runs[1] ? kRumbleHoldMs : 0);
            p.rumbleSent[1] = now;
        }
        std::copy(std::begin(want), std::end(want), std::begin(p.rumble));
    }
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
    else if (e.type == SDL_EVENT_FINGER_DOWN && SDL_GetTouchDeviceType(e.tfinger.touchID) == SDL_TOUCH_DEVICE_DIRECT) c = findInputControl("Touch/Press");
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
