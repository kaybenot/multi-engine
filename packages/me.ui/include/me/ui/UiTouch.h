#pragma once
// Fingers on the game's UI (package me.ui), without a world or ImGui so the tests can run it.
//
// Every finger belongs to one owner from where it came down until it is lifted:
//   - a control that plays an input action (a Joystick, a Button with an action): any number of them at once;
//   - other UI (a menu's button, a slider, a panel): one finger at a time is the pointer of the documents, as the mouse
//     is; it does not have to be the first finger, so a button works while a thumb holds the stick;
//   - the game: the only fingers it sees (InputState::touches), so the first of them is its primary touch and
//     Touch/Delta turns the camera whatever the other thumb does.
// SDL also moves the mouse with the first finger. While the UI has that finger the game does not see the mouse either.
#include <cstdint>
#include <vector>

#include "me/core/Input.h"
#include "me/ui/UiModel.h"

namespace me::ui {

enum class UiTouchOwner : uint8_t { Game, Pointer, Control };

// What the documents do with fingers (positions in the units of InputState::mouseX).
class UiTouchTarget {
public:
    virtual ~UiTouchTarget() = default;
    // A finger came down: whose is it? A control takes hold of it here.
    virtual UiTouchOwner land(uint32_t finger, Vec2 p) = 0;
    // A finger of a control moved, or was lifted (canceled: it is gone without that, no click).
    virtual void move(uint32_t finger, Vec2 p) = 0;
    virtual void lift(uint32_t finger, Vec2 p, bool canceled) = 0;
};

class UiTouches {
public:
    // The pointer the documents get this frame, instead of the mouse, while there are fingers on the screen.
    struct Pointer {
        bool touching = false;   // there are fingers: the mouse is one of them
        bool present = false;    // one of them is the pointer
        Vec2 position;
        bool down = false, pressed = false, released = false;
        bool ownsMouse = false;  // the finger that moves the mouse is the UI's: hidden from the game
    };
    // Once a frame, before the documents' input: gives new fingers their owner, moves the controls, and takes the UI's
    // fingers out of the state.
    Pointer update(InputState& in, UiTouchTarget& target);

private:
    struct Finger {
        uint32_t id = 0;
        UiTouchOwner owner = UiTouchOwner::Game;
        bool seen = false;
    };
    Finger* find(uint32_t id);
    std::vector<Finger> fingers_;
    uint32_t pointer_ = 0;  // the finger that is the documents' pointer, 0 = none
    uint32_t mouse_ = 0;    // the finger SDL moves the mouse with, 0 = none
};

}  // namespace me::ui
