#pragma once
// The keyboard, mouse, gamepads and touch screen of one client, filled by whoever owns the window (the
// game client, or the editor's Game view in play mode) and read by C# client systems through
// ClientSystem.Input, which turns it into input actions (Project Settings > Input). Plain data:
// mirrored in managed/Engine.Managed/Input/Devices.cs (NativeInput).
//
// Gamepads: `gamepads` has a slot per connected gamepad (up to kMaxGamepads), kept while it stays connected, so slot i
// is the gamepad of local player i in a split screen game (C#: Input.Player(i)). The single gamepad fields
// (gamepadButtons, gamepadAxes, ...) are every connected gamepad together, for games with one player.
//
// Two things go the other way, from the game to the window: cursorMode / textInput, and Gamepad::rumble (the motors of
// each gamepad, asked for every frame they should run; InputCollector::applyRumble).
#include <cstddef>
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

// Values of InputState::Gamepad::type: the family of the gamepad, for button prompts (C#: GamepadType).
enum InputGamepadType : int32_t {
    kGamepadTypeUnknown = 0,
    kGamepadTypeStandard,       // a generic gamepad with the Xbox layout
    kGamepadTypeXbox,           // Xbox 360 / One / Series
    kGamepadTypePlayStation,    // DualShock 3 / 4, DualSense
    kGamepadTypeNintendo,       // Switch Pro controller and Joy-Cons (South is B)
};

// Bits of InputState::Touch::phase.
enum InputTouchPhase : uint32_t {
    kTouchDown = 1u << 0,     // the finger is on the screen
    kTouchBegan = 1u << 1,    // it touched the screen this frame
    kTouchEnded = 1u << 2,    // it left the screen this frame (or the system canceled it); gone next frame
    kTouchMoved = 1u << 3,    // it moved this frame
};

// Values of InputState::lastDevice: what the player used last (C#: InputDeviceKind).
enum InputDeviceKind : int32_t {
    kDeviceKeyboardMouse = 0,
    kDeviceGamepad = 1,   // InputState::lastGamepad: which slot
    kDeviceTouch = 2,
};

// Indices of InputState::Gamepad::rumble.
enum InputRumbleMotor : uint32_t {
    kRumbleLow = 0,        // the heavy motor (left grip): a deep shake
    kRumbleHigh,           // the light motor (right grip): a fine buzz
    kRumbleLeftTrigger,    // in the triggers (Xbox One and later)
    kRumbleRightTrigger,
    kRumbleMotorCount,
};

// Bits of InputState::Gamepad::features.
enum InputGamepadFeature : uint32_t {
    kGamepadHasRumble = 1u << 0,         // the motors in the grips
    kGamepadHasTriggerRumble = 1u << 1,  // the motors in the triggers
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

    // ---- several gamepads (local players of a split screen)
    static constexpr int kMaxGamepads = 16;
    struct Gamepad {
        uint32_t buttons;                // InputGamepadButton bits: held
        uint32_t pressed;                // went down this frame
        uint32_t released;               // went up this frame
        float axes[kGamepadAxisCount];   // sticks -1..1 (+ up, no dead zone), triggers 0..1
        int32_t connected;               // 1 while a gamepad is in this slot
        int32_t type;                    // InputGamepadType
        uint32_t id;                     // the device's id while connected (SDL joystick instance id), 0 = none
        uint32_t features;               // InputGamepadFeature bits
        // Written by game code: how strong each motor (InputRumbleMotor) runs this frame, 0..1. Back to zero after every
        // frame, so a motor stops as soon as nobody asks for it (the game ended, a client left).
        float rumble[kRumbleMotorCount];
    };
    Gamepad gamepads[kMaxGamepads];

    // ---- touch screen
    // Fingers on the screen, in the order they touched it (the first one is the primary touch). A touch that ended
    // stays one more frame with kTouchEnded. Positions are in the same units as mouseX / mouseY.
    static constexpr int kMaxTouches = 32;  // (phones report 10 at most, big table screens more)
    struct Touch {
        uint32_t id;                     // the same while the finger stays on the screen (never 0)
        uint32_t phase;                  // InputTouchPhase bits
        float x, y;                      // pixels from the view's top-left corner
        float deltaX, deltaY;            // moved this frame
        float pressure;                  // 0..1 (1 where the screen cannot tell)
    };
    Touch touches[kMaxTouches];
    uint32_t touchCount;

    // ---- controls on the screen
    // Input actions held by controls of the game's UI (package me.ui: a Joystick or a Button with an action), written
    // every frame before the game code. Only the ones in use are here: at most one per finger.
    struct OnScreenControl {
        uint32_t action;                 // inputActionHash of "Map/Action" or "Action"
        int32_t player;                  // the local player it plays (UiDocument::player), -1: whoever has the touch screen
        float x;                         // buttons 1, axes x, Vector2 x / y (+ right / up)
        float y;
    };
    static constexpr int kMaxOnScreen = kMaxTouches + 1;  // (the mouse is one more finger)
    OnScreenControl onScreen[kMaxOnScreen];
    uint32_t onScreenCount;

    // ---- what the player used last (button prompts, which gamepad rumbles, controls shown only for touch)
    int32_t lastDevice;                  // InputDeviceKind
    int32_t lastGamepad;                 // the slot of the gamepad used last (kept while another device is used)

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
        for (Gamepad& g : gamepads) {
            g.pressed = g.released = 0;
            for (float& r : g.rumble) r = 0.0f;
        }
        onScreenCount = 0;
        endTouchFrame();
    }
    // An on-screen control holds an action this frame.
    void holdOnScreen(uint32_t action, int32_t player, float x, float y) {
        if (onScreenCount < static_cast<uint32_t>(kMaxOnScreen)) onScreen[onScreenCount++] = {action, player, x, y};
    }
    void usedDevice(InputDeviceKind device, int32_t gamepad = -1) {
        lastDevice = device;
        if (device == kDeviceGamepad && gamepad >= 0) lastGamepad = gamepad;
    }
    // Touches: edges and movement back to zero, the ones that ended are dropped.
    void endTouchFrame() {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < touchCount && i < kMaxTouches; ++i) {
            if (touches[i].phase & kTouchEnded) continue;
            Touch t = touches[i];
            t.phase &= ~(kTouchBegan | kTouchMoved);
            t.deltaX = t.deltaY = 0.0f;
            touches[kept++] = t;
        }
        touchCount = kept;
    }
    // The single gamepad fields from the slots: every connected gamepad together (buttons of any of them, the axis
    // pushed farthest). Edges add to what is already there.
    void mergeGamepads() {
        gamepadButtons = 0;
        for (float& a : gamepadAxes) a = 0.0f;
        gamepadConnected = 0;
        for (const Gamepad& g : gamepads) {
            if (!g.connected) continue;
            gamepadConnected = 1;
            gamepadButtons |= g.buttons;
            gamepadPressed |= g.pressed;
            gamepadReleased |= g.released;
            for (uint32_t a = 0; a < kGamepadAxisCount; ++a)
                if ((g.axes[a] < 0 ? -g.axes[a] : g.axes[a]) > (gamepadAxes[a] < 0 ? -gamepadAxes[a] : gamepadAxes[a])) gamepadAxes[a] = g.axes[a];
        }
    }
    // Takes gamepad buttons away from the game (the UI used them): from the single fields and from every slot.
    void takeGamepadPresses(uint32_t mask) {
        gamepadPressed &= ~mask;
        for (Gamepad& g : gamepads) g.pressed &= ~mask;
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
    // A key, a button or a finger went down this frame ("press any key").
    bool anyPressed() const {
        if (mousePressed || gamepadPressed) return true;
        for (uint32_t i = 0; i < touchCount && i < kMaxTouches; ++i)
            if (touches[i].phase & kTouchBegan) return true;
        for (int i = 0; i < kKeyCount; ++i)
            if (pressed[i]) return true;
        for (const Gamepad& g : gamepads)
            if (g.pressed) return true;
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
        for (Gamepad& g : gamepads) {
            g.released |= g.buttons;
            g.buttons = 0;
            for (float& a : g.axes) a = 0.0f;
        }
        for (uint32_t i = 0; i < touchCount && i < kMaxTouches; ++i)
            if (!(touches[i].phase & kTouchEnded)) touches[i].phase = (touches[i].phase & ~kTouchDown) | kTouchEnded;
    }
};
// How on-screen controls name an action: FNV-1a (32 bits) of the UTF-8 name, the same in C# (InputAction).
constexpr uint32_t inputActionHash(const char* text, size_t length) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < length; ++i) h = (h ^ static_cast<uint8_t>(text[i])) * 16777619u;
    return h;
}

static_assert(sizeof(InputState::Gamepad) == 68, "InputState::Gamepad is mirrored in C# (NativeGamepad)");
static_assert(sizeof(InputState::Touch) == 28, "InputState::Touch is mirrored in C# (NativeTouch)");
static_assert(sizeof(InputState::OnScreenControl) == 16, "InputState::OnScreenControl is mirrored in C# (NativeOnScreenControl)");
static_assert(sizeof(InputState) == 2240 + 16 * 68 + 32 * 28 + 4 + 33 * 16 + 12, "InputState is mirrored in C# (NativeInput.cs): keep the layout");

}  // namespace me
