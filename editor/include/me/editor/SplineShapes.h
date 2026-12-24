#pragma once
// Changing the curves of a scene (Spline components, me/world/Spline.h) from an editor library.
#include "me/core/Types.h"
#include "me/world/Spline.h"

namespace me::editor {

class EditorContext;

// The scene view's tool that edits the points and handles of the selected Spline (ScenePalette::activate).
inline constexpr const char* kSplineToolId = "core.spline";

// All points and handles of an entity's Spline (its kind, `closed` and `carryUp` stay). More than one component holds go to
// entities of their own (Spline::next), made and removed as needed.
void setSplineShape(EditorContext& context, World& world, EntityId spline, const SplineShape& shape);

}  // namespace me::editor
