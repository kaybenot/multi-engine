// Game view: what a player sees, through the active camera entity of the world (a client's in
// play mode, the edited scene in edit mode), drawn by the game's own rules (no grid, no editor
// overlays). In play mode it is the player's window: keyboard, mouse and gamepad go to the client
// it shows while it has focus (click into it), like the game client's window does.
#include <algorithm>
#include <cmath>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_video.h>
#include <imgui.h>

#include "EditScene.h"
#include "GameViewPanel.h"
#include "PlayService.h"
#include "SceneService.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/netcode/NetComponents.h"
#include "me/render/AppWindow.h"
#include "me/render/GameWarmup.h"
#include "me/render/FrameGraphs.h"
#include "me/render/StreamingOverlay.h"
#include "me/render/ViewOverlay.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/PlaySession.h"

namespace me::editor {

ClientHost* GameViewPanel::shownClient() {
    PlayService& play = context_.play;
    if (!play.running() || play.session()->clientCount() == 0) return nullptr;
    // a test client's window: the client of the first player on it (the others on that screen are part of the picture)
    client_ = play.session()->screenOf(std::clamp(client_, 0, play.session()->clientCount() - 1));
    return &play.session()->client(client_);
}

CameraViewport GameViewPanel::players(std::vector<render::ClientFrame::OtherView>& others) {
    others.clear();
    if (!shownClient()) return {};
    PlaySession& session = *context_.play.session();
    CameraViewport first;
    for (int i : session.screenClients(client_)) {
        ClientHost& client = session.client(i);
        const ScreenPart part = session.screenPlayers(client_).view(session.localPlayerNumber(client));
        const CameraViewport viewport{part.x, part.y, part.width, part.height};
        if (i == client_) first = viewport;
        else others.push_back({&client.world(), &client, viewport, &session.loadingScreen(i)});
    }
    return first;
}

World* GameViewPanel::shownWorld() {
    if (context_.play.running()) {
        ClientHost* client = shownClient();
        return client ? &client->world() : nullptr;
    }
    return context_.project() ? &context_.scenes.scene().world() : nullptr;
}

void GameViewPanel::handleEvent(const SDL_Event& event) {
    SDL_Window* window = host_.window();
    if (!context_.play.running()) return;
    // The editor's window lost the keyboard (Alt+Tab, another application): the game lets go as well.
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) releaseInput();
    // Gamepads are opened whatever has focus; keys and buttons only count for the focused Game view.
    if (event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        input_.handleEvent(event, playInput_);
        return;
    }
    if (!focused_) return;
    // Play mode started while another application was in front (a tool): the mouse passing over the editor is not the game's.
    if (window && !(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS)) return;
    // Shift+Esc: the one way out by keyboard. The game does not see this Esc (it would open its menu).
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE && (event.key.mod & SDL_KMOD_SHIFT)) {
        releaseInput();
        return;
    }
    // A free cursor: a click or the wheel over another panel is the editor's (the click moves the focus there).
    if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_WHEEL) && !input_.cursorLocked() && !hovered_) return;
    input_.handleEvent(event, playInput_);
}

void GameViewPanel::releaseInput() {
    if (!focused_) return;
    released_ = true;  // until a click into the view (draw)
    focused_ = false;  // from this event on; updateInput lets go of what is held and frees the cursor
}

bool GameViewPanel::takesEvent(const SDL_Event& event) const {
    // While the Game view has the input the keyboard is the game's alone, and so is the mouse while the game locked
    // the cursor: Tab does not walk the editor's widgets, and the hidden cursor does not hover or click the panels
    // next to the view. Releases always reach ImGui, so nothing stays held in the editor.
    switch (event.type) {
        case SDL_EVENT_KEY_DOWN: {
            // the editor's play mode keys keep working: F5 / Ctrl+P stop, F6 / Ctrl+Shift+P pause (Menus.cpp)
            const SDL_Scancode key = event.key.scancode;
            return focused_ && !(key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F6 || (key == SDL_SCANCODE_P && (event.key.mod & SDL_KMOD_CTRL)));
        }
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING: return focused_;
        // (as long as the lock is on, also in the frame the game lets go: the positions are the hidden cursor's)
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_WHEEL: return input_.cursorLocked();
        default: return false;
    }
}

void GameViewPanel::applyCursor() {
    // the view's image in the window (ImGui's coordinates are the window's: no extra viewports)
    const SDL_Rect view{static_cast<int>(origin_.x), static_cast<int>(origin_.y), static_cast<int>(size_.x), static_cast<int>(size_.y)};
    input_.applyCursor(host_.window(), playInput_, &view);
}

void GameViewPanel::updateInput() {
    SDL_Window* window = host_.window();
    PlayService& play = context_.play;
    // The client in the Game view gets the input; every other client none.
    ClientHost* target = shownClient();
    if (target != play.inputClient()) {
        PlaySession& session = *play.session();
        for (int i = 0; i < session.clientCount(); ++i)
            if (session.screenOf(i) == i) session.setScreenInput(i, i == client_ && target ? &playInput_ : nullptr);
        play.setInputClient(target);
        playInput_.clear();
    }
    const bool focused = focused_ && !ImGui::GetIO().WantTextInput;
    if (!focused && playInput_.focused) playInput_.releaseAll();  // no stuck keys when the view loses focus
    playInput_.focused = focused ? 1 : 0;
    // the Game view's target has one pixel per UI unit, like the Scene view's
    const ImGuiIO& io = ImGui::GetIO();
    // touches come in parts of the window: the view is a part of it
    int windowWidth = 0, windowHeight = 0;
    if (window) SDL_GetWindowSize(window, &windowWidth, &windowHeight);
    if (windowWidth > 0 && windowHeight > 0)
        input_.setTouchArea(origin_.x / static_cast<float>(windowWidth), origin_.y / static_cast<float>(windowHeight),
                            size_.x / static_cast<float>(windowWidth), size_.y / static_cast<float>(windowHeight));
    input_.update(playInput_, io.MousePos.x - origin_.x, io.MousePos.y - origin_.y, size_.x, size_.y);
}

void GameViewPanel::draw() {
    PlayService& play = context_.play;
    if (const ImGuiID dock = host_.sceneDock()) ImGui::SetNextWindowDockID(dock, ImGuiCond_FirstUseEver);  // a tab next to the Scene view
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::Begin(windowTitle("Game", "Game").c_str(), &context_.editor.windowOpen("Game"));
    ImGui::PopStyleVar();
    undoService().bindNone();  // the running game and how it is shown
    visible_ = false;
    if (!open) {
        focused_ = false;
        hovered_ = false;
        ImGui::End();
        return;
    }

    // --- toolbar: which client, aspect ratio
    static const char* aspects[] = {TR_NOOP("Free Aspect"), "16:9", "16:10", "4:3", "21:9"};
    static const float ratios[] = {0.0f, 16.0f / 9.0f, 16.0f / 10.0f, 4.0f / 3.0f, 21.0f / 9.0f};
    if (ui::beginToolbar("##gameToolbar")) {
        using ui::Icon;
        int screens = 0;
        for (int i = 0; play.running() && i < play.session()->clientCount(); ++i) screens += play.session()->screenOf(i) == i ? 1 : 0;
        if (screens > 1) {
            const std::string current = trf("Client {}", client_);
            if (ui::toolbarDropdown("client", Icon::Client, current.c_str(), tr("Which client's view this is; it also gets the keyboard, mouse and gamepad.")))
                ImGui::OpenPopup("client");
            if (ImGui::BeginPopup("client")) {
                for (int i = 0; i < play.session()->clientCount(); ++i)
                    if (play.session()->screenOf(i) == i && ImGui::Selectable(trf("Client {}", i).c_str(), i == client_)) client_ = i;
                ImGui::EndPopup();
            }
        } else {
            ui::toolbarText(play.running() ? trf("Client {}", client_).c_str() : tr("Edit mode: the scene's camera"));
        }
        ui::toolbarSeparator();
        if (ui::toolbarDropdown("aspect", Icon::Window, tr(aspects[aspect_]), tr("Aspect ratio of the view"))) ImGui::OpenPopup("aspect");
        if (ImGui::BeginPopup("aspect")) {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(tr(aspects[i]), i == aspect_)) aspect_ = i;
            ImGui::EndPopup();
        }
        context_.toolbarItems("Game");
        if (play.running() && !play.paused()) {  // who has the keyboard and mouse, and how to change that
            const char* text = focused_ ? tr("Shift+Esc: back to the editor") : tr("Click the view to play");
            ui::toolbarAlignRight(ImGui::CalcTextSize(text).x + ImGui::GetStyle().ItemSpacing.x);
            ui::toolbarText(text);
        }
        ui::endToolbar();
    }
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);

    // --- the image: as big as fits, letterboxed to the chosen aspect ratio
    ImVec2 avail = ImGui::GetContentRegionAvail();
    avail.x = std::max(avail.x, 16.0f);
    avail.y = std::max(avail.y, 16.0f);
    ImVec2 size = avail;
    if (ratios[aspect_] > 0) {
        size.x = std::min(avail.x, avail.y * ratios[aspect_]);
        size.y = size.x / ratios[aspect_];
    }
    size.x = std::floor(size.x);
    size.y = std::floor(size.y);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(start, ImVec2(start.x + avail.x, start.y + avail.y), ui::color(ui::Role::PictureBack));
    origin_ = ImVec2(start.x + std::floor((avail.x - size.x) * 0.5f), start.y + std::floor((avail.y - size.y) * 0.5f));
    requestedSize_ = size;
    ImGui::SetCursorScreenPos(origin_);
    if (texture_ && size_.x > 0) ImGui::Image(ImTextureRef(static_cast<ImTextureID>(static_cast<uint64_t>(texture_))), size);
    else ImGui::Dummy(size);
    // (not IsItemHovered: a button held in the view makes the window ImGui's active item, and a second button or the
    // wheel must still count)
    hovered_ = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                   ImGui::IsMouseHoveringRect(origin_, ImVec2(origin_.x + size.x, origin_.y + size.y));
    // Who has the keyboard and mouse. The game: play mode runs and this window has the editor's focus (a click into
    // the view, Play, Ctrl+6). The editor: Shift+Esc or leaving the editor's window (released_, until a click
    // into the view or this window is focused anew), a click on another panel, pause.
    if (!ImGui::IsWindowFocused()) released_ = false;
    if (hovered_ && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        ImGui::SetWindowFocus();
        released_ = false;
    }
    focused_ = play.running() && !play.paused() && !released_ && ImGui::IsWindowFocused();
    visible_ = true;

    // --- the camera: what render() draws this frame (the steps are a built client's: me/render/ClientFrame.h)
    {
        render::ClientFrame::GameViewInput input;
        input.world = shownWorld();
        input.client = play.running() ? shownClient() : nullptr;
        input.interpolate = play.interpolate();
        input.aspect = size.y > 0 ? size.x / size.y : 1.0f;
        input.rendering = &context_.editor.projectSettings().get<RenderingSettings>();
        input.warmup = host_.warmup();  // the map's shader warm-up (docs/design/pipeline-cache.md)
        input.time = context_.time();
        input.deltaTime = ImGui::GetIO().DeltaTime;
        if (input.client) input.screen = &play.session()->loadingScreen(client_);
        input.part = players(input.others);  // the people on this client's screen (C#: LocalPlayers)
        // camera, lighting, environment; play mode starting or another map: the picture starts over
        frame_.prepareGameView(input);
    }
    const bool gameHasCamera = frame_.hasCamera();
    // --- the game's UI (package me.ui) and other overlays of packages, over the image
    if (shownWorld()) {
        render::ViewOverlay overlay;
        overlay.draw = draw;
        overlay.x = origin_.x;
        overlay.y = origin_.y;
        overlay.width = size.x;
        overlay.height = size.y;
        overlay.inputScale = 1.0f;  // playInput_ is in ImGui units (see updateGameInput)
        draw->PushClipRect(origin_, ImVec2(origin_.x + size.x, origin_.y + size.y), true);
        host_.guard("UI overlay", [&] { frame_.drawGameOverlays(overlay); });  // (world, client, camera: the prepared view's)
        // a streaming map: the cells around the camera (Play Settings > Streaming overlay)
        if (ClientHost* client = play.running() ? shownClient() : nullptr; client && client->cellStreamer() && play.streamingOverlay())
            render::drawStreamingOverlay(draw, ImVec2(origin_.x + size.x, origin_.y), *client->cellStreamer(), client->streamingCenter());
        frame_.drawLoadingScreens(overlay);  // as a build shows them
        if (play.running() && play.frameGraphs()) render::drawFrameGraphs(draw, ImVec2(origin_.x + 8, origin_.y + size.y - 8));
        if (play.running() && play.gpuCosts()) render::drawGpuCosts(draw, ImVec2(origin_.x + size.x - 8, origin_.y + size.y - 8), size.y - 16, "Game view");
        draw->PopClipRect();
    }
    const bool behindScreen = play.running() && shownClient() && play.session()->loadingScreen(client_).covers();
    if (!gameHasCamera && !behindScreen) {
        const char* text = play.running() && !shownClient() ? tr("No clients (Play Settings: Clients)") : tr("No cameras rendering");
        const ImVec2 t = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(origin_.x + (size.x - t.x) * 0.5f, origin_.y + (size.y - t.y) * 0.5f), ui::color(ui::Role::PictureText), text);
        if (!play.running() || shownClient()) {
            const char* hint = tr("Add a camera: Entity > Camera");
            const ImVec2 h = ImGui::CalcTextSize(hint);
            draw->AddText(ImVec2(origin_.x + (size.x - h.x) * 0.5f, origin_.y + (size.y + t.y) * 0.5f + 4), ui::color(ui::Role::PictureTextDim), hint);
        }
    }
    ImGui::End();
}

// ============================================================================ the picture

void GameViewPanel::createTarget() { target_ = context_.editor.renderer().createTarget(); }

void GameViewPanel::releaseTexture() {
    if (texture_) render::uiRemoveTexture(texture_);
    texture_ = 0;
}

void GameViewPanel::updateTarget() {
    render::SceneRenderer& renderer = context_.editor.renderer();
    // The target follows the size the view asked for last frame; its ImGui texture is made again when the image changed.
    renderer.setTarget(target_);
    const uint32_t gw = static_cast<uint32_t>(std::max(1.0f, requestedSize_.x));
    const uint32_t gh = static_cast<uint32_t>(std::max(1.0f, requestedSize_.y));
    const bool recreated = renderer.ensureTarget(gw, gh);
    if (recreated || renderer.colorView() != textureView_ || !texture_) {
        releaseTexture();
        textureView_ = renderer.colorView();
        texture_ = textureView_ ? render::uiAddTexture(textureView_) : 0;
    }
    size_ = {static_cast<float>(gw), static_cast<float>(gh)};
    renderer.setTarget(0);
}

void GameViewPanel::render(rhi::CommandList& cmd, uint32_t frameIndex) {
    render::SceneRenderer& renderer = context_.editor.renderer();
    if (!visible_) return;
    // The game may have stopped (or its scene closed) since the Game view prepared this frame's view.
    std::vector<render::ClientFrame::OtherView> others;
    players(others);
    if (!frame_.gameViewIs(shownWorld(), context_.play.running() ? shownClient() : nullptr, host_.warmup(), others)) frame_.dropGameView();
    // The game's own quality (C#: GraphicsSettings.QualityLevel, the game's settings menu) while it plays, the
    // pipeline phase (pipelines made while the game is played count as gameplay), the warm-up frame of a map and
    // the picture: render::ClientFrame, as in a build. The Scene view keeps Project Settings > Rendering > Quality.
    renderer.setTarget(target_);
    renderer.setLabel("Game view");
    frame_.renderGameView(cmd, frameIndex);
    renderer.setTarget(0);
}

// ============================================================================ play mode's input

void GameViewPanel::playStarted() {
    playInput_.clear();
    released_ = false;
    client_ = 0;  // like a real game: the view shows (and controls) the first client
}

void GameViewPanel::playStopping() {
    playInput_.clear();
    focused_ = false;
    released_ = false;
    applyCursor();  // the mouse is the editor's again
    if (!ImGui::GetIO().WantTextInput) input_.applyTextInput(host_.window(), playInput_);  // ImGui's own text fields keep theirs
    input_.applyRumble(playInput_);  // (cleared: the motors stop)
}

void GameViewPanel::applyRequests() {
    // Input.CursorMode (mouse look, confined), while the view has the input
    applyCursor();
    // a text field of the game's UI has focus (package me.ui); the editor's own fields manage text input themselves
    if (!ImGui::GetIO().WantTextInput) input_.applyTextInput(host_.window(), playInput_);
    input_.applyRumble(playInput_);  // Input.Rumble
    playInput_.endFrame();
}

}  // namespace me::editor
