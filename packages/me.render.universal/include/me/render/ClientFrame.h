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
//
// A game's picture can take several cameras (WorldView.h: planCameras, docs/design/render-targets.md): cameras
// that draw into render textures go first (in the frames their Camera::renderInterval / renderRequest pick:
// cameraRenderDue), each into a render target of its own that is then copied into its texture; then the screen's camera into the caller's target; then cameras with a part of the screen (split screen),
// each into a target of its own copied into its part of the caller's target. The caller sees one picture in its
// target, as with one camera: the editor's Game view, a built client and screenshots need nothing else.
//
// Several people on one screen (me/runtime/LocalPlayers.h, docs/design/split-screen-online.md) each have a client and so a
// world of their own: GameViewInput::part and `others` say whose picture goes where. Each of them is drawn like a game of
// its own (every camera, render textures, UI) into a target of its own, then copied into its part.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "me/render/GameFrame.h"
#include "me/render/ViewOverlay.h"

namespace me {
class PackageSet;
class LoadingScreen;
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
    ClientFrame();
    ~ClientFrame();
    void configure(const Config& config) {
        if (config.renderer != config_.renderer) forgetTargets();  // the targets were the other renderer's
        config_ = config;
    }
    const Config& config() const { return config_; }
    // The packages changed (the editor reloads them): the same object, or another.
    void setPackages(const PackageSet* packages) { config_.packages = packages; }

    // ---- the process's frame
    // Starts a frame: the performance statistics' and the profiler's frame, changed files of loaded assets
    // (AssetManager::pollChanges), the clock. Returns the seconds since the last begin(), at most 0.25.
    float begin();
    // Every frame counts as this many seconds, however long it took (pictures of a series, which take long to save); 0: the clock.
    void setFixedStep(float seconds) { fixedStep_ = seconds; }
    // Seconds of all frames so far (animated materials).
    double time() const { return time_; }
    // After the game's code and the worlds ran: what packages do once a frame (me/runtime/FrameHooks.h; the audio
    // engine's update happens here, once, however many clients there are).
    void endUpdate(float dt);

    // ---- the game's view
    // Another person on this screen: their client's world in their part of the picture.
    struct OtherView {
        const World* world = nullptr;
        ClientHost* client = nullptr;
        CameraViewport part;  // empty: they are not drawn
        LoadingScreen* screen = nullptr;  // as GameViewInput::screen
    };
    struct GameViewInput {
        const World* world = nullptr;        // what is shown (null: nothing, a black picture)
        ClientHost* client = nullptr;        // the client it is the view of (null: a world nobody plays: the edited scene)
        bool interpolate = true;             // show the client's interpolated transforms (the editor can switch it off)
        float aspect = 1.0f;                 // width / height of the picture
        const RenderingSettings* rendering = nullptr;
        GameWarmup* warmup = nullptr;        // the shader warm-up of the client's maps (null: none)
        double time = -1.0;                  // seconds, for animated materials (negative: the frame's clock, time())
        float deltaTime = 0.0f;
        CameraViewport part;                 // where in the picture `world` goes (empty: not drawn), 0..1
        std::vector<OtherView> others;       // the other people on this screen
        // The loading screen of `client`'s person (GameSession / PlaySession::loadingScreen; it is there also while they
        // have no client): this frame shows it, says how far models and shaders are, and draws the world behind it until
        // everything the camera sees is loaded. Null: none.
        LoadingScreen* screen = nullptr;
    };
    // While the UI is built: what the world's cameras see this frame (camera, lighting, environment), the cut after
    // a map change, and a step of the warm-up. True when a camera draws on the screen (anybody's).
    bool prepareGameView(const GameViewInput& input);
    bool hasCamera() const;
    bool hasCamera(const ClientHost* client) const;  // one person's client of those prepareGameView got
    // The view of the active camera (findActiveCamera: the screen's camera, or with split screen only the one with the
    // highest priority): what overlays and the game's UI are drawn for.
    const SceneView& gameView() const { return view_; }
    SceneView& gameView() { return view_; }
    // This frame's cameras and where they draw (planCameras).
    const CameraPlan& cameraPlan() const { return plan_; }
    // Render texture cameras that draw this frame (the others keep their texture's last picture).
    size_t textureViewCount() const { return textureViews_.size(); }
    // The game's UI (package me.ui) and other overlays of packages over the picture: fills in the world, client,
    // renderer, camera and dt of `overlay` (the caller gives where it is drawn).
    void drawGameOverlays(ViewOverlay overlay);
    // The loading screens over all of that: each person's in their part, or one for the whole picture while everybody waits
    // (LoadingScreenSettings::shareScreen). `area`: where the picture is drawn (draw, x, y, width, height).
    void drawLoadingScreens(const ViewOverlay& area);
    // The view's draw items (meshes and materials are asked of the renderer here). renderGameView() does it when
    // nobody did this frame.
    void collectGameItems();
    // Draws the view: the game's quality level, the warm-up frame of a map, the picture. Without a camera or a
    // world: black.
    void renderGameView(rhi::CommandList& cmd, uint32_t frameIndex);
    // Several people's pictures, or one that does not fill the screen: every part is drawn on its own.
    bool splitsScreen() const { return split_; }
    // The scene is not drawn: a warm-up the game waits for runs and this is not its warm-up frame (a built client), or a
    // loading screen covers a change of map that is not done yet.
    bool sceneHeld() const;
    // Whether the view prepared last is of this world, client and warm-up (and of the others on the screen). The editor asks before it draws: the
    // game may have stopped since the view was prepared (the Stop button is part of the same UI frame).
    bool gameViewIs(const World* world, const ClientHost* client, const GameWarmup* warmup, std::span<const OtherView> others = {}) const {
        return input_.world == world && input_.client == client && input_.warmup == warmup &&
               std::equal(others.begin(), others.end(), input_.others.begin(), input_.others.end(),
                          [](const OtherView& a, const OtherView& b) { return a.client == b.client; });
    }
    // Forgets the prepared view: renderGameView() then draws black.
    void dropGameView();

    // ---- after drawing
    // The frame's statistics: the profiler's counters and what C# reads (GraphicsSettings.LastFrame).
    void endRender();

private:
    // A camera with a render target of its own (a render texture's, a part of the screen): kept while the camera is
    // there, so its temporal history (anti-aliasing, exposure) goes on from frame to frame.
    struct CameraTarget {
        EntityId camera = kInvalidEntity;
        uint32_t target = 0;  // SceneRenderer::TargetHandle
        bool used = false;    // by this frame
        bool fresh = true;    // made this frame: its picture starts over
        uint32_t request = 0;  // the camera's renderRequest when it drew last (render textures)
        uint32_t width = 0, height = 0;  // the render texture's size when it drew last
        bool drawn = false;    // it has drawn at least once
    };
    // What one of those cameras sees this frame.
    struct CameraView {
        EntityId camera = kInvalidEntity;
        size_t target = 0;            // into cameraTargets_
        uint64_t texture = 0;         // the render texture it draws into (0: a part of the screen)
        CameraViewport viewport;      // its part of the screen
        Camera settings;              // the camera as it was then: what it leaves out (cameraQuality)
        SceneView view;
    };
    // One of GameViewInput::others: a frame of its own and the target its picture is drawn into.
    struct Other;
    bool prepareView();
    void feedLoadingScreens();   // presents them, how far models and shaders are
    void settleLoadingScreens(); // after drawing: whether what the cameras see is there
    void drawViewOverlay(ViewOverlay overlay);
    void renderView(rhi::CommandList& cmd, uint32_t frameIndex);
    void renderPart(rhi::CommandList& cmd, uint32_t frameIndex, ClientFrame& frame, uint32_t& target, const CameraViewport& part, uint32_t output);
    void forgetTargets();
    size_t cameraTarget(EntityId camera);
    void releaseUnusedTargets();
    bool prepareCameraView(EntityId camera, size_t target, float aspect, const SceneLighting& lighting, CameraView& out);
    void renderCameraView(rhi::CommandList& cmd, uint32_t frameIndex, const CameraView& view, uint32_t width, uint32_t height, const HdrState& hdr,
                          bool warmupFrame);

    Config config_;
    std::chrono::steady_clock::time_point last_{};
    double time_ = 0.0;
    float fixedStep_ = 0.0f;
    // the game's view this frame
    GameViewInput input_;
    SceneView view_;
    ViewCuts cuts_;
    std::vector<DrawItem> items_;
    std::vector<ItemView> itemViews_;  // collectGameItems(): the cameras of this frame
    void measureCamera();  // how far it turned and moved: metrics
    Mat4 lastTurn_ = Mat4::identity();
    WorldPosition lastPosition_;
    bool measuredCamera_ = false;
    bool hasCamera_ = false;
    Camera screenSettings_;    // the screen's camera: what it leaves out (cameraQuality)
    std::string screenUpscaler_;  // SceneRenderer::lastUpscaler() of the screen's view
    bool drawScreen_ = false;  // a camera fills the screen (view_ is drawn into the caller's target)
    bool collected_ = false;
    // the other cameras
    CameraPlan plan_;
    std::vector<CameraView> textureViews_, overlayViews_;
    std::vector<CameraTarget> cameraTargets_;
    std::vector<ViewOverlayCamera> overlayCameras_;  // what drawGameOverlays passes on
    const World* targetsWorld_ = nullptr;  // whose cameras cameraTargets_ are
    std::vector<std::unique_ptr<Other>> others_;  // as GameViewInput::others
    bool split_ = false;
    uint32_t partTarget_ = 0;  // this view's target while it is one part of several
    uint64_t shaderHold_ = 0;  // on the first person's loading screen: the first launch prepares shaders without a map
    LoadingScreen* shaderHoldOf_ = nullptr;
    uint64_t frame_ = 0;  // game views prepared (render texture cameras that draw every Nth frame)
};

}  // namespace me::render
