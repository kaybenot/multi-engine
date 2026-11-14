// Game client. Runs from a game build made by the editor:
//
//   <Game>.exe [--connect host[:port]] [--validation] [--no-vsync] [--user-data FOLDER]
//
// --user-data: where Prefs (C#) are stored instead of the player's user folder, e.g. to run
// several clients on one machine with different settings.
//
// F9 starts / stops a profiler recording (package me.profiler), written to Profiles/client-*.meprof.
// F3 shows the cells of a streaming map (an open world) around the camera.
//
// Connects to a game server over UDP, receives the world through replication (plus the
// default map's ClientOnly and Static entities, created locally: the camera, the level), renders what the active camera entity
// sees and passes keyboard, mouse and gamepad to the C# client systems (ClientSystem.Input, which
// evaluates the input actions). Reconnects automatically if the server is not there (yet).
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <memory>
#include <string>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include <imgui.h>

#include <nlohmann/json.hpp>

#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/Input.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/net/EnetTransport.h"
#include "me/netcode/NetworkSettings.h"
#include "me/netcode/NetComponents.h"
#include "me/render/AppWindow.h"
#include "me/render/InputCollector.h"
#include "me/render/StreamingOverlay.h"
#include "me/render/ViewOverlay.h"
#include "me/rendering/RenderingSettings.h"
#include "me/render/WorldView.h"
#include "me/replication/ClientHost.h"
#include "me/netcode/NetcodeHooks.h"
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

}  // namespace

int main(int argc, char** argv) {
    SDL_SetMainReady();
    GameRuntime game;
    std::string error;
    if (!game.load(executableDirectory(), kContextClient, &error, GameRuntime::managedArgs(argc, argv))) {
        logError("cannot start: {}", error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Game", error.c_str(), nullptr);
        return 1;
    }

    const ProjectSettings& project = game.config().settings;
    std::string serverHost = "127.0.0.1";
    uint16_t serverPort = project.get<NetworkSettings>().port;
    render::AppWindowSettings settings;
    settings.title = game.config().productName();
    settings.width = project.player.windowWidth;
    settings.height = project.player.windowHeight;
    settings.fullscreen = project.player.fullscreen;
    settings.context.vsync = project.player.vsync;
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
    render::SceneRenderer renderer;
    if (!renderer.init(app.context(), settings.shaderDirectory, &error)) {
        logError("renderer: {}", error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), error.c_str(), nullptr);
        return 1;
    }
    const RenderingSettings& rendering = project.get<RenderingSettings>();
    renderer.setMeshLoader([&game](uint64_t id, MeshData& out) { return readMesh(game.assets().importedPath(id, ".mesh"), out); });
    renderer.setAssetLoader(render::defaultAssetLoader(game.assets()));
    renderer.setRenderPath(rendering.renderPath);
    renderer.setMaxLights(rendering.maxLights);
    renderer.setShadowSettings(rendering.shadows);
    renderer.setFeatures(rendering.features);  // Project Settings > Rendering > Renderer Features
    app.show();

    // The client part of a map (its ClientOnly and Static entities: the camera, the level): the map
    // players start in right away, others when the server moves the player there.
    // A streaming map (an open world): its global part now, the cells around the camera while playing.
    auto loadMap = [&game](ClientHost& client, const std::string& name) {
        std::vector<EntityId> created;
        const MapDefinition* map = game.maps().find(name);
        if (!map) {
            logError("the server sent this client to the map {}, which this build does not have", name);
            return created;
        }
        const std::filesystem::path content = game.directory() / "Content";
        std::vector<std::string> warnings;
        for (const nlohmann::json& scene : loadMapScenes(*map, content, &warnings, false)) {
            const std::vector<EntityId> part = loadClientPart(client.world(), scene, &warnings);
            created.insert(created.end(), part.begin(), part.end());
        }
        for (const auto& w : warnings) logWarn("{}: {}", name, w);
        if (map->streaming.enabled && !map->cells.empty())
            client.setCellStreamer(std::make_unique<CellStreamer>(cellsFromFolder(content / map->cells)));
        return created;
    };

    InputState input;
    input.clear();
    input.focused = 1;
    render::InputCollector inputCollector;
    Connection connection;
    std::vector<render::DrawItem> items;
    double time = 0;
    bool toggleProfile = false;
    bool streamingOverlay = false;  // F3: the cells of a streaming map

    auto disconnect = [&] {
        if (!connection.host) return;
        notifyClientDestroyed(&game.packages(), *connection.host);
        connection.host.reset();
    };
    auto connect = [&] {
        disconnect();
        // The client starts offline: it connects once it has its credential (package me.auth: the
        // player may have to sign in first, in the game's own UI); without me.auth at once.
        auto transport = [&](std::string* err) { return connectEnet(serverHost, serverPort, err); };
        connection.host = std::make_unique<ClientHost>(ClientHost::TransportFactory(transport), game.components(), game.rpcs(),
                                                       clientSettings(project));
        notifyClientCreated(&game.packages(), *connection.host);
        connection.host->setMapLoader(loadMap);
        // before the game code starts: the camera is there in OnStart
        if (const MapDefinition* start = game.maps().defaultMap()) connection.host->preloadMap(start->name);
        connection.host->setCredentialSource(game.module().createCredentialSource(*connection.host, 0));
        connection.host->setListener(game.module().createClientListener(*connection.host, 0));
        connection.host->setInput(&input);
        connection.status = std::format("connecting to {}:{}...", serverHost, serverPort);
    };
    connect();

    auto last = std::chrono::steady_clock::now();
    while (app.pollEvents([&](const SDL_Event& e) {
        if (e.type == SDL_EVENT_QUIT) app.requestQuit();
        inputCollector.handleEvent(e, input);
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) input.focused = 1;
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {  // everything held goes up: no stuck keys
            input.releaseAll();
            input.focused = 0;
        }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F9 && !e.key.repeat) toggleProfile = true;
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F3 && !e.key.repeat) streamingOverlay = !streamingOverlay;
    })) {
        ME_PROFILE_FRAME("Client");
        auto now = std::chrono::steady_clock::now();
        float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.25f);
        last = now;
        time += dt;
        if (toggleProfile) {
            toggleProfile = false;
            if (profiling::Controller* control = profiling::controller()) {
                if (!control->recording()) {
                    control->start("Client", 3600);  // the last minute at 60 FPS
                } else {
                    std::time_t t = std::time(nullptr);
                    char stamp[32];
                    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
                    std::filesystem::path file = game.directory() / "Profiles" / (std::string("client-") + stamp + ".meprof");
                    std::string err;
                    if (control->stop(file, &err)) logInfo("profile written: {}", file.string());
                    else logError("profile: {}", err);
                }
            }
        }

        {  // --- network + game code
            ME_PROFILE_SCOPE("Game update");
            {
                float mx = 0, my = 0;
                int pw = 0, ph = 0;
                SDL_GetMouseState(&mx, &my);
                SDL_GetWindowSizeInPixels(app.window(), &pw, &ph);
                const float density = SDL_GetWindowPixelDensity(app.window());
                inputCollector.update(input, mx * density, my * density, static_cast<float>(pw), static_cast<float>(ph));
            }
            if (connection.host) {
                connection.host->update(dt);
                if (connection.host->connected()) {
                    const PlayerAccount& account = connection.host->account();
                    connection.status = account.displayName.empty()
                                            ? std::format("{}:{}  player {}", serverHost, serverPort, connection.host->id())
                                            : std::format("{}:{}  {}", serverHost, serverPort, account.displayName);
                } else if (connection.host->phase() == ClientHost::Phase::Offline) {
                    connection.status = "signing in...";
                }
                if (connection.host->closed()) {
                    // A refused sign-in does not loop: me.auth keeps the client offline (its login screen) until the player acts.
                    connection.status = connection.host->closeReason().empty() ? "disconnected - reconnecting..."
                                                                               : connection.host->closeReason() + " - reconnecting...";
                    disconnect();
                    connection.retryAt = time + 3.0;
                }
            } else if (time >= connection.retryAt) {
                connect();
            }
            inputCollector.applyCursor(app.window(), input);  // the game asked for mouse look (Input.CursorLocked)
            inputCollector.applyTextInput(app.window(), input);  // a text field of the game's UI has focus
            input.endFrame();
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
        renderer.ensureTarget(std::max(width, 1u), std::max(height, 1u));
        VkDescriptorSet texture = app.sceneTexture(renderer.colorView());
        ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uint64_t>(texture))), vp->Pos,
                                                 ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y));
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + 10, vp->Pos.y + 10));
        ImGui::SetNextWindowBgAlpha(0.45f);
        ImGui::Begin("##overlay", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
        ImGui::Text("%s  |  %s  |  %.0f FPS", game.config().productName().c_str(), connection.status.c_str(), ImGui::GetIO().Framerate);
        if (connection.host && connection.host->connected() && !connection.host->map().empty())
            ImGui::TextDisabled("%s #%u", connection.host->map().c_str(), connection.host->instanceId());
        if (profiling::Controller* control = profiling::controller(); control && control->recording())
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "REC profiler (F9 stops and saves)");
        ImGui::End();
        if (streamingOverlay && connection.host && connection.host->cellStreamer())
            render::drawStreamingOverlay(ImGui::GetForegroundDrawList(), ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y), *connection.host->cellStreamer(),
                                         connection.host->streamingCenter());
        // Loading screen: between a map change and the first state of the new map instance.
        if (connection.host && connection.host->connected() && !connection.host->map().empty() && !connection.host->mapReady()) {
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            fg->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(8, 10, 14, 235));
            const std::string text = "Loading " + connection.host->map() + "...";
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            fg->AddText(ImVec2(vp->Pos.x + (vp->Size.x - size.x) * 0.5f, vp->Pos.y + (vp->Size.y - size.y) * 0.5f), IM_COL32(230, 230, 230, 255), text.c_str());
        }

        // --- what the active camera entity sees (the game moves it); without one: "No camera"
        items.clear();
        ME_PROFILE_SCOPE("Render");
        render::SceneView view;
        view.drawGrid = false;
        view.clearColor[0] = view.clearColor[1] = view.clearColor[2] = 0.0f;
        bool hasCamera = false;
        if (connection.host) {
            World& world = connection.host->world();
            const float aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
            hasCamera = render::cameraView(world, render::findActiveCamera(world), aspect, view, connection.host.get());
            if (hasCamera) {
                render::collectDrawItems(world, renderer, connection.host.get(), items);
                render::collectLighting(world, view.lighting, connection.host.get());
                render::collectEnvironment(world, render::findActiveCamera(world), view.cameraPosition, rendering.defaultVolumeProfile,
                                           view.environment, connection.host.get());
            }
        }
        if (!hasCamera && connection.host && connection.host->connected()) {
            const char* text = "No camera";
            const ImVec2 size = ImGui::CalcTextSize(text);
            ImGui::GetForegroundDrawList()->AddText(ImVec2(vp->Pos.x + (vp->Size.x - size.x) * 0.5f, vp->Pos.y + (vp->Size.y - size.y) * 0.5f),
                                                    IM_COL32(200, 200, 200, 255), text);
        }
        view.time = static_cast<float>(time);
        view.deltaTime = dt;
        // --- the game's UI (package me.ui) and other overlays of packages, over the scene
        if (connection.host) {
            render::ViewOverlay overlay;
            overlay.draw = ImGui::GetBackgroundDrawList();
            overlay.x = vp->Pos.x;
            overlay.y = vp->Pos.y;
            overlay.width = vp->Size.x;
            overlay.height = vp->Size.y;
            overlay.inputScale = vp->FramebufferScale.x;
            overlay.world = &connection.host->world();
            overlay.client = connection.host.get();
            overlay.renderer = &renderer;
            overlay.camera = hasCamera ? &view : nullptr;
            overlay.dt = dt;
            render::drawViewOverlays(game.packages(), overlay);
        }
        // graphics options: the game picks a quality level (C#: GraphicsSettings.QualityLevel)
        renderer.setQuality(rendering.quality(activeQualityLevel() >= 0 ? static_cast<uint32_t>(activeQualityLevel()) : rendering.defaultQuality));
        app.endFrame([&](VkCommandBuffer cmd, uint32_t frame) { renderer.render(cmd, frame, view, items); });
        const render::RenderStats& rs = renderer.stats();
        ME_PROFILE_COUNTER("Draw calls", rs.drawCalls);
        ME_PROFILE_COUNTER("Triangles", rs.triangles);
        if (rs.gpuMs >= 0) ME_PROFILE_COUNTER("GPU ms", rs.gpuMs);
    }

    disconnect();  // before the C# runtime and the window go away
    app.context().waitIdle();
    renderer.shutdown();
    app.shutdown();
    return 0;
}
