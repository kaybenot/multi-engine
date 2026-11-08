// Game client. Runs from a game build made by the editor:
//
//   <Game>.exe [--connect host[:port]] [--validation] [--no-vsync]
//
// Connects to a game server over UDP, receives the world through replication, renders it
// with a camera behind the player and passes keyboard/mouse to the C# client systems
// (ClientSystem.Input). Reconnects automatically if the server is not there (yet).
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <string>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include <imgui.h>

#include "me/assets/Mesh.h"
#include "me/core/Input.h"
#include "me/core/Log.h"
#include "me/net/EnetTransport.h"
#include "me/render/AppWindow.h"
#include "me/render/WorldView.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/GameRuntime.h"
#include "me/scripting/ManagedModule.h"

using namespace me;

namespace {

struct Connection {
    std::unique_ptr<ClientHost> host;
    std::string status;
    double retryAt = 0;
};

void parseAddress(const std::string& text, std::string& host, uint16_t& port) {
    auto colon = text.rfind(':');
    if (colon == std::string::npos) {
        host = text;
        return;
    }
    host = text.substr(0, colon);
    port = static_cast<uint16_t>(std::atoi(text.c_str() + colon + 1));
}

void applyEvent(const SDL_Event& e, InputState& input) {
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.scancode < InputState::kKeyCount) {
                if (!e.key.repeat) input.pressed[e.key.scancode] = 1;
                input.keys[e.key.scancode] = 1;
            }
            break;
        case SDL_EVENT_KEY_UP:
            if (e.key.scancode < InputState::kKeyCount) input.keys[e.key.scancode] = 0;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            input.mouseDeltaX += e.motion.xrel;
            input.mouseDeltaY += e.motion.yrel;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            int bit = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : e.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
            if (bit < 0) break;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                input.mouseButtons |= 1u << bit;
                input.mousePressed |= 1u << bit;
            } else {
                input.mouseButtons &= ~(1u << bit);
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: input.wheel += e.wheel.y; break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED: input.focused = 1; break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: {  // release everything: no stuck keys
            std::memset(input.keys, 0, sizeof(input.keys));
            input.mouseButtons = 0;
            input.focused = 0;
            break;
        }
        default: break;
    }
}

}  // namespace

int main(int argc, char** argv) {
    SDL_SetMainReady();
    GameRuntime game;
    std::string error;
    if (!game.load(executableDirectory(), &error)) {
        logError("cannot start: {}", error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Game", error.c_str(), nullptr);
        return 1;
    }

    std::string serverHost = "127.0.0.1";
    uint16_t serverPort = game.config().port;
    render::AppWindowSettings settings;
    settings.title = game.config().name;
    settings.width = 1280;
    settings.height = 720;
    settings.shaderDirectory = (game.directory() / "shaders").string();
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--connect") == 0 && i + 1 < argc) parseAddress(argv[++i], serverHost, serverPort);
        else if (std::strcmp(argv[i], "--validation") == 0) settings.context.validation = true;
        else if (std::strcmp(argv[i], "--no-vsync") == 0) settings.context.vsync = false;
    }

    render::AppWindow app;
    if (!app.init(settings, &error)) {
        logError("{}", error);
        return 1;
    }
    app.scene().setMeshLoader([&game](uint64_t id, MeshData& out) { return readMesh(game.assets().importedPath(id, ".mesh"), out); });
    app.show();

    InputState input;
    input.clear();
    input.focused = 1;
    render::FollowCamera camera;
    bool cameraPlaced = false;
    Connection connection;
    std::vector<render::DrawItem> items;
    double time = 0;
    bool showHelp = true;

    auto connect = [&] {
        connection.host.reset();
        std::string err;
        auto transport = connectEnet(serverHost, serverPort, &err);
        if (!transport) {
            connection.status = err;
            connection.retryAt = time + 3.0;
            return;
        }
        connection.host = std::make_unique<ClientHost>(std::move(transport), game.components(), game.rpcs());
        connection.host->setListener(game.module().createClientListener(*connection.host, 0));
        connection.host->setInput(&input);
        connection.status = std::format("connecting to {}:{}...", serverHost, serverPort);
    };
    connect();

    auto last = std::chrono::steady_clock::now();
    while (app.pollEvents([&](const SDL_Event& e) {
        if (e.type == SDL_EVENT_QUIT) app.requestQuit();
        applyEvent(e, input);
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F1 && !e.key.repeat) showHelp = !showHelp;
        // Hold the right mouse button to turn the camera (cursor hidden and captured meanwhile).
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT) SDL_SetWindowRelativeMouseMode(app.window(), true);
        if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT) SDL_SetWindowRelativeMouseMode(app.window(), false);
    })) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.25f);
        last = now;
        time += dt;

        // --- network + game code
        camera.handleInput(input);
        input.cameraYaw = camera.yaw;
        if (connection.host) {
            connection.host->update(dt);
            if (connection.host->connected())
                connection.status = std::format("{}:{}  player {}", serverHost, serverPort, connection.host->id());
            if (connection.host->closed()) {
                connection.status = "disconnected - reconnecting...";
                connection.host.reset();
                connection.retryAt = time + 3.0;
                cameraPlaced = false;
            }
        } else if (time >= connection.retryAt) {
            connect();
        }
        input.endFrame();

        // --- camera follows our character
        if (connection.host) {
            EntityId own = render::findOwnEntity(connection.host->world(), *connection.host);
            Transform t;
            if (own != kInvalidEntity && connection.host->sampleTransform(own, t)) {
                if (!cameraPlaced) {
                    camera.target = t.position;
                    cameraPlaced = true;
                }
                camera.follow(t.position, dt);
            }
        }

        if (app.minimized()) {
            SDL_Delay(16);
            continue;
        }

        // --- UI: the scene fills the window, a small overlay on top
        app.beginUi();
        ImGuiViewport* vp = ImGui::GetMainViewport();
        uint32_t width = static_cast<uint32_t>(vp->Size.x * vp->FramebufferScale.x);
        uint32_t height = static_cast<uint32_t>(vp->Size.y * vp->FramebufferScale.y);
        VkDescriptorSet texture = app.sceneTexture(width, height);
        ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uint64_t>(texture))), vp->Pos,
                                                 ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y));
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + 10, vp->Pos.y + 10));
        ImGui::SetNextWindowBgAlpha(0.45f);
        ImGui::Begin("##overlay", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
        ImGui::Text("%s  |  %s  |  %.0f FPS", game.config().name.c_str(), connection.status.c_str(), ImGui::GetIO().Framerate);
        if (showHelp) ImGui::TextDisabled("WASD: move   RMB: camera   wheel: zoom   F1: help");
        ImGui::End();

        items.clear();
        if (connection.host) render::collectDrawItems(connection.host->world(), app.scene(), connection.host.get(), items);
        app.endFrame([&](VkCommandBuffer cmd, uint32_t frame) {
            render::SceneView view;
            view.viewProj = camera.viewProj(static_cast<float>(width) / static_cast<float>(std::max(height, 1u)));
            view.cameraPosition = camera.position();
            app.scene().render(cmd, frame, view, items);
        });
    }

    connection.host.reset();  // disconnect before the C# runtime and the window go away
    app.shutdown();
    return 0;
}
