#pragma once
// Colors by what they mean, from the current theme. Windows of the editor and of packages take every color
// they draw with from here (or from ImGui's style), never from a number in the code: a light theme, a
// high-contrast one or the user's own then change every panel.
//
//   dl->AddLine(a, b, ui::color(ui::Role::Playhead), 1.5f);
//   dl->AddRectFilled(p0, p1, ui::seriesColor(track, 0.55f));
//   dl->AddRectFilled(headMin, headMax, ui::hueFill(ui::Hue::Blue));        // a node's header
//   dl->AddText(at, ui::color(ui::Role::OnFill), title);                    // its title
//   view.line(a, b, ui::overlayColor(ui::Hue::Cyan));                       // a gizmo over the scene
//
// Which one:
//   a meaning shared by many windows (selection, an error, a grid line)   -> color(Role)
//   one of a family told apart by color (asset types, node categories)    -> hueColor / hueFill(Hue)
//   the n-th of a row with no meaning of its own (tracks, series)         -> seriesColor(n)
//   something drawn over a picture of the game (the Scene view)           -> overlayColor(Hue), Role::Picture*
//   the data type of a port in a graph, a token of code                   -> portColor, syntaxColor
// A color that is data (a light's color, a material's swatch, a gradient's key) is not a theme color: it
// stays what the data says.
#include <imgui.h>

namespace me::editor::ui {

enum class Role {
    Accent,     // selection, active toggles, links (the theme's accent)
    Text,
    TextDim,
    Good,       // success, running, in range
    Warn,       // attention, a marker of a value
    Bad,        // errors, clipping, recording
    Info,       // a note, a hint: neither good nor bad
    Playhead,   // where time is on a timeline
    Loop,       // loop regions and their handles
    Selection,  // the outline of what is selected on a canvas
    Highlight,  // a selected or hot mark where the accent would be lost among colors: a key, a node's border,
                // a link being dragged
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
    // Areas drawn by hand inside a window.
    Canvas,     // the ground of an area you work on: a graph, a timeline, a curve view
    Paper,      // the ground under text you edit: code
    NodeBack,   // the body of a node or a card that lies on a canvas
    NodePart,   // a part of a node with its own box: a block inside a context
    NodePartHead,  // the title bar of such a part
    Outline,    // the edge of a node, a key, a swatch when nothing else colors it
    Shadow,     // under a node that floats over the canvas
    Shade,      // over the part of an area that is out of range (after a clip's end) or switched off
    OnFill,     // text and marks on a filled shape of a hue (hueFill): a node's header, a banner
    OnSignal,   // text and marks on a bright signal: the "!" of a warning sign, a label on a profiler's zone
    // How a transparent color is shown: a checkerboard under it, the same in every theme (it is read like a
    // picture, not like a panel).
    Checker,
    CheckerAlt,
    // A picture's area (a view of the game, a preview) is dark whatever the theme: what surrounds the picture
    // inside its window and what is drawn over it.
    PictureBack,     // the bars around a picture that does not fill its window
    PictureText,     // a message over the picture ("No cameras rendering")
    PictureTextDim,  // its hint
    PictureMark,     // a line, a point, a handle over the picture
    PictureShade,    // a plate under marks and text over the picture
    // The stand-in for the game behind a UI that is being designed (a gradient from Stage down to StageDeep):
    // dark in every theme, game UIs are made to lie on a game's picture.
    Stage,
    StageDeep,
};

ImU32 color(Role role, float alpha = 1.0f);
ImVec4 colorVec(Role role, float alpha = 1.0f);

// One of a row of colors that tell things apart (tracks, graph series, categories), readable on the theme's
// background. The same index is the same color everywhere.
ImU32 seriesColor(int index, float alpha = 1.0f);

// A family of color, for things that are told apart by a color with a name: the kind of an asset or of an
// entity, the category of a node, the state of an agent. The code says which family, the theme what it looks
// like in each use.
enum class Hue { Red, Coral, Orange, Amber, Yellow, Sand, Lime, Green, Teal, Cyan, Sky, Blue, Indigo, Violet, Magenta, Pink, Steel, Gray };

// Lines, icons and text of that hue on the theme's background.
ImU32 hueColor(Hue hue, float alpha = 1.0f);
ImVec4 hueColorVec(Hue hue, float alpha = 1.0f);
// A filled shape of that hue that carries text in Role::OnFill: a node's header, a state's box, a banner.
ImU32 hueFill(Hue hue, float alpha = 1.0f);
// A gizmo of that hue over a picture of the game (the Scene view): the picture does not follow the theme, so
// neither does this.
ImU32 overlayColor(Hue hue, float alpha = 1.0f);
// seriesColor for things drawn over a picture.
ImU32 overlaySeriesColor(int index, float alpha = 1.0f);

// The data type a port of a graph carries (its pin and its wires): the same type has the same color in every
// graph editor.
enum class Port { Scalar, Vector2, Vector3, Vector4, Boolean, Matrix, Texture, Flow, Mask, Curve, Other };
ImU32 portColor(Port port, float alpha = 1.0f);

// What a token of code is.
enum class Syntax {
    Plain,
    Keyword,
    ControlKeyword,
    Comment,
    DocComment,
    String,
    StringEscape,
    Number,
    Preprocessor,
    Excluded,   // code a preprocessor condition leaves out
    Type,       // classes, structs, delegates
    Interface,  // interfaces, enums, type parameters
    Method,
    Variable,   // fields, properties, events, locals, parameters
    Constant,   // constants and enum members
    Label,
};
ImU32 syntaxColor(Syntax syntax, float alpha = 1.0f);

}  // namespace me::editor::ui
