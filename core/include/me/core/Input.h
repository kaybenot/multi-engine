#pragma once
// The keyboard, mouse and gamepad of one client, filled by whoever owns the window (the game
// client, or the editor's Game view in play mode) and read by C# client systems through
// ClientSystem.Input, which turns it into input actions (Project Settings > Input). Plain data:
// mirrored in managed/Engine.Managed/Input/NativeInput.cs.
#include <cstdint>
#include <cstring>

namespace me {

// Bits of InputState::mouseButtons / mousePressed / mouseReleased.
enum InputMouseButton : uint32_t {
    kMouseLeft = 0,
    kMouseRight = 1,
    kMouseMiddle = 2,
    kMouseBack = 3,     // side button (X1)
    kMouseForward = 4,  // side button (X2)
};

// Bits of InputState::gamepadButtons / gamepadPressed / gamepadReleased: the SDL_GamepadButton
// values (South = A on Xbox / Cross on PlayStation, ...).
enum InputGamepadButton : uint32_t {
    kGamepadSouth = 0,
    kGamepadEast,
    kGamepadWest,
    kGamepadNorth,
    kGamepadBack,
    kGamepadGuide,
    kGamepadStart,
    kGamepadLeftStick,
    kGamepadRightStick,
    kGamepadLeftShoulder,
    kGamepadRightShoulder,
    kGamepadDpadUp,
    kGamepadDpadDown,
    kGamepadDpadLeft,
    kGamepadDpadRight,
    kGamepadButtonCount,
};

// Indices of InputState::gamepadAxes.
enum InputGamepadAxis : uint32_t {
    kGamepadLeftX = 0,
    kGamepadLeftY,      // +1 = up
    kGamepadRightX,
    kGamepadRightY,     // +1 = up
    kGamepadLeftTrigger,   // 0..1
    kGamepadRightTrigger,  // 0..1
    kGamepadAxisCount,
};

// Bits of InputState::simulatedDevices: devices a tool plays instead of the player.
enum InputSimulatedDevice : uint32_t {
    kSimulatedPointer = 1u << 0,   // mouseX / mouseY, mouse buttons and their edges, wheel
    kSimulatedKeyboard = 1u << 1,  // keys and their edges, text
};

// Values of InputState::cursorMode (C#: CursorMode).
enum InputCursorMode : int32_t {
    kCursorFree = 0,      // visible, moves freely and can leave the view
    kCursorLocked = 1,    // hidden and held in place: the mouse only gives mouseDeltaX / Y (mouse look)
    kCursorConfined = 2,  // visible, but it cannot leave the view
};

struct InputState {
    static constexpr int kKeyCount = 512;  // SDL scancodes (physical key positions)
    uint8_t keys[kKeyCount];               // 1 while held
    uint8_t pressed[kKeyCount];            // 1 in the frame the key went down
    uint8_t released[kKeyCount];           // 1 in the frame the key went up
    float mouseX;                          // cursor in the game view, pixels from its top-left corner
    float mouseY;
    float mouseDeltaX;                     // pixels moved this frame (X right, Y down)
    float mouseDeltaY;
    float wheel;                           // this frame: + away from the user (scroll up)
    float wheelX;                          // this frame: + to the right
    uint32_t mouseButtons;                 // InputMouseButton bits: held
    uint32_t mousePressed;                 // went down this frame
    uint32_t mouseReleased;                // went up this frame
    uint32_t gamepadButtons;               // InputGamepadButton bits: held
    uint32_t gamepadPressed;
    uint32_t gamepadReleased;
    float gamepadAxes[kGamepadAxisCount];  // sticks -1..1 (no dead zone applied), triggers 0..1
    float viewWidth;                       // size of the game view in pixels
    float viewHeight;
    int32_t gamepadConnected;              // 1 while a gamepad is there
    int32_t focused;                       // 0: the window / view does not have focus (everything reads as zero)
    int32_t cursorMode;                    // set by game code: an InputCursorMode; applied only while focused is 1
    // Text typed this frame (UTF-8, zero terminated; the OS keyboard layout and IME applied), for
    // text fields. Filled only while textInput is 1.
    char text[64];
    uint32_t textLength;
    // Keys that auto-repeated this frame (held down: Backspace, arrows, ...), SDL scancodes, for
    // editing text. `pressed` only has the first press.
    uint16_t repeated[8];
    uint32_t repeatedCount;
    // Set by whoever edits text (package me.ui while a text field has focus): 1 = the window turns
    // on text input (and the IME), so `text` gets filled.
    int32_t textInput;
    // Input actions held by a tool instead of a device (tests, the editor's play_input for AI
    // assistants): "Map/Action" or "Action" with a value (buttons x = 1, axes x, Vector2 x / y).
    // Merged with the devices, and counted even when the view has no focus. Filled by ClientHost
    // (ClientHost::simulateAction), read by C# like everything else here.
    struct SimulatedAction {
        char name[56];  // zero terminated
        float x;
        float y;
    };
    static constexpr int kSimulatedCount = 8;
    SimulatedAction simulated[kSimulatedCount];
    uint32_t simulatedCount;
    // The mouse / keyboard played by a tool (the editor's play_pointer and ui_interact for AI assistants, tests):
    // InputSimulatedDevice bits. While a bit is set those fields hold the tool's values (ClientHost::queueSimulated)
    // and count even when the view has no focus.
    uint32_t simulatedDevices;

    void clear() { std::memset(this, 0, sizeof(*this)); }
    // A mouse button went down or up (the window's events). Up always gives a release edge, also when the
    // game's UI hid the held button from the game meanwhile (me.ui clears it in mouseButtons while it has
    // the pointer): a click on a button ends with that release.
    void mouseButton(int bit, bool isDown) {
        const uint32_t mask = 1u << bit;
        if (isDown) {
            mouseButtons |= mask;
            mousePressed |= mask;
        } else {
            mouseButtons &= ~mask;
            mouseReleased |= mask;
        }
    }
    // Call after every frame: per-frame values back to zero, held keys stay.
    void endFrame() {
        std::memset(pressed, 0, sizeof(pressed));
        std::memset(released, 0, sizeof(released));
        mouseDeltaX = mouseDeltaY = wheel = wheelX = 0.0f;
        mousePressed = mouseReleased = 0;
        gamepadPressed = gamepadReleased = 0;
        text[0] = 0;
        textLength = 0;
        repeatedCount = 0;
    }
    // Adds typed text (from the window's text input events); drops what does not fit.
    void addText(const char* utf8) {
        for (const char* c = utf8; c && *c && textLength + 1 < sizeof(text); ++c) text[textLength++] = *c;
        text[textLength] = 0;
    }
    void addRepeat(int scancode) {
        if (repeatedCount < 8 && scancode >= 0 && scancode < kKeyCount) repeated[repeatedCount++] = static_cast<uint16_t>(scancode);
    }
    // True when the key was pressed or auto-repeated this frame (text editing).
    bool pressedOrRepeated(int scancode) const {
        if (scancode < 0 || scancode >= kKeyCount) return false;
        if (pressed[scancode]) return true;
        for (uint32_t i = 0; i < repeatedCount; ++i)
            if (repeated[i] == scancode) return true;
        return false;
    }
    // Focus lost: everything that is held goes up this frame (no stuck keys).
    void releaseAll() {
        for (int i = 0; i < kKeyCount; ++i) {
            if (keys[i]) released[i] = 1;
            keys[i] = 0;
        }
        mouseReleased |= mouseButtons;
        mouseButtons = 0;
        gamepadReleased |= gamepadButtons;
        gamepadButtons = 0;
        for (float& a : gamepadAxes) a = 0.0f;
    }
};
static_assert(sizeof(InputState) == 2240, "InputState is mirrored in C# (NativeInput.cs): keep the layout");

}  // namespace me
