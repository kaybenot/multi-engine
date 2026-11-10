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
    int32_t cursorLocked;                  // set by game code: 1 = hide the cursor and keep it in the view (mouse look)

    void clear() { std::memset(this, 0, sizeof(*this)); }
    // Call after every frame: per-frame values back to zero, held keys stay.
    void endFrame() {
        std::memset(pressed, 0, sizeof(pressed));
        std::memset(released, 0, sizeof(released));
        mouseDeltaX = mouseDeltaY = wheel = wheelX = 0.0f;
        mousePressed = mouseReleased = 0;
        gamepadPressed = gamepadReleased = 0;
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
static_assert(sizeof(InputState) == 1628, "InputState is mirrored in C# (NativeInput.cs): keep the layout");

}  // namespace me
