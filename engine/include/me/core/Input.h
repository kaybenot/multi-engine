#pragma once
// Player input for one client, filled by whoever owns the window (the game client, or the
// editor when you control a player in play mode) and read by C# client systems through
// ClientSystem.Input. Plain data: mirrored in managed/Engine.Managed/Core/Input.cs.
#include <cstdint>
#include <cstring>

namespace me {

struct InputState {
    static constexpr int kKeyCount = 512;  // SDL scancodes
    uint8_t keys[kKeyCount];               // 1 while held
    uint8_t pressed[kKeyCount];            // 1 in the frame the key went down
    float mouseDeltaX;
    float mouseDeltaY;
    float wheel;
    uint32_t mouseButtons;  // bit 0 left, 1 right, 2 middle (held)
    uint32_t mousePressed;  // same bits, went down this frame
    float cameraYaw;        // radians: where the camera looks (for camera-relative movement)
    int32_t focused;        // 0 when the window does not have focus / input is not for this client

    void clear() { std::memset(this, 0, sizeof(*this)); }
    // Call after every frame: per-frame values back to zero, held keys stay.
    void endFrame() {
        std::memset(pressed, 0, sizeof(pressed));
        mouseDeltaX = mouseDeltaY = wheel = 0.0f;
        mousePressed = 0;
    }
};
static_assert(sizeof(InputState) == 1052, "InputState is mirrored in C# (Input.cs): keep the layout");

}  // namespace me
