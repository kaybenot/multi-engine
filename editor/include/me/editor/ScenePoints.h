#pragma once
// Handles for the points of a line in the Scene view: curves (Spline) and their handles, roads and rivers (me.terrain). A tool gives it the points in world space every frame and applies the edit it gets back to its own data.
//
//   drag a point           moves it: over a horizontal plane (Shift: up and down), or over the ground the tool finds
//   drag a small diamond   a new point between two others
//   Ctrl+click             a new point at the end
//   Alt+click a point      removes it
//
// It holds the undo step while a point is dragged (EditorContext::holdUndoStep) and marks the scene as changed.
#include <cstddef>
#include <functional>
#include <span>

#include "me/core/Math.h"

namespace me::editor {

class EditorContext;
struct SceneToolInput;

struct ScenePointsOptions {
    bool closed = false;      // the last point is joined to the first: a diamond between them too
    size_t minPoints = 2;     // no removing below this
    size_t maxPoints = 0;     // no adding above this; 0 = no limit
    bool fixed = false;       // the points only move: none is added or removed (the handles of a curve)
    unsigned color = 0;       // of the points; 0 = the accent color
    bool append = true;       // Ctrl+click adds one at the end (off while another tool is active: Ctrl+click selects)
    // The ground under the mouse: points are dragged and added on it. Null: dragged on the horizontal plane they are on.
    std::function<bool(Vec3& hit)> ground;
    // Where the diamond after point i goes (on the curve). Null: halfway between the points.
    std::function<Vec3(size_t i)> between;
};

struct ScenePointsEdit {
    enum class Kind { None, Move, Insert, Remove };
    Kind kind = Kind::None;
    size_t index = 0;  // Insert: the new point's
    Vec3 position;     // world space
};

class ScenePoints {
public:
    explicit operator bool() const { return dragged_ >= 0; }  // a point is being dragged
    int picked() const { return picked_; }                    // the point last clicked (-1: none): the inspector marks it
    void pick(int index) { picked_ = index; }
    // Draws the handles and takes the mouse where it is over one. One edit per frame at most.
    ScenePointsEdit update(EditorContext& context, SceneToolInput& view, std::span<const Vec3> points, const ScenePointsOptions& options);
    // Ends a drag: another tool, another entity, play mode.
    void end(EditorContext& context);

private:
    int dragged_ = -1, picked_ = -1;
    float height_ = 0.0f;  // of the plane a point is dragged on
};

}  // namespace me::editor
