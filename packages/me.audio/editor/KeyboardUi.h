#pragma once
// A piano keyboard to play an instrument in the editor: with the mouse (lower on a key: louder), or with the
// computer's keys while its window has the focus - Z S X D C V G B H N J M is an octave, Q 2 W 3 E R 5 T 6 Y 7 U the
// one above, as music programs do.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

namespace me::editor::audioui {

struct KeyPress {
    int key = 60;      // MIDI
    int velocity = 0;  // 1..127, 0: let go
};

// What the keyboard keeps between frames.
struct KeyboardView {
    int octave = 4;      // of the computer's lower row (4: Z is C4)
    int velocity = 100;  // of the computer's keys
    bool computerKeys = true;
    std::map<int, int> held;  // key -> what holds it: -1 the mouse, else an ImGuiKey
};

// Draws the keyboard in a rectangle of `size` and returns what was pressed and let go this frame. `focused`: the
// window has the keyboard. `sounding`: keys that play by themselves (the preview), lit too. `name`: a key's own name
// (a drum), or empty.
std::vector<KeyPress> keyboard(const char* id, KeyboardView& view, ImVec2 size, bool focused, const std::vector<int>& sounding = {},
                               const std::function<std::string(int)>& name = nullptr);
// The octave, the velocity and whether the computer's keys play, in one line.
void keyboardControls(KeyboardView& view);

}  // namespace me::editor::audioui
