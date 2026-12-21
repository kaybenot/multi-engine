#include "me/ui/UiSplitScreen.h"

#include <cmath>

namespace me::ui {

namespace {

// SDL scancodes
enum : int { kKeyReturn = 40, kKeyEscape = 41, kKeySpace = 44, kKeyRight = 79, kKeyLeft = 80, kKeyDown = 81, kKeyUp = 82, kKeyPadEnter = 88 };

constexpr uint32_t kNavButtons = (1u << kGamepadDpadUp) | (1u << kGamepadDpadDown) | (1u << kGamepadDpadLeft) | (1u << kGamepadDpadRight) |
                                 (1u << kGamepadSouth) | (1u << kGamepadEast);

void add(UiNavigation::Nav& to, const UiNavigation::Nav& n) {
    to.up |= n.up;
    to.down |= n.down;
    to.left |= n.left;
    to.right |= n.right;
    to.submit |= n.submit;
    to.cancel |= n.cancel;
}

}  // namespace

void uiDocumentParts(uint32_t camera, bool worldSpace, std::span<const UiScreenPart> parts, std::vector<int>& out) {
    out.clear();
    if (parts.empty()) {
        out.push_back(-1);
        return;
    }
    if (camera != 0) {
        for (size_t i = 0; i < parts.size(); ++i)
            if (parts[i].camera == camera) out.push_back(static_cast<int>(i));
        return;
    }
    const bool screenCamera = parts[0].x <= 0.0f && parts[0].y <= 0.0f && parts[0].width >= 1.0f && parts[0].height >= 1.0f;
    if (worldSpace && !screenCamera) {
        for (size_t i = 0; i < parts.size(); ++i) out.push_back(static_cast<int>(i));
        return;
    }
    out.push_back(-1);
}

void UiNavigation::read(const InputState& in, float dt, bool keysIn) {
    keys_ = {};
    keysTaken_ = false;
    for (int src = 0; src < kSources; ++src) {
        padsTaken_[src] = false;
        pads_[src] = {};
        const float* axes = src == 0 ? in.gamepadAxes : in.gamepads[src - 1].axes;
        const uint32_t pressed = src == 0 ? in.gamepadPressed : in.gamepads[src - 1].pressed;
        const float sx = axes[kGamepadLeftX], sy = axes[kGamepadLeftY];
        auto edge = [](float now, float before, float dir) { return now * dir > 0.5f && before * dir <= 0.5f; };
        bool up = edge(sy, stickY_[src], 1), down = edge(sy, stickY_[src], -1), left = edge(sx, stickX_[src], -1), right = edge(sx, stickX_[src], 1);
        // held: repeat every 0.15 s after 0.4 s
        if (std::fabs(sx) > 0.5f || std::fabs(sy) > 0.5f) {
            repeat_[src] += dt;
            if (repeat_[src] > 0.4f) {
                repeat_[src] -= 0.15f;
                up |= sy > 0.5f;
                down |= sy < -0.5f;
                left |= sx < -0.5f;
                right |= sx > 0.5f;
            }
        } else {
            repeat_[src] = 0.0f;
        }
        stickX_[src] = sx;
        stickY_[src] = sy;
        if (!keysIn) continue;  // the gamepads count while the view has focus, like the keys
        auto pad = [&](uint32_t b) { return (pressed & (1u << b)) != 0; };
        Nav& n = pads_[src];
        n.up = pad(kGamepadDpadUp) || up;
        n.down = pad(kGamepadDpadDown) || down;
        n.left = pad(kGamepadDpadLeft) || left;
        n.right = pad(kGamepadDpadRight) || right;
        n.submit = pad(kGamepadSouth);
        n.cancel = pad(kGamepadEast);
    }
    if (keysIn) {
        keys_.up = in.pressedOrRepeated(kKeyUp);
        keys_.down = in.pressedOrRepeated(kKeyDown);
        keys_.left = in.pressedOrRepeated(kKeyLeft);
        keys_.right = in.pressedOrRepeated(kKeyRight);
        keys_.submit = in.pressed[kKeyReturn] || in.pressed[kKeyPadEnter] || in.pressed[kKeySpace];
        keys_.cancel = in.pressed[kKeyEscape] != 0;
    }
}

UiNavigation::Nav UiNavigation::forPlayer(int player) const {
    Nav nav;
    if (player <= 0 && !keysTaken_) add(nav, keys_);
    const int src = source(player);
    if (src >= 0 && !padsTaken_[src]) add(nav, pads_[src]);
    return nav;
}

void UiNavigation::used(int player) {
    if (player <= 0) keysTaken_ = true;
    const int src = source(player);
    if (src == 0) {
        for (bool& taken : padsTaken_) taken = true;  // every gamepad
    } else if (src > 0) {
        padsTaken_[src] = true;
        padsTaken_[0] = true;  // (its presses are in the single fields too)
    }
}

void UiNavigation::apply(InputState& in) const {
    if (keysTaken_)
        for (int k : {kKeyUp, kKeyDown, kKeyLeft, kKeyRight, kKeyReturn, kKeyPadEnter, kKeyEscape, kKeySpace}) in.pressed[k] = 0;
    bool all = true;
    for (bool taken : padsTaken_) all &= taken;
    if (all) {
        in.takeGamepadPresses(kNavButtons);  // a menu of any player used them: no gamepad's presses reach the game
        return;
    }
    for (int i = 0; i < InputState::kMaxGamepads; ++i)
        if (padsTaken_[1 + i]) {
            in.gamepads[i].pressed &= ~kNavButtons;  // that player's menu used them
            in.gamepadPressed &= ~kNavButtons;       // (the single fields have them too)
        }
}

}  // namespace me::ui
