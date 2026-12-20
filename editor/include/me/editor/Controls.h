#pragma once
// Controls for values with a unit, as sound and music tools have them (and any editor window may use): a knob and a
// slider that show a value in its unit ("1.25 kHz", "-6.0 dB", "120 ms"), follow a scale (linear, logarithmic for
// frequencies and times, decibels) and behave the same everywhere:
//
//   drag             up / right raises it (a knob: vertical drag; a slider: horizontal)
//   Shift + drag     ten times finer
//   mouse wheel      one step (Shift: a tenth of a step) while hovered
//   double-click     back to the default value
//   Ctrl + click     type a value (with or without its unit: "2k", "-6", "250 ms")
//
// `modulated` (not NaN): the value it has now when something moves it (automation, a modulator); it is drawn as a
// second mark next to the value that is set, so the base value and what is heard are both visible. The control is
// one ImGui item: after it, IsItemClicked(ImGuiMouseButton_Right) and friends work for a context menu.
#include <cmath>
#include <string>

#include <imgui.h>

namespace me::editor::ui {

enum class ValueScale : unsigned char { Linear, Log, Decibel };

struct ValueSpec {
    float min = 0.0f;
    float max = 1.0f;
    float defaultValue = 0.0f;
    ValueScale scale = ValueScale::Linear;
    const char* unit = "";  // "Hz", "dB", "ms", "s", "%", "st", "ct", "x" or "" (a plain number)
    int decimals = -1;      // -1: chosen by the size of the value
    bool integer = false;   // whole numbers only
};

// The value as text with its unit: thousands of Hz become kHz, seconds below 1 s become ms, "%" shows 0..1 as
// 0..100, a value at the bottom of a decibel range is "-inf".
std::string formatValue(float value, const ValueSpec& spec);
// Text typed by a user to a value (the unit may be left out; "k" multiplies by 1000; "%" divides by 100 when the
// spec's unit is "%"). False when it is not a number.
bool parseValue(const char* text, const ValueSpec& spec, float& value);
// Where a value sits between the spec's ends (0..1) along its scale, and back.
float valueToNormal(float value, const ValueSpec& spec);
float normalToValue(float normal, const ValueSpec& spec);

// A round knob with its label under it and the value in it. `size`: the diameter (0 = 2.6 lines of text).
bool knob(const char* label, float* value, const ValueSpec& spec, float size = 0.0f, float modulated = NAN);
// A horizontal slider filled up to the value, the value and unit written on it, the label after it (no label
// for "##id"). `width` 0: the item width.
bool valueSlider(const char* label, float* value, const ValueSpec& spec, float width = 0.0f, float modulated = NAN);

}  // namespace me::editor::ui
