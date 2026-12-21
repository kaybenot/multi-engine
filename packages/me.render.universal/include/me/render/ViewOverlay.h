#pragma once
// Drawing on top of what a player sees, in screen space: the game's UI (package me.ui), debug
// text, ... A package whose runtime object (me::Package) also derives from ViewOverlayHooks is
// called by the game client (over its whole window) and by the editor's Game view (over the
// view, in play mode and in edit mode), once per frame, after the scene image was placed:
//
//   class UiPackage final : public Package, public render::ViewOverlayHooks {
//       void drawViewOverlay(const render::ViewOverlay& view) override { ... view.draw->AddRect(...) ... }
//   };
//
// It is called even when no camera draws (menus need none): `camera` is null then.
#include <cstddef>
#include <cstdint>

#include "me/packages/Package.h"

struct ImDrawList;

namespace me {
class World;
class ClientHost;
}  // namespace me

namespace me::render {

class SceneRenderer;
struct SceneView;

// A camera that draws on the screen this frame and its part of it (split screen, picture in picture).
struct ViewOverlayCamera {
    uint32_t camera = 0;                // its entity
    float x = 0.0f, y = 0.0f;           // its part of the view, 0..1 from the top-left corner
    float width = 1.0f, height = 1.0f;
    const SceneView* view = nullptr;    // what it sees
};

struct ViewOverlay {
    ImDrawList* draw = nullptr;
    float x = 0.0f, y = 0.0f;           // the view's top-left corner (ImGui coordinates)
    float width = 0.0f, height = 0.0f;  // its size (ImGui coordinates)
    // InputState mouse units per ImGui unit: the game client's input is in window pixels (the
    // framebuffer scale), the editor's Game view uses ImGui units (1).
    float inputScale = 1.0f;
    World* world = nullptr;             // what the view shows
    ClientHost* client = nullptr;       // whose view it is (null: the editor's edit mode)
    SceneRenderer* renderer = nullptr;  // textures (by asset id)
    const SceneView* camera = nullptr;  // what the camera sees (null: no camera draws)
    // Every camera on the screen and its part of it: the full-screen one first, then the smaller parts in drawing
    // order (split screen). Empty when no camera draws.
    const ViewOverlayCamera* cameras = nullptr;
    size_t cameraCount = 0;
    bool editor = false;                // the editor's Game view
    float dt = 0.0f;                    // seconds since the last frame
};

class ViewOverlayHooks {
public:
    virtual ~ViewOverlayHooks() = default;
    virtual void drawViewOverlay(const ViewOverlay& /*view*/) {}
};

// Calls every active package's hook (in dependency order).
inline void drawViewOverlays(const PackageSet& packages, const ViewOverlay& view) {
    packages.each<ViewOverlayHooks>([&](ViewOverlayHooks& h) { h.drawViewOverlay(view); });
}

}  // namespace me::render
