#pragma once
// Curves (Spline components) in the editor: their points in the scene view and the inspector, bodies placed on them
// (Path joints), and the tools for AI assistants. A part of PhysicsEditor.
#include <memory>
#include <string>
#include <vector>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/ScenePoints.h"
#include "me/editor/SceneTools.h"
#include "me/physics/SplineCurve.h"

namespace me::editor {

class SplineEditor {
public:
    void attach(EditorContext& context) { context_ = &context; }

    void registerPaletteTool(ScenePalette& palette);
    // Every frame: a press on a point shown while Move, Rotate or Scale is active picks the Curve points tool.
    void sceneTool(SceneToolInput& view);
    void end();  // a drag ends (play mode started)

    // Every curve of the scene, the selected one brighter with its directions. Not during play unless `all`.
    void drawCurves(const SceneOverlay& view, bool all);
    // Where a Path joint may move: its stretch of the curve, and the way from the body's anchor to it.
    void drawPath(const SceneOverlay& view, World& world, const Joint& joint, Vec3 anchor, ImU32 color);

    bool customizeSplineField(const FieldDesc& f, FieldWidget& out) const;
    bool drawInspector(World& world, EntityId e);                  // below a Spline's fields
    bool drawPathExtras(World& world, EntityId e, Joint& joint);  // below a Path joint's

    void createSpline();  // Entity > Spline: selected, with its tool active
    void registerTools(ToolRegistry& tools);

private:
    struct Placed {  // a curve in the world
        std::shared_ptr<const SplineCurve> curve;
        Vec3 position;
        Quat rotation;
        SplinePlace at(float distance) const;
        float closest(Vec3 point) const;
    };
    Placed placed(const World& world, EntityId spline);
    // All points of a spline; more than one component holds go to entities of their own, made and removed as needed.
    void setPoints(World& world, EntityId spline, const std::vector<SplinePoint>& points);
    // Puts a body on its path, `along` meters from the start; `turn`: also turned to look along it, else as it stands to it now.
    void putOnPath(World& world, EntityId body, const Joint& joint, const Placed& path, float along, bool turn);
    void points(SceneToolInput& view);

    EditorContext* context_ = nullptr;
    SplineCache curves_;
    ScenePoints handles_;
    EntityId edited_ = kInvalidEntity;  // whose points the handles are
};

}  // namespace me::editor
