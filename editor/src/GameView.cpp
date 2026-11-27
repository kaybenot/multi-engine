// Game view: what a player sees, through the active camera entity of the world (a client's in
// play mode, the edited scene in edit mode), drawn by the game's own rules (no grid, no editor
// overlays). In play mode it is the player's window: keyboard, mouse and gamepad go to the client
// it shows while it has focus (click into it), like the game client's window does.
#include <algorithm>
#include <cmath>

#include <SDL3/SDL_events.h>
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
    gameClient_ = std::clamp(gameClient_, 0, play_.session()->clientCount() - 1);
    return &play_.session()->client(gameClient_);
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
    if (listening_) {
        const char* control = render::InputCollector::pressedControl(event);
        if (control[0]) heardControl_ = control;
    }
    if (!play_.running()) return;
    // Esc gives the mouse back to the editor when the game locked it (a click into the view takes it again)
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE && playInput_.cursorLocked) cursorReleased_ = true;
    // Gamepads are opened whatever has focus; keys and buttons only count for the focused Game view.
    const bool device = event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED;
    if (device || gameFocused_) gameInput_.handleEvent(event, playInput_);
}

void EditorApp::updateGameInput() {
    // The client in the Game view gets the input; every other client none.
    ClientHost* target = gameClient();
    if (target != inputClient_) {
        for (int i = 0; i < play_.session()->clientCount(); ++i) play_.session()->client(i).setInput(nullptr);
        if (target) target->setInput(&playInput_);
        inputClient_ = target;
        playInput_.clear();
    }
    const bool focused = gameFocused_ && !ImGui::GetIO().WantTextInput;
    if (!focused && playInput_.focused) playInput_.releaseAll();  // no stuck keys when the view loses focus
    playInput_.focused = focused ? 1 : 0;
    // the Game view's target has one pixel per UI unit, like the Scene view's
    const ImGuiIO& io = ImGui::GetIO();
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
        ImGui::End();
        return;
    }

    // --- toolbar: which client, aspect ratio
    static const char* aspects[] = {TR_NOOP("Free Aspect"), "16:9", "16:10", "4:3", "21:9"};
    static const float ratios[] = {0.0f, 16.0f / 9.0f, 16.0f / 10.0f, 4.0f / 3.0f, 21.0f / 9.0f};
    if (ui::beginToolbar("##gameToolbar")) {
        using ui::Icon;
        if (play_.running() && play_.session()->clientCount() > 1) {
            const std::string current = trf("Client {}", gameClient_);
            if (ui::toolbarDropdown("client", Icon::Client, current.c_str(), tr("Which client's view this is; it also gets the keyboard, mouse and gamepad.")))
                ImGui::OpenPopup("client");
            if (ImGui::BeginPopup("client")) {
                for (int i = 0; i < play_.session()->clientCount(); ++i)
                    if (ImGui::Selectable(trf("Client {}", i).c_str(), i == gameClient_)) gameClient_ = i;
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
        if (play_.running() && gameFocused_) {
            const char* text = tr("Esc: release the mouse");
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
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        ImGui::SetWindowFocus();
        cursorReleased_ = false;  // a click into the view: the game may lock the mouse again
    }
    gameFocused_ = play_.running() && ImGui::IsWindowFocused();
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
