#pragma once
// Editing a me::Curve (me/core/Curve.h), the same in the inspector, in graphs and in packages' windows:
//
//   if (ui::curveField("falloff", curve)) save();              // a small plot; a click opens the editor
//   ui::curveEdit("curve", curve, {.xMin = 0, .xMax = 1});     // the editor itself, inside a window or a popup
//
// The editor: double-click adds a key, dragging moves keys and their tangent handles (Shift: also how far a handle
// reaches), Delete removes the selected ones, the right button has interpolation, tangents and what the curve does before
// and after its keys. The wheel zooms (Ctrl: only the horizontal axis), the middle button pans. Under it are the selected
// key's numbers, ready-made shapes and copy / paste as text, so a curve can go from any editor to any other.
#include <cmath>

#include <imgui.h>

#include "me/core/Curve.h"

namespace me::editor::ui {

struct CurveOptions {
    // Keys stay between these (min < max): 0..1 for a share of something. Otherwise anywhere.
    float xMin = 0.0f, xMax = 0.0f;
    float yMin = 0.0f, yMax = 0.0f;
    float yShownMin = 0.0f, yShownMax = 0.0f;  // values the editor shows at least when it opens (min < max): -40..12 dB of a volume
    const char* xLabel = nullptr;  // what is along the axis ("Life", translated)
    const char* emptyText = nullptr;  // what no keys mean (translated); else that it is 0 everywhere
    float marker = NAN;            // where the curve is read now (NAN: not shown)
    bool wrap = true;              // what it does before and after its keys can be set
    bool readOnly = false;
    bool compact = false;          // curveEdit: the canvas alone, everything under it is in the right button's menu
    ImVec2 size{0.0f, 0.0f};       // 0: the width there is, the height of a field (curveEdit: of twelve lines)
};

// Returns true when the curve changed.
bool curveField(const char* id, Curve& curve, const CurveOptions& options = {});
bool curveEdit(const char* id, Curve& curve, const CurveOptions& options = {});

// The curve drawn into a box, everything it does between its keys (or in options.xMin..xMax) visible.
void curvePlot(ImDrawList* draw, ImVec2 min, ImVec2 max, const Curve& curve, const CurveOptions& options = {});

}  // namespace me::editor::ui
