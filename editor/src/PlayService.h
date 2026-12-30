#pragma once
// Play mode as a service (docs/design/architecture-audit.md, stage 6: the services of EditorApp).
//
// It owns the play session (a server and N test clients in the editor's process), its settings, the time control
// (pause, one step, time scale) and which of the session's worlds the editor looks at: world 0 is the server (one of
// its map instances), worlds 1.. are the clients. What the Game view draws and the frame's steps are in
// render::ClientFrame; the Game view's input, the shader warm-up records and the network graphs stay with the editor.
#include <functional>
#include <memory>
#include <string>

#include "me/replication/MapInstance.h"
#include "me/runtime/PlaySession.h"

namespace me {
class ClientHost;
class World;
}  // namespace me

namespace me::editor {

class PlayService {
public:
    // Runs `fn`, turning an exception of game code into an error message; false when it threw (EditorApp::guard).
    using Guard = std::function<bool(const char* what, const std::function<void()>& fn)>;
    void setGuard(Guard guard) { guard_ = std::move(guard); }

    // The Play settings window: test clients, simulated network, where clients start. start() uses them as they are.
    PlaySettings& settings() { return settings_; }
    const PlaySettings& settings() const { return settings_; }

    // Play settings that fit the game's type (Player > Game type): singleplayer is one client, no simulated network.
    void defaultsFor(GameType type);
    // Game view: the cells of a streaming map around the camera.
    bool streamingOverlay() const { return streamingOverlay_; }
    void showStreamingOverlay(bool show) { streamingOverlay_ = show; }
    bool frameGraphs() const { return frameGraphs_; }
    void showFrameGraphs(bool show) { frameGraphs_ = show; }
    /// What every effect of the Game view takes on the graphics card, over the view.
    bool gpuCosts() const { return gpuCosts_; }
    void showGpuCosts(bool show) { gpuCosts_ = show; }

    // Clients are shown at their smoothed positions (what their players see) instead of the last received ones.
    bool interpolate() const { return interpolate_; }
    void setInterpolate(bool on) { interpolate_ = on; }

    PlaySession* session() { return session_.get(); }
    const PlaySession* session() const { return session_.get(); }
    bool running() const { return session_ != nullptr; }

    // Starts the server and the clients from settings(); false when game code failed (then nothing runs). Not
    // paused, and the editor looks at the first client's world (the server's when there is no client).
    bool start(IGameModule& module, const PackageSet* packages);
    void stop();

    // ---- time
    bool paused() const { return paused_; }
    void setPaused(bool paused) { paused_ = paused; }
    void togglePause() { paused_ = !paused_; }
    void stepOnce() { stepOnce_ = true; }  // one 1/60 s step at the next advance(), also while paused
    float timeScale() const { return timeScale_; }
    void setTimeScale(float scale) { timeScale_ = scale; }
    // One frame of the session (nothing while paused, unless a step was asked for). False: game code threw and
    // play mode has to stop.
    bool advance(float dt);

    // ---- the worlds: 0 = the server (the viewed map instance), 1.. = client (index - 1)
    int worldCount() const { return session_ ? 1 + session_->clientCount() : 0; }
    World* world(int index);
    ClientHost* client(int index);
    std::string worldName(int index);
    // The world shown in the Hierarchy, the Inspector and the Scene view.
    int viewed() const { return viewed_; }
    void view(int index) { viewed_ = index; }
    World* viewedWorld() { return world(viewed_); }
    ClientHost* viewedClient() { return client(viewed_); }
    std::string viewedName() { return worldName(viewed_); }
    bool viewsServer() const { return viewed_ == 0; }
    std::string viewedKey() const { return viewed_ == 0 ? std::string("server") : "client" + std::to_string(viewed_ - 1); }
    // The server's map instance the editor shows; the first one when the chosen one was closed. Null when the
    // server runs none (or play mode is off).
    MapInstance* viewedInstance();
    void viewInstance(MapInstanceId id) {  // the server's world, this instance of it
        viewed_ = 0;
        viewedInstance_ = id;
    }
    // The client that gets the Game view's keyboard and mouse (EditorApp::updateGameInput); null: given again next frame.
    ClientHost* inputClient() const { return inputClient_; }
    void setInputClient(ClientHost* client) { inputClient_ = client; }
    void removeLastClient();  // of the running session

    bool viewsInstance(MapInstanceId id) const { return viewed_ == 0 && viewedInstance_ == id; }

private:
    Guard guard_;
    PlaySettings settings_;
    std::unique_ptr<PlaySession> session_;
    bool paused_ = false;
    bool stepOnce_ = false;
    float timeScale_ = 1.0f;
    int viewed_ = 0;
    bool interpolate_ = true;
    bool streamingOverlay_ = true;
    bool frameGraphs_ = false;
    bool gpuCosts_ = false;
    ClientHost* inputClient_ = nullptr;
    MapInstanceId viewedInstance_ = 0;  // 0: the first
};

}  // namespace me::editor
