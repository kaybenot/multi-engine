#pragma once
// Curves (Spline components, me/world/Spline.h) in the editor: their points and handles in the scene view and the
// inspector, and the tools for AI assistants. It uses the hooks of a package and is always there, like the component.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/ScenePoints.h"
#include "me/editor/SceneTools.h"
#include "me/world/Spline.h"

namespace me::editor {

class SplineEditor final : public EditorPackage {
public:
    // ground: the nearest hit of a world ray with the ground (terrains), in meters along it. staysOnGround: this entity's
    // points are always dragged over it (EditorPackage::splineOnGround).
    SplineEditor(std::function<bool(Vec3 origin, Vec3 direction, float& along)> ground, std::function<bool(EntityId)> staysOnGround)
        : ground_(std::move(ground)), staysOnGround_(std::move(staysOnGround)) {}

    void registerPaletteTools(ScenePalette& palette) override;
    // A press on a point shown while Move, Rotate or Scale is active picks the Curve points tool.
    void sceneTool(SceneToolInput& view) override;
    void onPlayStarted() override { end(); }
    // Every curve of the scene, the selected one brighter with its directions. During play only the selected one.
    void drawSceneOverlay(const SceneOverlay& view) override;

    bool customizeField(const ComponentDesc& component, const FieldDesc& field, const uint8_t* data, FieldWidget& out) override;
    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& component) override;
    void drawMenu(Menu menu) override;  // Entity > Spline
    void registerTools(ToolRegistry& tools) override;

private:
    void createSpline();
    void points(SceneToolInput& view);
    bool handles(SceneToolInput& view, SplineShape& shape);  // of the picked point of a Bezier curve; true: changed
    bool drawHandles(SplineShape& shape, size_t point);      // the same in the inspector
    bool onGround() const;
    void end();                                              // a drag ends

    std::function<bool(Vec3, Vec3, float&)> ground_;
    std::function<bool(EntityId)> staysOnGround_;
    ScenePoints points_, ends_;
    EntityId edited_ = kInvalidEntity;  // whose points the handles are
};

}  // namespace me::editor
