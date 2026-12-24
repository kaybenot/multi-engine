#pragma once
// Joints on a path in the editor: where the joint may move in the scene view, and placing its body on the curve. The
// curves themselves (Spline) are the editor's own (editor/src/SplineEditor.h). A part of PhysicsEditor.
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Spline.h"

namespace me::editor {

class PathJointEditor {
public:
    void attach(EditorContext& context) { context_ = &context; }

    // Where a Path joint may move: its stretch of the curve, and the way from the body's anchor to it.
    void drawPath(const SceneOverlay& view, World& world, const Joint& joint, Vec3 anchor, ImU32 color);
    bool drawPathExtras(World& world, EntityId e, Joint& joint);  // below a Path joint's fields

private:
    // Puts a body on its path, `along` meters from the start; `turn`: also turned to look along it, else as it stands to it now.
    void putOnPath(World& world, EntityId body, const Joint& joint, const PlacedSpline& path, float along, bool turn);

    EditorContext* context_ = nullptr;
};

}  // namespace me::editor
