#pragma once
// Fingers on the game's UI (package me.ui), without a world or ImGui so the tests can run it.
//
// Every finger belongs to one owner from where it came down until it is lifted:
//   - a control that plays an input action (a Joystick, a Button with an action): any number of them at once;
//   - other UI (a menu's button, a slider, a panel): the first finger on a document is that document's pointer, as the
//     mouse is, so two people press buttons on two in-game screens at once. One of these fingers is also the pointer of
//     the documents that have none of their own; it does not have to be the first finger on the screen, so a button
//     works while a thumb holds the stick;
//   - the game: the only fingers it sees (InputState::touches), so the first of them is its primary touch and
//     Touch/Delta turns the camera whatever the other thumb does.
// SDL also moves the mouse with the first finger. While the UI has that finger the game does not see the mouse either.
#include <cstdint>
#include <utility>
#include <vector>

#include "me/core/Input.h"
#include "me/ui/UiModel.h"

namespace me::ui {

enum class UiTouchOwner : uint8_t { Game, Pointer, Control };

// Whose a finger that came down is, and the document it is on (Pointer; 0: none).
struct UiTouchLanding {
    UiTouchLanding(UiTouchOwner o, uint32_t d = 0) : owner(o), document(d) {}
    UiTouchOwner owner;
    uint32_t document;
};

// What the documents do with fingers (positions in the units of InputState::mouseX).
class UiTouchTarget {
public:
    virtual ~UiTouchTarget() = default;
    // A finger came down: whose is it? A control takes hold of it here.
    virtual UiTouchLanding land(uint32_t finger, Vec2 p) = 0;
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
        bool shared = true;      // pointerOf(): it is also the pointer update() returned
    };
    // Once a frame, before the documents' input: gives new fingers their owner, moves the controls, and takes the UI's
    // fingers out of the state.
    Pointer update(InputState& in, UiTouchTarget& target);
    // The finger that came down on a document as its pointer, in the last update() (null: none is on it).
    const Pointer* pointerOf(uint32_t document) const;

private:
    struct Finger {
        uint32_t id = 0;
        UiTouchOwner owner = UiTouchOwner::Game;
        bool seen = false;
        uint32_t document = 0;  // it is this document's pointer
    };
    Finger* find(uint32_t id);
    std::vector<Finger> fingers_;
    std::vector<std::pair<uint32_t, Pointer>> documents_;  // each document's pointer this frame
    uint32_t pointer_ = 0;  // the finger that is the documents' pointer, 0 = none
    uint32_t mouse_ = 0;    // the finger SDL moves the mouse with, 0 = none
};

}  // namespace me::ui
