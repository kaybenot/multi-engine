#pragma once
// The Scene view (SceneView.cpp): the edited world, or the viewed one of play mode, through the editor's own camera, with
// picking, the gizmo, the palette's tools, what packages draw over the scene, and assets dropped into it.
#include <cstdint>
#include <functional>
#include <vector>

#include <imgui.h>

#include "EditorCamera.h"
#include "PanelContext.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/render/SceneRenderer.h"

namespace me {
class World;
}

namespace me::render {
class AppWindow;
}

namespace me::editor {

class EditorScenePalette;

class SceneViewPanel final : public Panel {
public:
    SceneViewPanel(PanelContext& context, EditorScenePalette& palette) : Panel(context), palette_(palette) {}
    struct Host {
        std::function<void()> playWorldItems;  // the menu items that choose the play world to look at (shared with the Hierarchy)
        std::function<void(AssetId asset, Vec3 position)> placeAsset;
        std::function<float()> gameAspect;  // of the Game view: a selected camera shows what it sees
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

    void registerTransformTools();  // Move, Rotate, Scale: the first group of the palette
    EditorCamera& camera() { return camera_; }
    void focusOn(EntityId e);     // the camera goes to it, framed by its size when it was drawn last frame
    Vec3 placementPoint() const;  // in front of the camera, on the ground
    ImGuiID dockId() const { return dockId_; }

    // ---- what is where (UI pixels)
    ImVec2 size() const { return size_; }
    ImVec2 pointAt(float u, float v) const { return {origin_.x + u * size_.x, origin_.y + v * size_.y}; }  // 0..1 across the view
    EntityId pickWithIcons(ImVec2 mouse) const;  // the nearest entity under the mouse; icons are on top of the scene
    // What lies inside a rectangle (box selection): models by the center of their bounds, the others by their icon.
    // Locked entities are left out.
    std::vector<EntityId> entitiesInRect(ImVec2 lo, ImVec2 hi) const;

    // ---- the picture
    void updateTarget(render::AppWindow& window);  // once a frame, before the UI: the size asked for last frame
    void collect();  // what is drawn this frame (also when the view is hidden: picking and focusOn use it)
    void render(rhi::CommandList& cmd, uint32_t frameIndex);
    bool visible() const { return visible_; }  // drawn this frame (hidden tabs are not rendered)

    // The nearest hit of EditorPackage::raycastScene over every package (terrains, ...).
    bool packageRaycast(Vec3 origin, Vec3 direction, float& distance, EntityId& entity) const;

private:
    struct DrawRef {  // what was drawn last frame (for picking)
        EntityId entity;
        render::MeshHandle mesh;
        render::SceneInstance instance;
        bool marker;  // ServerOnly entity (drawn as a marker with its name)
        bool deformed = false;  // its vertices are not where the mesh has them (cloth): the bounds they have now
        Vec3 boundsMin, boundsMax;
    };
    struct SceneIcon {  // a light, a camera or an entity without a model in the overlay
        EntityId entity;
        ImVec2 screen;
    };

    void drawToolbar();
    bool drawGizmo();
    // Entities that nothing renders (no Model, not a light or camera, not drawn by a package): a small icon at their
    // position, clickable like a light's. Gizmos menu: "Show entity icons".
    void drawEntityIcons(World& world, ImDrawList* draw);
    render::SceneView currentView() const;  // camera + lighting right now
    bool overlayProject(Vec3 world, ImVec2& screen) const;  // false when behind or far off screen
    bool viewportRay(ImVec2 mouse, Vec3& origin, Vec3& direction) const;
    Vec3 groundPointUnder(ImVec2 mouse) const;
    EntityId pick(ImVec2 mouse) const;
    void drawnBounds(const DrawRef& ref, Vec3& min, Vec3& max) const;  // in model space

    EditorScenePalette& palette_;
    Host host_;
    EditorCamera camera_;
    bool flying_ = false;

    uint64_t texture_ = 0;  // ImGui texture (uiAddTexture)
    bool active_ = false;   // hovered or focused: the view's keys count
    ImVec2 size_{0, 0};
    ImVec2 requestedSize_{640, 360};
    ImVec2 origin_{0, 0};
    ImGuiID dockId_ = 0;
    bool visible_ = false;

    render::Mat4 lastViewProj_;
    render::SceneView frameView_;  // camera of this frame, fixed before the overlays are drawn
    bool frameViewValid_ = false;
    std::vector<render::DrawItem> drawItems_;
    std::vector<DrawRef> drawn_;
    std::vector<SceneIcon> icons_;  // drawn this frame, for picking

    int gizmoOperation_ = 0;  // 0 move, 1 rotate, 2 scale (the palette's transform tool last used)
    bool gizmoLocal_ = false;
    bool gizmoWasUsing_ = false;
    bool snap_ = false;
    float snapMove_ = 1.0f, snapAngle_ = 15.0f, snapScale_ = 0.1f;
    bool boxSelecting_ = false;
    ImVec2 boxStart_{0, 0};
    bool showHiddenEntities_ = false;
    render::SceneRenderer::ShadowDebugView shadowDebug_ = render::SceneRenderer::ShadowDebugView::None;  // Draw mode
};

}  // namespace me::editor
