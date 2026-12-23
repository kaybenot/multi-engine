#pragma once
// Masks of any shape (package me.ui, ElementDesc::mask): an element with a mask shows itself and its children only
// inside a shape - round avatars, a circular minimap, a hexagon, a star. The shape is an outline in document units;
// a sharp one cuts the triangles that the element's subtree emitted against it (UiRender.cpp), so every element type, text
// and images included, is masked without a shader or a stencil buffer: the same on every graphics backend, over the
// screen and in render textures. A soft edge or a picture as the mask needs pixels: the renderer draws such a subtree as
// a layer (me/render/UiTexture.h). Hit tests use the exact shape (maskContains): a click outside it goes to what is below.
//
// No ImGui here: the outline and the cutting are plain geometry (tested by ui_tests).
#include <cstdint>
#include <span>
#include <vector>

#include "me/ui/UiInstance.h"
#include "me/ui/UiModel.h"

namespace me::ui {

// The outline of a mask on rect `r` (any units), with a positive signedArea, curves split finely enough for
// `pixelsPerUnit` (Rounded: `radius`, clamped to half the smaller side). Empty for MaskShape::None and for polygons with
// fewer than 3 points.
void maskOutline(const MaskDesc& mask, const Rect& r, float radius, float pixelsPerUnit, std::vector<Vec2>& out);
// Whether point p is inside the mask (the exact shape: no segments).
// An image mask is the whole rect here (only the renderer knows its picture); a soft edge fades inwards from the shape.
bool maskContains(const MaskDesc& mask, const Rect& r, float radius, Vec2 p);
// The UV of a mask image at the top left (x, y) and the bottom right (x + w, y + h) corner of a rect of `size` it fills by
// `mode`: outside 0..1 where the picture does not reach (Fit), a part of it where it is cut (Fill). `image`: its pixels.
Rect maskImageUv(ImageMode mode, Vec2 size, Vec2 image);

// Geometry the masks need, public for tests.
float signedArea(std::span<const Vec2> polygon);  // shoelace formula: > 0 for clockwise as seen on screen (y down)
bool isConvex(std::span<const Vec2> polygon);
bool pointInPolygon(std::span<const Vec2> polygon, Vec2 p);  // even-odd rule
// Triangles (3 indices each) of a simple polygon (edges do not cross; concave is fine), by ear clipping. False when the
// polygon is not simple: `out` then has the triangles found before it got stuck.
bool triangulatePolygon(std::span<const Vec2> polygon, std::vector<uint32_t>& out);

// Cuts triangles against an outline. A convex outline is one piece; a concave one is split into triangles first.
//
//   MaskClipper clipper;
//   clipper.setOutline(outline);
//   switch (clipper.clip(a, b, c, pieces)) { ... }   // pieces: convex polygons with each corner's weights of a, b, c
class MaskClipper {
public:
    struct Corner {
        Vec2 pos;
        float w[3] = {0, 0, 0};  // weights of the triangle's corners a, b, c (attributes interpolate with them)
    };
    struct Pieces {
        std::vector<Corner> corners;  // every piece's corners, one after the other
        std::vector<uint32_t> counts; // corners per piece (3 or more, convex)
        void clear() {
            corners.clear();
            counts.clear();
        }
    };
    enum class Result : uint8_t { Outside, Inside, Cut };

    void setOutline(std::span<const Vec2> outline);
    bool empty() const { return parts_.empty(); }
    // Inside: the whole triangle is in the mask (`out` untouched); Outside: nothing of it is; Cut: `out` has the parts
    // that are inside.
    Result clip(Vec2 a, Vec2 b, Vec2 c, Pieces& out);

private:
    struct Part {
        std::vector<Vec2> points;  // convex, positive signedArea
        Vec2 min, max;
    };
    std::vector<Part> parts_;
    Vec2 min_, max_;
    bool convex_ = false;
    std::vector<Corner> a_, b_;  // scratch polygons of the cutting
};

}  // namespace me::ui
