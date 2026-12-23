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
#include "me/render/ClientFrame.h"
#include "me/render/AppWindow.h"

#include "EditorApp.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/netcode/NetComponents.h"
#include "me/render/StreamingOverlay.h"
#include "me/render/ViewOverlay.h"
#include "me/render/WorldView.h"

namespace me::editor {

ClientHost* EditorApp::gameClient() {
    if (!play_.running() || play_.session()->clientCount() == 0) return nullptr;
    // a test client's window: the client of the first player on it (the others on that screen are part of the picture)
    gameClient_ = play_.session()->screenOf(std::clamp(gameClient_, 0, play_.session()->clientCount() - 1));
    return &play_.session()->client(gameClient_);
}

CameraViewport EditorApp::gameViewPlayers(std::vector<render::ClientFrame::OtherView>& others) {
    others.clear();
    if (!gameClient()) return {};
    PlaySession& session = *play_.session();
    CameraViewport first;
    for (int i : session.screenClients(gameClient_)) {
        ClientHost& client = session.client(i);
        const ScreenPart part = session.screenPlayers(gameClient_).view(session.localPlayerNumber(client));
        const CameraViewport viewport{part.x, part.y, part.width, part.height};
        if (i == gameClient_) first = viewport;
        else others.push_back({&client.world(), &client, viewport});
    }
    return first;
}

World* EditorApp::gameWorld() {
    if (play_.running()) {
        ClientHost* client = gameClient();
        return client ? &client->world() : nullptr;
    }
    return projectOpen_ ? &edit_.world() : nullptr;
}

void EditorApp::onSdlEvent(const SDL_Event& event) {
    // "Listen" in the input actions window: the next control pressed anywhere in the editor
    if (inputActions_.listening()) {
        const char* control = render::InputCollector::pressedControl(event);
        if (control[0]) inputActions_.heard(control);
    }
    if (!play_.running()) return;
    // The editor's window lost the keyboard (Alt+Tab, another application): the game lets go as well.
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) releaseGameInput();
    // Gamepads are opened whatever has focus; keys and buttons only count for the focused Game view.
    if (event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        gameInput_.handleEvent(event, playInput_);
        return;
    }
    if (!gameFocused_) return;
    // Play mode started while another application was in front (a tool): the mouse passing over the editor is not the game's.
    if (window_ && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS)) return;
    // Shift+Esc: the one way out by keyboard. The game does not see this Esc (it would open its menu).
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE && (event.key.mod & SDL_KMOD_SHIFT)) {
        releaseGameInput();
        return;
    }
    // A free cursor: a click or the wheel over another panel is the editor's (the click moves the focus there).
    if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_WHEEL) && !gameInput_.cursorLocked() && !gameHovered_) return;
    gameInput_.handleEvent(event, playInput_);
}

void EditorApp::releaseGameInput() {
    if (!gameFocused_) return;
    gameReleased_ = true;  // until a click into the view (drawGameView)
    gameFocused_ = false;  // from this event on; updateGameInput lets go of what is held and frees the cursor
}

bool EditorApp::gameTakesEvent(const SDL_Event& event) const {
    // While the Game view has the input the keyboard is the game's alone, and so is the mouse while the game locked
    // the cursor: Tab does not walk the editor's widgets, and the hidden cursor does not hover or click the panels
    // next to the view. Releases always reach ImGui, so nothing stays held in the editor.
    switch (event.type) {
        case SDL_EVENT_KEY_DOWN: {
            // the editor's play mode keys keep working: F5 / Ctrl+P stop, F6 / Ctrl+Shift+P pause (Menus.cpp)
            const SDL_Scancode key = event.key.scancode;
            return gameFocused_ && !(key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F6 || (key == SDL_SCANCODE_P && (event.key.mod & SDL_KMOD_CTRL)));
        }
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING: return gameFocused_;
        // (as long as the lock is on, also in the frame the game lets go: the positions are the hidden cursor's)
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_WHEEL: return gameInput_.cursorLocked();
        default: return false;
    }
}

void EditorApp::applyGameCursor() {
    // the Game view's image in the window (ImGui's coordinates are the window's: no extra viewports)
    const SDL_Rect view{static_cast<int>(gameOrigin_.x), static_cast<int>(gameOrigin_.y), static_cast<int>(gameSize_.x), static_cast<int>(gameSize_.y)};
    gameInput_.applyCursor(window_, playInput_, &view);
}

void EditorApp::updateGameInput() {
    // The client in the Game view gets the input; every other client none.
    ClientHost* target = gameClient();
    if (target != inputClient_) {
        PlaySession& session = *play_.session();
        for (int i = 0; i < session.clientCount(); ++i)
            if (session.screenOf(i) == i) session.setScreenInput(i, i == gameClient_ && target ? &playInput_ : nullptr);
        inputClient_ = target;
        playInput_.clear();
    }
    const bool focused = gameFocused_ && !ImGui::GetIO().WantTextInput;
    if (!focused && playInput_.focused) playInput_.releaseAll();  // no stuck keys when the view loses focus
    playInput_.focused = focused ? 1 : 0;
    // the Game view's target has one pixel per UI unit, like the Scene view's
    const ImGuiIO& io = ImGui::GetIO();
    // touches come in parts of the window: the view is a part of it
    int windowWidth = 0, windowHeight = 0;
    if (window_) SDL_GetWindowSize(window_, &windowWidth, &windowHeight);
    if (windowWidth > 0 && windowHeight > 0)
        gameInput_.setTouchArea(gameOrigin_.x / static_cast<float>(windowWidth), gameOrigin_.y / static_cast<float>(windowHeight),
                                gameSize_.x / static_cast<float>(windowWidth), gameSize_.y / static_cast<float>(windowHeight));
    gameInput_.update(playInput_, io.MousePos.x - gameOrigin_.x, io.MousePos.y - gameOrigin_.y, gameSize_.x, gameSize_.y);
}

void EditorApp::drawGameView() {
    if (sceneDockId_ != 0) ImGui::SetNextWindowDockID(sceneDockId_, ImGuiCond_FirstUseEver);  // a tab next to the Scene view
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::Begin(windowTitle("Game", "Game").c_str(), &windowOpen("Game"));
    ImGui::PopStyleVar();
    undoService().bindNone();  // the running game and how it is shown
    gameVisible_ = false;
    if (!open) {
        gameFocused_ = false;
        gameHovered_ = false;
        ImGui::End();
        return;
    }

    // --- toolbar: which client, aspect ratio
    static const char* aspects[] = {TR_NOOP("Free Aspect"), "16:9", "16:10", "4:3", "21:9"};
    static const float ratios[] = {0.0f, 16.0f / 9.0f, 16.0f / 10.0f, 4.0f / 3.0f, 21.0f / 9.0f};
    if (ui::beginToolbar("##gameToolbar")) {
        using ui::Icon;
        int screens = 0;
        for (int i = 0; play_.running() && i < play_.session()->clientCount(); ++i) screens += play_.session()->screenOf(i) == i ? 1 : 0;
        if (screens > 1) {
            const std::string current = trf("Client {}", gameClient_);
            if (ui::toolbarDropdown("client", Icon::Client, current.c_str(), tr("Which client's view this is; it also gets the keyboard, mouse and gamepad.")))
                ImGui::OpenPopup("client");
            if (ImGui::BeginPopup("client")) {
                for (int i = 0; i < play_.session()->clientCount(); ++i)
                    if (play_.session()->screenOf(i) == i && ImGui::Selectable(trf("Client {}", i).c_str(), i == gameClient_)) gameClient_ = i;
                ImGui::EndPopup();
            }
        } else {
            ui::toolbarText(play_.running() ? trf("Client {}", gameClient_).c_str() : tr("Edit mode: the scene's camera"));
        }
        ui::toolbarSeparator();
        if (ui::toolbarDropdown("aspect", Icon::Window, tr(aspects[gameAspect_]), tr("Aspect ratio of the view"))) ImGui::OpenPopup("aspect");
        if (ImGui::BeginPopup("aspect")) {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(tr(aspects[i]), i == gameAspect_)) gameAspect_ = i;
            ImGui::EndPopup();
        }
        drawManagedToolbarItems("Game");
        if (play_.running() && !play_.paused()) {  // who has the keyboard and mouse, and how to change that
            const char* text = gameFocused_ ? tr("Shift+Esc: back to the editor") : tr("Click the view to play");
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
    if (ratios[gameAspect_] > 0) {
        size.x = std::min(avail.x, avail.y * ratios[gameAspect_]);
        size.y = size.x / ratios[gameAspect_];
    }
    size.x = std::floor(size.x);
    size.y = std::floor(size.y);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(start, ImVec2(start.x + avail.x, start.y + avail.y), ui::color(ui::Role::PictureBack));
    gameOrigin_ = ImVec2(start.x + std::floor((avail.x - size.x) * 0.5f), start.y + std::floor((avail.y - size.y) * 0.5f));
    requestedGameSize_ = size;
    ImGui::SetCursorScreenPos(gameOrigin_);
    if (gameTexture_ && gameSize_.x > 0) ImGui::Image(ImTextureRef(static_cast<ImTextureID>(static_cast<uint64_t>(gameTexture_))), size);
    else ImGui::Dummy(size);
    // (not IsItemHovered: a button held in the view makes the window ImGui's active item, and a second button or the
    // wheel must still count)
    gameHovered_ = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                   ImGui::IsMouseHoveringRect(gameOrigin_, ImVec2(gameOrigin_.x + size.x, gameOrigin_.y + size.y));
    // Who has the keyboard and mouse. The game: play mode runs and this window has the editor's focus (a click into
    // the view, Play, Ctrl+6). The editor: Shift+Esc or leaving the editor's window (gameReleased_, until a click
    // into the view or this window is focused anew), a click on another panel, pause.
    if (!ImGui::IsWindowFocused()) gameReleased_ = false;
    if (gameHovered_ && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        ImGui::SetWindowFocus();
        gameReleased_ = false;
    }
    gameFocused_ = play_.running() && !play_.paused() && !gameReleased_ && ImGui::IsWindowFocused();
    gameVisible_ = true;

    // --- the camera: what renderScene draws this frame (the steps are a built client's: me/render/ClientFrame.h)
    {
        render::ClientFrame::GameViewInput input;
        input.world = gameWorld();
        input.client = play_.running() ? gameClient() : nullptr;
        input.interpolate = interpolate_;
        input.aspect = size.y > 0 ? size.x / size.y : 1.0f;
        input.rendering = &project_.settings.get<RenderingSettings>();
        input.warmup = playWarmup_.get();  // the map's shader warm-up (docs/design/pipeline-cache.md)
        input.time = editorTime_;
        input.deltaTime = ImGui::GetIO().DeltaTime;
        input.part = gameViewPlayers(input.others);  // the people on this client's screen (C#: LocalPlayers)
        // camera, lighting, environment; play mode starting or another map: the picture starts over
        frame_.prepareGameView(input);
    }
    const bool gameHasCamera = frame_.hasCamera();
    // --- the game's UI (package me.ui) and other overlays of packages, over the image
    if (World* world = gameWorld()) {
        render::ViewOverlay overlay;
        overlay.draw = draw;
        overlay.x = gameOrigin_.x;
        overlay.y = gameOrigin_.y;
        overlay.width = size.x;
        overlay.height = size.y;
        overlay.inputScale = 1.0f;  // playInput_ is in ImGui units (see updateGameInput)
        draw->PushClipRect(gameOrigin_, ImVec2(gameOrigin_.x + size.x, gameOrigin_.y + size.y), true);
        guard("UI overlay", [&] { frame_.drawGameOverlays(overlay); });  // (world, client, camera: the prepared view's)
        // a streaming map: the cells around the camera (Play Settings > Streaming overlay)
        if (ClientHost* client = play_.running() ? gameClient() : nullptr; client && client->cellStreamer() && streamingOverlay_)
            render::drawStreamingOverlay(draw, ImVec2(gameOrigin_.x + size.x, gameOrigin_.y), *client->cellStreamer(), client->streamingCenter());
        draw->PopClipRect();
    }
    if (!gameHasCamera) {
        const char* text = play_.running() && !gameClient() ? tr("No clients (Play Settings: Clients)") : tr("No cameras rendering");
        const ImVec2 t = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(gameOrigin_.x + (size.x - t.x) * 0.5f, gameOrigin_.y + (size.y - t.y) * 0.5f), ui::color(ui::Role::PictureText), text);
        if (!play_.running() || gameClient()) {
            const char* hint = tr("Add a camera: Entity > Camera");
            const ImVec2 h = ImGui::CalcTextSize(hint);
            draw->AddText(ImVec2(gameOrigin_.x + (size.x - h.x) * 0.5f, gameOrigin_.y + (size.y + t.y) * 0.5f + 4), ui::color(ui::Role::PictureTextDim), hint);
        }
    }
    ImGui::End();
}

}  // namespace me::editor
