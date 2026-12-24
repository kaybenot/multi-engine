#pragma once
// The Game view (GameView.cpp): what a player sees, through the active camera entity of a client (play mode) or of the
// edited scene (edit mode). In play mode it is the player's window: it has the keyboard, mouse and gamepad while it has focus.
#include <cstdint>
#include <functional>
#include <vector>

#include <imgui.h>

#include "PanelContext.h"
#include "me/core/Input.h"
#include "me/render/ClientFrame.h"
#include "me/render/InputCollector.h"
#include "me/render/SceneRenderer.h"

struct SDL_Window;
union SDL_Event;

namespace me {
class ClientHost;
class World;
}  // namespace me

namespace me::render {
class GameWarmup;
}

namespace me::editor {

class GameViewPanel final : public Panel {
public:
    // frame: the frame's steps, shared with a built client; this view's camera, cut, items and drawing are in it.
    GameViewPanel(PanelContext& context, render::ClientFrame& frame) : Panel(context), frame_(frame) {}
    struct Host {
        std::function<SDL_Window*()> window;              // the editor's: the cursor and text input are its
        std::function<ImGuiID()> sceneDock;               // where the Scene view is: this one opens as a tab next to it
        std::function<render::GameWarmup*()> warmup;      // the shader warm-up of play mode (null: none)
        // Runs `fn`, turning an exception into an error message (EditorApp::guard).
        std::function<void(const char* what, const std::function<void()>& fn)> guard;
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

    // ---- which client it shows
    int clientIndex() const { return client_; }  // 0-based
    void showClient(int index) { client_ = index; }
    ClientHost* shownClient();  // play mode, or null
    World* shownWorld();   // its world; in edit mode the edited scene

    // ---- the picture
    void createTarget();   // the view draws with the Scene view's renderer (meshes, materials) into a target of its own
    void releaseTexture();
    void updateTarget();   // once a frame, before the UI: the size asked for last frame
    void render(rhi::CommandList& cmd, uint32_t frameIndex);
    render::SceneRenderer::TargetHandle target() const { return target_; }
    ImVec2 size() const { return size_; }  // in pixels
    float aspect() const { return requestedSize_.y > 0 ? requestedSize_.x / requestedSize_.y : 16.0f / 9.0f; }
    bool visible() const { return visible_; }  // drawn this frame (hidden tabs are not rendered)

    // ---- the game's input
    void playStarted();
    void playStopping();  // the keyboard, mouse and motors are the editor's again
    void handleEvent(const SDL_Event& event);  // every event of the editor's window
    // True for an event only the game gets while the view has the input: ImGui never sees it.
    bool takesEvent(const SDL_Event& event) const;
    void updateInput();     // before the game's step: the client shown gets the input, every other none
    void applyRequests();   // after it: what the game asked for (cursor, text input, rumble)

private:
    // The people on the client's screen (me/runtime/LocalPlayers.h): the others' views; returns the first one's part.
    CameraViewport players(std::vector<render::ClientFrame::OtherView>& others);
    void releaseInput();  // the keyboard and mouse are the editor's again
    void applyCursor();   // the cursor follows what the game asked for, inside the view

    Host host_;
    render::ClientFrame& frame_;
    int client_ = 0;
    int aspect_ = 0;  // 0 free, 1 16:9, 2 16:10, 3 4:3, 4 21:9
    render::SceneRenderer::TargetHandle target_ = 0;
    uint64_t texture_ = 0;  // ImGui texture (uiAddTexture)
    rhi::TextureView textureView_ = {};
    ImVec2 origin_{0, 0};
    ImVec2 size_{0, 0};
    ImVec2 requestedSize_{640, 360};
    bool visible_ = false;

    InputState playInput_{};  // the view's keyboard / mouse / gamepad
    render::InputCollector input_;
    bool focused_ = false;
    // Shift+Esc, or the editor's window lost the keyboard: the game has no input until a click into the view
    bool released_ = false;
    bool hovered_ = false;  // the cursor is over the image (a free cursor's clicks and wheel count there only)
};

}  // namespace me::editor
