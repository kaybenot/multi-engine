#pragma once
// The controls input actions can be bound to (Project Settings > Input), by path:
//
//   Keyboard/<Key>     Keyboard/W, Keyboard/Space, Keyboard/LeftShift, ... (physical key positions)
//   Mouse/<Control>    Mouse/Left, Mouse/Right, Mouse/Delta, Mouse/ScrollY, Mouse/Position, ...
//   Gamepad/<Control>  Gamepad/South, Gamepad/LeftStick, Gamepad/RightTrigger, ...
//   Touch/<Control>    Touch/Press, Touch/Position, Touch/Delta (the primary touch: the first finger on the screen)
//
// The same table is in C# (managed/Engine.Managed/Input/InputControls.cs), which evaluates the
// bindings; keyboard names are the names of the C# Key enum. Change both together.
#include <cstdint>
#include <span>
#include <string_view>

namespace me {

enum class InputControlKind : uint8_t {
    Button,   // 0 or 1; pressed / released
    Axis,     // one number (a trigger 0..1, a stick axis -1..1, the wheel, mouse movement)
    Vector2,  // two numbers (a stick, the d-pad, mouse movement, the cursor position)
};

enum class InputDevice : uint8_t { Keyboard, Mouse, Gamepad, Touch };

struct InputControlInfo {
    const char* path;         // "Keyboard/Space"
    const char* displayName;  // "Space"
    InputDevice device;
    InputControlKind kind;
    int32_t code;             // keyboard: SDL scancode; mouse / gamepad: their own numbering (InputControls.cpp)
};

// Every control, keyboard first, then mouse, then gamepad, then touch.
std::span<const InputControlInfo> inputControls();
// The control with this path (case-sensitive), or nullptr.
const InputControlInfo* findInputControl(std::string_view path);
// Keyboard control of an SDL scancode, or nullptr (keys the engine does not name).
const InputControlInfo* keyboardControl(int scancode);
// Mouse button control (InputMouseButton bit), gamepad button control (InputGamepadButton bit).
const InputControlInfo* mouseButtonControl(uint32_t bit);
const InputControlInfo* gamepadButtonControl(uint32_t bit);
const char* inputDeviceName(InputDevice device);  // "Keyboard", "Mouse", "Gamepad", "Touch"

}  // namespace me
