#pragma once
// The modeler's icons: line drawings on a 24 x 24 grid (written like SVG paths), drawn with
// ImDrawList so they stay sharp at any size and take the theme's colors.
#include <cstdint>

#include <imgui.h>

namespace me::modeler {

enum class ModelerIcon : uint8_t {
    Select, Marquee, Box, Cylinder, Cone, Sphere, Stairs, Ramp, Arch, Plane, Door, Pipe, Torus, Polygon,
    Cut, Measure, Paint, Boolean, Mirror, Merge,
    Object, Vertex, Edge, Face,
    Extrude, Inset, Bevel, Subdivide, LoopCut, Knife, Bridge, Weld, Flip, Detach, Fill, Delete, Triangulate, Connect, Collapse,
    Uv, Pivot, Grid, Magnet, Export, Dots, Grow, Shrink, Loop, Ring, Similar,
    Count
};

void drawModelerIcon(ImDrawList* draw, ModelerIcon icon, ImVec2 center, float size, ImU32 color, float thickness = 0.0f);

// A square icon button (`active`: drawn pressed). Returns true when clicked.
bool iconButton(const char* id, ModelerIcon icon, const char* tooltip, bool active = false, float size = 0.0f);
// A button with an icon and a label, `width` 0: as wide as its content, -1: the whole row.
bool iconTextButton(const char* label, ModelerIcon icon, const char* tooltip = nullptr, bool active = false, float width = 0.0f);

}  // namespace me::modeler
