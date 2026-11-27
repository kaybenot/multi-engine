#pragma once
// The frame of a process that shows a game: the game client (runtime/client), the editor's Game view and, for
// the steps that are the process's and not the camera's, the editor's Scene view. One object per process; its
// owner configures it (which renderer, which packages, whether it is the editor) and calls the steps in order,
// so a build and the editor's Play mode take the same ones:
//
//   render::ClientFrame frame;
//   frame.configure({&renderer, &packages, "Client"});
//   while (window.pollEvents(...)) {
//       const float dt = frame.begin();                 // statistics, profiler frame, changed asset files, the clock
//       session.update(dt);                             // input, network, the game's code, the worlds' systems
//       frame.endUpdate(dt);                            // packages' once-a-frame work: AudioEngine::update()
//       ... UI ...
//       const bool camera = frame.prepareGameView(in);  // camera, lighting, environment, cut, the map's warm-up
//       frame.drawGameOverlays(overlay);                // the game's UI and other overlays of packages
//       window.endFrame([&](rhi::CommandList& cmd, uint32_t index) { frame.renderGameView(cmd, index); });
//       frame.endRender();                              // statistics of what was drawn
//   }
//
// The pieces come from me/render/GameFrame.h (camera, quality, drawing), WorldView.h (draw items, cuts),
// ViewOverlay.h and GameWarmup.h; this class is the one place that puts them in order.
#include <chrono>
#include <cstdint>
#include <vector>

#include "me/render/GameFrame.h"
#include "me/render/ViewOverlay.h"

namespace me {
class PackageSet;
}

namespace me::render {

class GameWarmup;

class ClientFrame {
public:
    struct Config {
        SceneRenderer* renderer = nullptr;
        const PackageSet* packages = nullptr;  // their FrameHooks and view overlays (null: none)
        const char* profilerFrame = "Client";  // the frame's name in the profiler (a string that outlives the frame)
        // The editor: the Game view is one of several pictures. The game's quality and the device's pipeline phase
        // are set around its drawing only, and it is drawn while a warm-up runs (a built client shows its loading
        // screen instead).
        bool editor = false;
    };
    void configure(const Config& config) { config_ = config; }
    const Config& config() const { return config_; }
    // The packages changed (the editor reloads them): the same object, or another.
    void setPackages(const PackageSet* packages) { config_.packages = packages; }

    // ---- the process's frame
    // Starts a frame: the performance statistics' and the profiler's frame, changed files of loaded assets
    // (AssetManager::pollChanges), the clock. Returns the seconds since the last begin(), at most 0.25.
    float begin();
    // Seconds of all frames so far (animated materials).
    double time() const { return time_; }
    // After the game's code and the worlds ran: what packages do once a frame (me/runtime/FrameHooks.h; the audio
    // engine's update happens here, once, however many clients there are).
    void endUpdate(float dt);

    // ---- the game's view
    struct GameViewInput {
        const World* world = nullptr;        // what is shown (null: nothing, a black picture)
        ClientHost* client = nullptr;        // the client it is the view of (null: a world nobody plays: the edited scene)
        bool interpolate = true;             // show the client's interpolated transforms (the editor can switch it off)
        float aspect = 1.0f;                 // width / height of the picture
        const RenderingSettings* rendering = nullptr;
        GameWarmup* warmup = nullptr;        // the shader warm-up of the client's maps (null: none)
        double time = -1.0;                  // seconds, for animated materials (negative: the frame's clock, time())
        float deltaTime = 0.0f;
    };
    // While the UI is built: what the world's active camera sees this frame (camera, lighting, environment), the
    // cut after a map change, and a step of the warm-up. True when there is a camera.
    bool prepareGameView(const GameViewInput& input);
    bool hasCamera() const { return hasCamera_; }
    const SceneView& gameView() const { return view_; }
    SceneView& gameView() { return view_; }
    // The game's UI (package me.ui) and other overlays of packages over the picture: fills in the world, client,
    // renderer, camera and dt of `overlay` (the caller gives where it is drawn).
    void drawGameOverlays(ViewOverlay overlay);
    // The view's draw items (meshes and materials are asked of the renderer here). renderGameView() does it when
    // nobody did this frame.
    void collectGameItems();
    // Draws the view: the game's quality level, the warm-up frame of a map, the picture. Without a camera or a
    // world: black.
    void renderGameView(rhi::CommandList& cmd, uint32_t frameIndex);
    // True while a warm-up the game waits for runs and this is not its warm-up frame: a built client then draws
    // its loading screen and not the scene.
    bool sceneHeldByWarmup() const;
    // Whether the view prepared last is of this world, client and warm-up. The editor asks before it draws: the
    // game may have stopped since the view was prepared (the Stop button is part of the same UI frame).
    bool gameViewIs(const World* world, const ClientHost* client, const GameWarmup* warmup) const {
        return input_.world == world && input_.client == client && input_.warmup == warmup;
    }
    // Forgets the prepared view: renderGameView() then draws black.
    void dropGameView();

    // ---- after drawing
    // The frame's statistics: the profiler's counters and what C# reads (GraphicsSettings.LastFrame).
    void endRender();

private:
    Config config_;
    std::chrono::steady_clock::time_point last_{};
    double time_ = 0.0;
    // the game's view this frame
    GameViewInput input_;
    SceneView view_;
    ViewCuts cuts_;
    std::vector<DrawItem> items_;
    bool hasCamera_ = false;
    bool collected_ = false;
};

}  // namespace me::render
