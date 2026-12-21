#include "me/core/InputControls.h"

#include <array>

#include "me/core/Input.h"

namespace me {

namespace {

using K = InputControlKind;
using D = InputDevice;

// Codes of mouse and gamepad controls that are not buttons (kept in step with InputControls.cs).
enum MouseCode : int32_t { kMouseDelta = 100, kMouseDeltaX, kMouseDeltaY, kMouseScroll, kMouseScrollX, kMouseScrollY, kMousePosition };
enum GamepadCode : int32_t {
    kPadLeftStick = 100, kPadLeftStickX, kPadLeftStickY, kPadRightStick, kPadRightStickX, kPadRightStickY,
    kPadLeftTrigger, kPadRightTrigger, kPadDpad,
};
enum TouchCode : int32_t { kTouchPress = 0, kTouchPosition = 100, kTouchDelta };

constexpr InputControlInfo kControls[] = {
    // --- keyboard (SDL scancodes; names = the C# Key enum)
    {"Keyboard/A", "A", D::Keyboard, K::Button, 4}, {"Keyboard/B", "B", D::Keyboard, K::Button, 5},
    {"Keyboard/C", "C", D::Keyboard, K::Button, 6}, {"Keyboard/D", "D", D::Keyboard, K::Button, 7},
    {"Keyboard/E", "E", D::Keyboard, K::Button, 8}, {"Keyboard/F", "F", D::Keyboard, K::Button, 9},
    {"Keyboard/G", "G", D::Keyboard, K::Button, 10}, {"Keyboard/H", "H", D::Keyboard, K::Button, 11},
    {"Keyboard/I", "I", D::Keyboard, K::Button, 12}, {"Keyboard/J", "J", D::Keyboard, K::Button, 13},
    {"Keyboard/K", "K", D::Keyboard, K::Button, 14}, {"Keyboard/L", "L", D::Keyboard, K::Button, 15},
    {"Keyboard/M", "M", D::Keyboard, K::Button, 16}, {"Keyboard/N", "N", D::Keyboard, K::Button, 17},
    {"Keyboard/O", "O", D::Keyboard, K::Button, 18}, {"Keyboard/P", "P", D::Keyboard, K::Button, 19},
    {"Keyboard/Q", "Q", D::Keyboard, K::Button, 20}, {"Keyboard/R", "R", D::Keyboard, K::Button, 21},
    {"Keyboard/S", "S", D::Keyboard, K::Button, 22}, {"Keyboard/T", "T", D::Keyboard, K::Button, 23},
    {"Keyboard/U", "U", D::Keyboard, K::Button, 24}, {"Keyboard/V", "V", D::Keyboard, K::Button, 25},
    {"Keyboard/W", "W", D::Keyboard, K::Button, 26}, {"Keyboard/X", "X", D::Keyboard, K::Button, 27},
    {"Keyboard/Y", "Y", D::Keyboard, K::Button, 28}, {"Keyboard/Z", "Z", D::Keyboard, K::Button, 29},
    {"Keyboard/D1", "1", D::Keyboard, K::Button, 30}, {"Keyboard/D2", "2", D::Keyboard, K::Button, 31},
    {"Keyboard/D3", "3", D::Keyboard, K::Button, 32}, {"Keyboard/D4", "4", D::Keyboard, K::Button, 33},
    {"Keyboard/D5", "5", D::Keyboard, K::Button, 34}, {"Keyboard/D6", "6", D::Keyboard, K::Button, 35},
    {"Keyboard/D7", "7", D::Keyboard, K::Button, 36}, {"Keyboard/D8", "8", D::Keyboard, K::Button, 37},
    {"Keyboard/D9", "9", D::Keyboard, K::Button, 38}, {"Keyboard/D0", "0", D::Keyboard, K::Button, 39},
    {"Keyboard/Return", "Enter", D::Keyboard, K::Button, 40},
    {"Keyboard/Escape", "Esc", D::Keyboard, K::Button, 41},
    {"Keyboard/Backspace", "Backspace", D::Keyboard, K::Button, 42},
    {"Keyboard/Tab", "Tab", D::Keyboard, K::Button, 43},
    {"Keyboard/Space", "Space", D::Keyboard, K::Button, 44},
    {"Keyboard/Minus", "-", D::Keyboard, K::Button, 45},
    {"Keyboard/Equals", "=", D::Keyboard, K::Button, 46},
    {"Keyboard/LeftBracket", "[", D::Keyboard, K::Button, 47},
    {"Keyboard/RightBracket", "]", D::Keyboard, K::Button, 48},
    {"Keyboard/Backslash", "\\", D::Keyboard, K::Button, 49},
    {"Keyboard/Semicolon", ";", D::Keyboard, K::Button, 51},
    {"Keyboard/Apostrophe", "'", D::Keyboard, K::Button, 52},
    {"Keyboard/Backquote", "`", D::Keyboard, K::Button, 53},
    {"Keyboard/Comma", ",", D::Keyboard, K::Button, 54},
    {"Keyboard/Period", ".", D::Keyboard, K::Button, 55},
    {"Keyboard/Slash", "/", D::Keyboard, K::Button, 56},
    {"Keyboard/CapsLock", "Caps Lock", D::Keyboard, K::Button, 57},
    {"Keyboard/F1", "F1", D::Keyboard, K::Button, 58}, {"Keyboard/F2", "F2", D::Keyboard, K::Button, 59},
    {"Keyboard/F3", "F3", D::Keyboard, K::Button, 60}, {"Keyboard/F4", "F4", D::Keyboard, K::Button, 61},
    {"Keyboard/F5", "F5", D::Keyboard, K::Button, 62}, {"Keyboard/F6", "F6", D::Keyboard, K::Button, 63},
    {"Keyboard/F7", "F7", D::Keyboard, K::Button, 64}, {"Keyboard/F8", "F8", D::Keyboard, K::Button, 65},
    {"Keyboard/F9", "F9", D::Keyboard, K::Button, 66}, {"Keyboard/F10", "F10", D::Keyboard, K::Button, 67},
    {"Keyboard/F11", "F11", D::Keyboard, K::Button, 68}, {"Keyboard/F12", "F12", D::Keyboard, K::Button, 69},
    {"Keyboard/PrintScreen", "Print Screen", D::Keyboard, K::Button, 70},
    {"Keyboard/ScrollLock", "Scroll Lock", D::Keyboard, K::Button, 71},
    {"Keyboard/Pause", "Pause", D::Keyboard, K::Button, 72},
    {"Keyboard/Insert", "Insert", D::Keyboard, K::Button, 73},
    {"Keyboard/Home", "Home", D::Keyboard, K::Button, 74},
    {"Keyboard/PageUp", "Page Up", D::Keyboard, K::Button, 75},
    {"Keyboard/Delete", "Delete", D::Keyboard, K::Button, 76},
    {"Keyboard/End", "End", D::Keyboard, K::Button, 77},
    {"Keyboard/PageDown", "Page Down", D::Keyboard, K::Button, 78},
    {"Keyboard/Right", "Right Arrow", D::Keyboard, K::Button, 79},
    {"Keyboard/Left", "Left Arrow", D::Keyboard, K::Button, 80},
    {"Keyboard/Down", "Down Arrow", D::Keyboard, K::Button, 81},
    {"Keyboard/Up", "Up Arrow", D::Keyboard, K::Button, 82},
    {"Keyboard/NumLock", "Num Lock", D::Keyboard, K::Button, 83},
    {"Keyboard/KeypadDivide", "Keypad /", D::Keyboard, K::Button, 84},
    {"Keyboard/KeypadMultiply", "Keypad *", D::Keyboard, K::Button, 85},
    {"Keyboard/KeypadMinus", "Keypad -", D::Keyboard, K::Button, 86},
    {"Keyboard/KeypadPlus", "Keypad +", D::Keyboard, K::Button, 87},
    {"Keyboard/KeypadEnter", "Keypad Enter", D::Keyboard, K::Button, 88},
    {"Keyboard/Keypad1", "Keypad 1", D::Keyboard, K::Button, 89}, {"Keyboard/Keypad2", "Keypad 2", D::Keyboard, K::Button, 90},
    {"Keyboard/Keypad3", "Keypad 3", D::Keyboard, K::Button, 91}, {"Keyboard/Keypad4", "Keypad 4", D::Keyboard, K::Button, 92},
    {"Keyboard/Keypad5", "Keypad 5", D::Keyboard, K::Button, 93}, {"Keyboard/Keypad6", "Keypad 6", D::Keyboard, K::Button, 94},
    {"Keyboard/Keypad7", "Keypad 7", D::Keyboard, K::Button, 95}, {"Keyboard/Keypad8", "Keypad 8", D::Keyboard, K::Button, 96},
    {"Keyboard/Keypad9", "Keypad 9", D::Keyboard, K::Button, 97}, {"Keyboard/Keypad0", "Keypad 0", D::Keyboard, K::Button, 98},
    {"Keyboard/KeypadPeriod", "Keypad .", D::Keyboard, K::Button, 99},
    {"Keyboard/Menu", "Menu", D::Keyboard, K::Button, 101},
    {"Keyboard/LeftCtrl", "Left Ctrl", D::Keyboard, K::Button, 224},
    {"Keyboard/LeftShift", "Left Shift", D::Keyboard, K::Button, 225},
    {"Keyboard/LeftAlt", "Left Alt", D::Keyboard, K::Button, 226},
    {"Keyboard/LeftMeta", "Left Windows / Cmd", D::Keyboard, K::Button, 227},
    {"Keyboard/RightCtrl", "Right Ctrl", D::Keyboard, K::Button, 228},
    {"Keyboard/RightShift", "Right Shift", D::Keyboard, K::Button, 229},
    {"Keyboard/RightAlt", "Right Alt (AltGr)", D::Keyboard, K::Button, 230},
    {"Keyboard/RightMeta", "Right Windows / Cmd", D::Keyboard, K::Button, 231},
    // --- mouse
    {"Mouse/Left", "Left Button", D::Mouse, K::Button, kMouseLeft},
    {"Mouse/Right", "Right Button", D::Mouse, K::Button, kMouseRight},
    {"Mouse/Middle", "Middle Button", D::Mouse, K::Button, kMouseMiddle},
    {"Mouse/Back", "Back Button", D::Mouse, K::Button, kMouseBack},
    {"Mouse/Forward", "Forward Button", D::Mouse, K::Button, kMouseForward},
    {"Mouse/Delta", "Movement", D::Mouse, K::Vector2, kMouseDelta},
    {"Mouse/DeltaX", "Movement X", D::Mouse, K::Axis, kMouseDeltaX},
    {"Mouse/DeltaY", "Movement Y", D::Mouse, K::Axis, kMouseDeltaY},
    {"Mouse/Scroll", "Wheel", D::Mouse, K::Vector2, kMouseScroll},
    {"Mouse/ScrollY", "Wheel (vertical)", D::Mouse, K::Axis, kMouseScrollY},
    {"Mouse/ScrollX", "Wheel (horizontal)", D::Mouse, K::Axis, kMouseScrollX},
    {"Mouse/Position", "Cursor Position", D::Mouse, K::Vector2, kMousePosition},
    // --- gamepad
    {"Gamepad/South", "South (A / Cross)", D::Gamepad, K::Button, kGamepadSouth},
    {"Gamepad/East", "East (B / Circle)", D::Gamepad, K::Button, kGamepadEast},
    {"Gamepad/West", "West (X / Square)", D::Gamepad, K::Button, kGamepadWest},
    {"Gamepad/North", "North (Y / Triangle)", D::Gamepad, K::Button, kGamepadNorth},
    {"Gamepad/LeftShoulder", "Left Shoulder", D::Gamepad, K::Button, kGamepadLeftShoulder},
    {"Gamepad/RightShoulder", "Right Shoulder", D::Gamepad, K::Button, kGamepadRightShoulder},
    {"Gamepad/LeftTrigger", "Left Trigger", D::Gamepad, K::Axis, kPadLeftTrigger},
    {"Gamepad/RightTrigger", "Right Trigger", D::Gamepad, K::Axis, kPadRightTrigger},
    {"Gamepad/LeftStick", "Left Stick", D::Gamepad, K::Vector2, kPadLeftStick},
    {"Gamepad/LeftStickX", "Left Stick X", D::Gamepad, K::Axis, kPadLeftStickX},
    {"Gamepad/LeftStickY", "Left Stick Y", D::Gamepad, K::Axis, kPadLeftStickY},
    {"Gamepad/LeftStickPress", "Left Stick Press", D::Gamepad, K::Button, kGamepadLeftStick},
    {"Gamepad/RightStick", "Right Stick", D::Gamepad, K::Vector2, kPadRightStick},
    {"Gamepad/RightStickX", "Right Stick X", D::Gamepad, K::Axis, kPadRightStickX},
    {"Gamepad/RightStickY", "Right Stick Y", D::Gamepad, K::Axis, kPadRightStickY},
    {"Gamepad/RightStickPress", "Right Stick Press", D::Gamepad, K::Button, kGamepadRightStick},
    {"Gamepad/Dpad", "D-Pad", D::Gamepad, K::Vector2, kPadDpad},
    {"Gamepad/DpadUp", "D-Pad Up", D::Gamepad, K::Button, kGamepadDpadUp},
    {"Gamepad/DpadDown", "D-Pad Down", D::Gamepad, K::Button, kGamepadDpadDown},
    {"Gamepad/DpadLeft", "D-Pad Left", D::Gamepad, K::Button, kGamepadDpadLeft},
    {"Gamepad/DpadRight", "D-Pad Right", D::Gamepad, K::Button, kGamepadDpadRight},
    {"Gamepad/Start", "Start / Menu", D::Gamepad, K::Button, kGamepadStart},
    {"Gamepad/Back", "Back / View / Share", D::Gamepad, K::Button, kGamepadBack},
    {"Gamepad/Guide", "Guide / Home", D::Gamepad, K::Button, kGamepadGuide},
    // --- touch screen: the primary touch (the first finger on the screen)
    {"Touch/Press", "Press", D::Touch, K::Button, kTouchPress},
    {"Touch/Position", "Position", D::Touch, K::Vector2, kTouchPosition},
    {"Touch/Delta", "Movement", D::Touch, K::Vector2, kTouchDelta},
};

}  // namespace

std::span<const InputControlInfo> inputControls() { return kControls; }

const InputControlInfo* findInputControl(std::string_view path) {
    for (const InputControlInfo& c : kControls)
        if (path == c.path) return &c;
    return nullptr;
}

const InputControlInfo* keyboardControl(int scancode) {
    for (const InputControlInfo& c : kControls)
        if (c.device == InputDevice::Keyboard && c.code == scancode) return &c;
    return nullptr;
}

const InputControlInfo* mouseButtonControl(uint32_t bit) {
    for (const InputControlInfo& c : kControls)
        if (c.device == InputDevice::Mouse && c.kind == InputControlKind::Button && c.code == static_cast<int32_t>(bit)) return &c;
    return nullptr;
}

const InputControlInfo* gamepadButtonControl(uint32_t bit) {
    for (const InputControlInfo& c : kControls)
        if (c.device == InputDevice::Gamepad && c.kind == InputControlKind::Button && c.code == static_cast<int32_t>(bit)) return &c;
    return nullptr;
}

const char* inputDeviceName(InputDevice device) {
    switch (device) {
        case InputDevice::Keyboard: return "Keyboard";
        case InputDevice::Mouse: return "Mouse";
        case InputDevice::Touch: return "Touch";
        default: return "Gamepad";
    }
}

}  // namespace me
