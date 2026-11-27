#pragma once
// Colors by what they mean, from the current theme. Windows of the editor and of packages take every color
// they draw with from here (or from ImGui's style), never from a number in the code: a light theme, a
// high-contrast one or the user's own then change every panel.
//
//   dl->AddLine(a, b, ui::color(ui::Role::Playhead), 1.5f);
//   dl->AddRectFilled(p0, p1, ui::seriesColor(track, 0.55f));
#include <imgui.h>

namespace me::editor::ui {

enum class Role {
    Accent,     // selection, active toggles, links (the theme's accent)
    Text,
    TextDim,
    Good,       // success, running, in range
    Warn,       // attention, a marker of a value
    Bad,        // errors, clipping, recording
    Playhead,   // where time is on a timeline
    Loop,       // loop regions and their handles
    Selection,  // the outline of what is selected on a canvas
    Grid,       // minor lines of rulers and canvases
    GridMajor,
    Lane,       // the background of a track's lane
    LaneAlt,    // every other lane
    Waveform,   // the shape of a sound on a clip
    MeterBack,  // an empty level meter
    MeterLow,   // a meter's safe range
    MeterMid,   // close to full scale
    MeterHigh,  // over it
    Handle,     // small things to drag: fade handles, curve points
    // A picture's area (a view of the game, a preview) is dark whatever the theme: what surrounds the picture
    // inside its window and the text written over it.
    PictureBack,     // the bars around a picture that does not fill its window
    PictureText,     // a message over the picture ("No cameras rendering")
    PictureTextDim,  // its hint
};

ImU32 color(Role role, float alpha = 1.0f);
ImVec4 colorVec(Role role, float alpha = 1.0f);

// One of a row of colors that tell things apart (tracks, graph series, categories), readable on the theme's
// background. The same index is the same color everywhere.
ImU32 seriesColor(int index, float alpha = 1.0f);

}  // namespace me::editor::ui
