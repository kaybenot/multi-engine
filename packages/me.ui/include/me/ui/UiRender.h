#pragma once
// Drawing UI documents with Dear ImGui's draw lists (package me.ui): rounded boxes, borders, soft
// shadows, images (stretched, fitted, filled, 9-sliced), text in any font asset at any size (ImGui
// 1.92 bakes glyphs on demand, so text stays sharp at every scale), clipping and scrolling. The game
// client draws over its window, the editor over the Game view and in the UI Builder.
#include <unordered_map>

#include <imgui.h>

#include "me/ui/UiInstance.h"

namespace me::render {
class SceneRenderer;
struct SceneView;
struct ViewOverlay;
}  // namespace me::render

namespace me::ui {

class UiWorld;

// Fonts (the default ImGui font, or .ttf / .otf assets loaded once) and textures (through the
// renderer), plus text measuring for layouts. One per process.
class ImGuiResources final : public UiResources {
public:
    static ImGuiResources& instance();

    Vec2 measureText(AssetId font, float size, std::string_view text, float wrapWidth) override;
    void wrapLines(AssetId font, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) override;
    float lineHeight(AssetId font, float size) override;
    float ascent(AssetId font, float size) override;
    bool imageSize(AssetId image, Vec2& out) override;

    ImFont* font(AssetId id);
    // An ImGui texture for a texture asset (null when it is not there).
    ImTextureID texture(AssetId id, Vec2* size = nullptr);
    void setRenderer(render::SceneRenderer* renderer) { renderer_ = renderer; }
    render::SceneRenderer* renderer() const { return renderer_; }
    // The texture view behind an ImTextureID that texture() gave or of a masked layer (0: not one of them), for UI drawn into render textures.
    uint64_t textureView(ImTextureID id) const;

private:
    std::unordered_map<AssetId, ImFont*> fonts_;
    std::unordered_map<AssetId, bool> failedFonts_;
    struct Picture {
        AssetId asset = 0;
        render::SceneRenderer* renderer = nullptr;
        uint64_t view = 0;     // rhi::TextureView
        uint64_t texture = 0;  // of ImGui (uiAddTexture)
    };
    std::unordered_map<uint64_t, Picture> textures_;  // by GpuResources::textureSerial (handles of views are used again)
    render::SceneRenderer* renderer_ = nullptr;
};

struct DrawParams {
    ImDrawList* draw = nullptr;
    ImVec2 origin;        // screen position of document point (0, 0)
    float scale = 1.0f;   // screen units per document unit
    float opacity = 1.0f;
    ImVec4 clip{-1e9f, -1e9f, 1e9f, 1e9f};  // nothing is drawn outside (screen)
    float pixels = 0.0f;  // target pixels per screen unit (soft masks are drawn at them); 0: the window's framebuffer scale
    bool hoverCharts = false;  // charts show the values under the mouse even when the document takes no pointer (previews)
};

// Lays out (if needed) and draws one document.
void drawInstance(UiInstance& ui, const DrawParams& params);

// Everything a world shows in a view: screen-space documents over it, world-space ones at their
// entities (with the view's camera). Remembers where each was drawn (pointer input).
void drawWorld(UiWorld& world, const render::ViewOverlay& view);

}  // namespace me::ui
