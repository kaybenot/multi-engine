#include "me/render/ClientFrame.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <imgui.h>

#include "me/assets/AssetManager.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/packages/Package.h"
#include "me/maps/CellStreamer.h"
#include "me/render/GameWarmup.h"
#include "me/rendering/TextureStreaming.h"
#include "me/render/LoadingPicture.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/FrameHooks.h"
#include "me/runtime/LoadingScreen.h"

namespace me::render {

struct ClientFrame::Other {
    ClientFrame frame;
    const ClientHost* client = nullptr;
    CameraViewport part;
    uint32_t target = 0;  // SceneRenderer::TargetHandle
};

namespace {
bool drawn(const CameraViewport& part) { return part.width > 0.0f && part.height > 0.0f; }

// The renderer's quality while one camera draws: the game's level without what the camera leaves out.
class CameraQualityScope {
public:
    CameraQualityScope(SceneRenderer& renderer, const Camera& camera) : renderer_(renderer), game_(renderer.quality()) {
        renderer_.setQuality(cameraQuality(game_, camera));
    }
    ~CameraQualityScope() { renderer_.setQuality(game_); }
    CameraQualityScope(const CameraQualityScope&) = delete;
    CameraQualityScope& operator=(const CameraQualityScope&) = delete;

private:
    SceneRenderer& renderer_;
    const QualityLevel game_;
};
}  // namespace

ClientFrame::ClientFrame() = default;
ClientFrame::~ClientFrame() = default;

float ClientFrame::begin() {
    perf::frame();  // performance statistics: the frame that ended goes into the ring
    ME_PROFILE_FRAME(config_.profilerFrame);
    AssetManager::instance().pollChanges();  // files of loaded assets that changed are read again (nothing in a build)
    const auto now = std::chrono::steady_clock::now();
    float dt = last_.time_since_epoch().count() ? std::min(std::chrono::duration<float>(now - last_).count(), 0.25f) : 0.0f;
    if (fixedStep_ > 0.0f) dt = fixedStep_;
    last_ = now;
    time_ += dt;
    collected_ = false;
    return dt;
}

void ClientFrame::endUpdate(float dt) {
    perf::set(perf::Stat::TimeStep, static_cast<double>(dt) * 1000.0);
    if (!config_.packages) return;
    ME_PROFILE_SCOPE("Frame: packages");
    config_.packages->each<FrameHooks>([dt](FrameHooks& hooks) { hooks.onFrameUpdated(dt); });
}

bool ClientFrame::prepareGameView(const GameViewInput& input) {
    input_ = input;
    // the pictures of the others on this screen: each keeps its frame (history, camera targets) while they are there
    std::vector<std::unique_ptr<Other>> kept;
    for (const OtherView& view : input.others) {
        auto at = std::find_if(others_.begin(), others_.end(), [&](const auto& o) { return o && o->client == view.client; });
        std::unique_ptr<Other> other = at != others_.end() ? std::move(*at) : std::make_unique<Other>();
        Config config = config_;
        config.editor = false;  // (the quality and the pipeline phase are set once, around all of them)
        other->frame.configure(config);
        other->client = view.client;
        other->part = view.part;
        kept.push_back(std::move(other));
    }
    kept.swap(others_);
    for (auto& gone : kept) {
        if (!gone) continue;
        gone->frame.dropGameView();
        if (config_.renderer && gone->target != 0) config_.renderer->destroyTarget(gone->target);
    }

    const bool split = !input.others.empty() || input.part != CameraViewport{};
    if (split != split_) {
        cuts_ = {};  // it goes into another target: no history there
        split_ = split;
        if (!split && partTarget_ != 0) {
            if (config_.renderer) config_.renderer->destroyTarget(partTarget_);
            partTarget_ = 0;
        }
    }
    auto shape = [&](const CameraViewport& part) { return drawn(part) ? input.aspect * part.width / part.height : input.aspect; };
    for (size_t i = 0; i < others_.size(); ++i) {
        GameViewInput own = input;
        own.others.clear();
        own.part = {};
        own.world = drawn(others_[i]->part) ? input.others[i].world : nullptr;
        own.client = input.others[i].client;
        own.screen = input.others[i].screen;
        own.warmup = nullptr;  // the first player's: the maps' materials are the same
        own.time = input.time >= 0.0 ? input.time : time_;
        own.aspect = shape(others_[i]->part);
        others_[i]->frame.prepareGameView(own);
    }
    input_.aspect = shape(input.part);
    prepareView();
    measureCamera();
    feedLoadingScreens();
    return hasCamera();
}

// With these a recording shows whether a movement is even without a video: at a steady turn every frame's angle should be
// in proportion to its time.
void ClientFrame::measureCamera() {
    static const perf::MetricId turn = perf::metric("Camera turn (degrees)", perf::Unit::Count, perf::Kind::Value, "Frame");
    static const perf::MetricId move = perf::metric("Camera move (m)", perf::Unit::Count, perf::Kind::Value, "Frame");
    double angle = 0.0, way = 0.0;
    if (hasCamera_ && measuredCamera_ && !view_.cut) {
        // the angle between two rotations from the length of their difference: exact for very small ones, where a cosine is not
        double sum = 0.0;
        for (int column = 0; column < 3; ++column)
            for (int row = 0; row < 3; ++row) {
                const double d = static_cast<double>(view_.view.m[column][row]) - static_cast<double>(lastTurn_.m[column][row]);
                sum += d * d;
            }
        angle = 2.0 * std::asin(std::min(std::sqrt(sum / 8.0), 1.0)) * 57.29577951308232;
        way = std::sqrt(static_cast<double>(lengthSq(view_.cameraPosition - lastPosition_)));
    }
    measuredCamera_ = hasCamera_;
    lastTurn_ = view_.view;
    lastPosition_ = view_.cameraPosition;
    perf::set(turn, angle);
    perf::set(move, way);
}

bool ClientFrame::hasCamera() const {
    if (hasCamera_ && drawn(input_.part)) return true;
    return std::any_of(others_.begin(), others_.end(), [](const auto& o) { return o->frame.hasCamera_; });
}

bool ClientFrame::hasCamera(const ClientHost* client) const {
    if (client == input_.client) return hasCamera_;
    return std::any_of(others_.begin(), others_.end(), [&](const auto& o) { return o->client == client && o->frame.hasCamera_; });
}

// What input_'s own world and client show.
bool ClientFrame::prepareView() {
    const GameViewInput& input = input_;
    ++frame_;
    collected_ = false;
    items_.clear();
    textureViews_.clear();
    overlayViews_.clear();
    if (input.world != targetsWorld_) {  // another world: entity ids name other cameras
        for (CameraTarget& t : cameraTargets_) t.used = false;
        releaseUnusedTargets();
        targetsWorld_ = input.world;
    }
    if (input.world) planCameras(*input.world, plan_);
    else plan_ = CameraPlan{};
    GameViewParams params;
    params.world = input.world;
    params.client = input.client && input.interpolate ? input.client : nullptr;
    params.aspect = input.aspect;
    params.defaultVolumeProfile = input.rendering ? input.rendering->defaultVolumeProfile : 0;
    params.time = static_cast<float>(input.time >= 0.0 ? input.time : time_);
    params.deltaTime = input.deltaTime;
    // the screen's camera; with split screen only (no camera fills the screen) the active one's view is still made:
    // overlays and the game's UI are drawn for it, but the screen is the cameras' parts
    params.camera = plan_.screen;
    view_.lighting.sunCastShadows = true;  // (a world without a sun keeps what was there: maybe the camera's choice, below)
    hasCamera_ = buildGameView(params, view_);
    drawScreen_ = hasCamera_ && plan_.screen != kInvalidEntity;
    // a new game or map: the picture starts over (exposure at once, no TAA history)
    view_.cut = cuts_.update(input.client, hasCamera_);
    // ...and behind a loading screen, from the place it shows when it goes
    if (input.screen && input.screen->takeCut()) view_.cut = true;

    // the other cameras: render textures, parts of the screen
    if (input.world && (!plan_.textures.empty() || !plan_.overlays.empty())) {
        for (CameraTarget& t : cameraTargets_) t.used = false;
        SceneLighting lighting;
        if (hasCamera_) lighting = view_.lighting;
        else collectLighting(*input.world, lighting, params.client);
        if (config_.renderer)  // the size of a render texture is the renderer's to know
            for (EntityId e : plan_.textures) {
                const Camera* camera = input.world->get<Camera>(e);
                uint32_t width = 0, height = 0;
                if (!camera || !config_.renderer->renderTextureSize(camera->targetTexture, width, height)) continue;  // no render texture
                // (its target is kept also in the frames it does not draw: the history of its picture goes on)
                const size_t target = cameraTarget(e);
                CameraTarget& t = cameraTargets_[target];
                const bool resized = t.width != width || t.height != height;
                if (!cameraRenderDue(*camera, e, frame_, t.request, !t.drawn || resized)) continue;  // the texture keeps its picture
                CameraView v;
                v.texture = camera->targetTexture;
                if (!prepareCameraView(e, target, static_cast<float>(width) / static_cast<float>(height), lighting, v)) continue;
                if (camera->renderInterval != 1) v.view.cut = true;  // its last picture is frames old: no history to blend
                t.drawn = true;
                t.request = camera->renderRequest;
                t.width = width;
                t.height = height;
                textureViews_.push_back(std::move(v));
            }
        for (EntityId e : plan_.overlays) {
            const Camera* camera = input.world->get<Camera>(e);
            if (!camera) continue;
            CameraView v;
            v.viewport = cameraViewport(*camera);
            // the part's own shape: the screen's aspect times the part's
            const float aspect = input.aspect * (v.viewport.height > 0.0f ? v.viewport.width / v.viewport.height : 1.0f);
            if (prepareCameraView(e, cameraTarget(e), aspect, lighting, v)) {
                overlayViews_.push_back(std::move(v));
                hasCamera_ = true;  // something draws on the screen
            }
        }
        releaseUnusedTargets();
    } else if (!cameraTargets_.empty()) {
        for (CameraTarget& t : cameraTargets_) t.used = false;
        releaseUnusedTargets();
    }
    // (after the other cameras took the lights: what this one leaves out is its own)
    screenSettings_ = Camera{};
    if (drawScreen_)
        if (const Camera* camera = input.world->get<Camera>(plan_.screen)) {
            screenSettings_ = *camera;
            applyCameraShadows(*camera, view_.lighting);
        }
    // the shader warm-up: steps within a time budget (docs/design/pipeline-cache.md)
    // (more of it while a loading screen covers the picture: nobody waits for a smooth frame)
    const bool covered = input.screen && input.screen->covered();
    if (input.warmup) input.warmup->update(input.client, hasCamera_, covered ? std::max(6.0f, input.screen->settings().coveredFrameMs) : 6.0f, covered);
    return hasCamera_;
}

bool ClientFrame::prepareCameraView(EntityId camera, size_t target, float aspect, const SceneLighting& lighting, CameraView& out) {
    const ClientHost* client = input_.client && input_.interpolate ? input_.client : nullptr;
    if (!cameraView(*input_.world, camera, aspect, out.view, client)) return false;
    out.camera = camera;
    out.target = target;
    out.view.lighting = lighting;
    if (const Camera* settings = input_.world->get<Camera>(camera)) {
        out.settings = *settings;
        applyCameraShadows(*settings, out.view.lighting);
    }
    collectEnvironment(*input_.world, camera, out.view.cameraPosition, input_.rendering ? input_.rendering->defaultVolumeProfile : 0,
                       out.view.environment, client);
    out.view.time = view_.time;
    out.view.deltaTime = view_.deltaTime;
    // the game's picture starts over, or this camera's does (it just appeared)
    out.view.cut = view_.cut || cameraTargets_[out.target].fresh;
    return true;
}

size_t ClientFrame::cameraTarget(EntityId camera) {
    size_t free = cameraTargets_.size();
    for (size_t i = 0; i < cameraTargets_.size(); ++i) {
        if (cameraTargets_[i].camera == camera) {
            cameraTargets_[i].used = true;
            cameraTargets_[i].fresh = false;
            return i;
        }
        if (cameraTargets_[i].camera == kInvalidEntity && free == cameraTargets_.size()) free = i;
    }
    if (free == cameraTargets_.size()) cameraTargets_.emplace_back();
    CameraTarget& t = cameraTargets_[free];
    t.camera = camera;
    t.used = true;
    t.fresh = true;
    t.target = config_.renderer ? config_.renderer->createTarget() : 0;
    return free;
}

void ClientFrame::releaseUnusedTargets() {
    // (the slots stay: this frame's views name them by index)
    for (CameraTarget& t : cameraTargets_) {
        if (t.used || t.camera == kInvalidEntity) continue;
        if (config_.renderer && t.target != 0) config_.renderer->destroyTarget(t.target);  // the images go once the GPU is done
        t = CameraTarget{};
    }
}

void ClientFrame::drawGameOverlays(ViewOverlay overlay) {
    if (!split_) {
        drawViewOverlay(overlay);
        return;
    }
    // each person's UI in their part, on the pixels their picture is copied to
    const float scale = overlay.inputScale > 0.0f ? overlay.inputScale : 1.0f;
    auto part = [&](ClientFrame& frame, const CameraViewport& viewport) {
        const PixelRect rect = viewportPixels(viewport, static_cast<uint32_t>(std::max(overlay.width * scale, 0.0f)),
                                              static_cast<uint32_t>(std::max(overlay.height * scale, 0.0f)));
        if (rect.width == 0 || rect.height == 0) return;
        ViewOverlay own = overlay;
        own.x = overlay.x + static_cast<float>(rect.x) / scale;
        own.y = overlay.y + static_cast<float>(rect.y) / scale;
        own.width = static_cast<float>(rect.width) / scale;
        own.height = static_cast<float>(rect.height) / scale;
        if (own.draw) own.draw->PushClipRect(ImVec2(own.x, own.y), ImVec2(own.x + own.width, own.y + own.height), true);
        frame.drawViewOverlay(own);
        if (own.draw) own.draw->PopClipRect();
    };
    part(*this, input_.part);
    for (auto& other : others_) part(other->frame, other->part);
}

void ClientFrame::drawViewOverlay(ViewOverlay overlay) {
    if (!config_.packages || !input_.world) return;
    overlay.world = const_cast<World*>(input_.world);
    overlay.client = input_.client;
    overlay.renderer = config_.renderer;
    overlay.camera = hasCamera_ ? &view_ : nullptr;
    // the cameras on the screen and their parts (the game's UI per part of a split screen)
    overlayCameras_.clear();
    if (drawScreen_) overlayCameras_.push_back({plan_.screen, 0.0f, 0.0f, 1.0f, 1.0f, &view_});
    for (const CameraView& v : overlayViews_)
        overlayCameras_.push_back({v.camera, v.viewport.x, v.viewport.y, v.viewport.width, v.viewport.height, &v.view});
    overlay.cameras = overlayCameras_.data();
    overlay.cameraCount = overlayCameras_.size();
    overlay.editor = config_.editor;
    overlay.dt = input_.deltaTime;
    drawViewOverlays(*config_.packages, overlay);
}

void ClientFrame::collectGameItems() {
    for (auto& other : others_) other->frame.collectGameItems();
    if (collected_) return;
    collected_ = true;
    items_.clear();
    if (!input_.world || !config_.renderer) return;
    if ((!hasCamera_ || !drawn(input_.part)) && textureViews_.empty()) return;
    collectDrawItems(*input_.world, *config_.renderer, input_.client && input_.interpolate ? input_.client : nullptr, items_);
    itemViews_.clear();
    if (drawScreen_) itemViews_.push_back(itemView(view_));
    for (const CameraView& v : overlayViews_) itemViews_.push_back(itemView(v.view));
    for (const CameraView& v : textureViews_) itemViews_.push_back(itemView(v.view));
    collectExtensionItems(*input_.world, *config_.renderer, itemViews_, items_);
    lightDrawItems(*input_.world, *config_.renderer, itemViews_, items_);
    if (SkinPoseSource* source = skinPoseSource()) {
        std::vector<SkinPoseView> views;
        if (drawScreen_) views.push_back(skinPoseView(view_, plan_.screen));
        for (const CameraView& v : overlayViews_) views.push_back(skinPoseView(v.view, v.camera));
        for (const CameraView& v : textureViews_) views.push_back(skinPoseView(v.view, v.camera));
        source->viewed(*input_.world, views.data(), views.size());
    }
}

void ClientFrame::forgetTargets() {
    cameraTargets_.clear();
    others_.clear();
    partTarget_ = 0;
}

void ClientFrame::dropGameView() {
    for (auto& other : others_) {  // their clients went with the game
        other->frame.dropGameView();
        if (config_.renderer && other->target != 0) config_.renderer->destroyTarget(other->target);
    }
    others_.clear();
    input_ = GameViewInput{};
    hasCamera_ = false;
    drawScreen_ = false;
    collected_ = true;  // nothing to collect
    items_.clear();
    textureViews_.clear();
    overlayViews_.clear();
    plan_ = CameraPlan{};
}

// ---------------------------------------------------------------- loading screens

namespace {
// What the pictures of all cameras still wait for. A renderer that streams textures adds here whether what is near is sharp.
size_t thingsOnTheirWay(const SceneRenderer* renderer) {
    if (!renderer) return 0;
    const TextureStreamingInfo& textures = textureStreamingInfo();  // (sharper levels of what is in view)
    return renderer->loadingAssets() + (textures.sharp ? 0 : std::max<size_t>(textures.waiting, 1));
}

size_t cellsOnTheirWay(ClientHost* client) {
    return client && client->cellStreamer() ? client->cellStreamer()->stats().pending : 0;
}
}  // namespace

void ClientFrame::feedLoadingScreens() {
    if (shaderHoldOf_ && shaderHoldOf_ != input_.screen) shaderHoldOf_ = nullptr, shaderHold_ = 0;
    GameWarmup* warmup = input_.warmup;
    const bool shaders = warmup && warmup->blocking() && warmup->builtInScreen() && !config_.editor;
    auto feed = [&](LoadingScreen* screen, const ClientHost* client) {
        if (!screen) return;
        screen->present();
        if (config_.packages && screen->document() != 0)
            config_.packages->each<LoadingScreenHooks>([&](LoadingScreenHooks& hooks) { hooks.prepareLoadingScreen(screen->document()); });
        if (!screen->changingMap() || screen->waitsFor(LoadingStage::Scenes)) return;
        // The files of the map's assets, which the warm-up reads ahead; what nobody read ahead comes when the cameras ask.
        const bool mine = warmup && client && !client->map().empty() && client->awaitedMap().empty() && warmup->map() == client->map();
        screen->stage(LoadingStage::Models, mine ? warmup->preloadProgress() : 1.0f);
        screen->stage(LoadingStage::Shaders, shaders ? std::min(warmup->progress(), 0.99f) : 1.0f);
    };
    feed(input_.screen, input_.client);
    for (const OtherView& other : input_.others) feed(other.screen, other.client);
    // Shaders with no change of map to be a part of: the first launch.
    LoadingScreen* screen = input_.screen;
    if (!screen) return;
    if (shaders && !shaderHold_ && !screen->waitsFor(LoadingStage::Shaders)) {
        shaderHold_ = screen->hold(LoadingScreen::Owner::Engine, "Preparing shaders");
        shaderHoldOf_ = screen;
    }
    if (shaderHold_ && shaders) screen->setProgress(shaderHold_, warmup->progress());
    if (shaderHold_ && !shaders) {
        screen->release(shaderHold_);
        shaderHold_ = 0;
        shaderHoldOf_ = nullptr;
    }
}

void ClientFrame::settleLoadingScreens() {
    // (a warm-up without the engine's screen holds the scene too: the game shows that itself)
    const size_t things = sceneHeld() ? 0 : thingsOnTheirWay(config_.renderer);
    if (input_.screen) input_.screen->viewWaits(things + cellsOnTheirWay(input_.client));
    for (const OtherView& other : input_.others)
        if (other.screen) other.screen->viewWaits(things + cellsOnTheirWay(other.client));
}

void ClientFrame::drawLoadingScreens(const ViewOverlay& area) {
    LoadingPicture picture;
    picture.draw = area.draw;
    picture.renderer = config_.renderer;
    picture.dt = input_.deltaTime;
    if (input_.warmup && input_.warmup->firstLaunchBlocking())
        picture.note = systemPolish() ? "Tylko przy pierwszym uruchomieniu (oraz po zmianie karty graficznej lub sterownika)."
                                      : "Only at the first launch (and after a new graphics card or driver).";
    struct Person {
        LoadingScreen* screen;
        CameraViewport part;
    };
    std::vector<Person> people;
    if (input_.screen) people.push_back({input_.screen, input_.part});
    for (const OtherView& other : input_.others)
        if (other.screen) people.push_back({other.screen, other.part});
    std::vector<const LoadingScreen*> waiting;
    for (const Person& p : people)
        if (p.screen->covers()) waiting.push_back(p.screen);
    const bool whole = people.size() > 1 && waiting.size() == people.size() && waiting.front()->settings().shareScreen;
    // the first launch is everybody's
    const bool first = shaderHold_ != 0 && input_.screen;
    if (whole || first) {
        picture.screen = first ? input_.screen : slowestLoadingScreen(waiting);
        picture.x = area.x, picture.y = area.y, picture.width = area.width, picture.height = area.height;
        drawLoadingPicture(config_.packages, picture);
    } else {
        for (size_t i = 0; i < people.size(); ++i) {
            const CameraViewport& part = people[i].part;
            if (!people[i].screen->shown() || !::me::render::drawn(part)) continue;
            picture.screen = people[i].screen;
            picture.place = static_cast<int32_t>(i);
            picture.x = area.x + area.width * part.x, picture.y = area.y + area.height * part.y;
            picture.width = area.width * part.width, picture.height = area.height * part.height;
            if (area.draw) area.draw->PushClipRect(ImVec2(picture.x, picture.y), ImVec2(picture.x + picture.width, picture.y + picture.height), true);
            drawLoadingPicture(config_.packages, picture);
            if (area.draw) area.draw->PopClipRect();
        }
    }
    for (const Person& p : people) p.screen->drawn();
}

bool ClientFrame::sceneHeld() const {
    // A change of map: there is nothing to see before its world is there, and drawing would only make it take longer. The
    // warm-up's frame is drawn, and everything once only the view is left.
    const bool warmupFrame = input_.warmup && input_.warmup->wantsWarmupFrame();
    const auto waits = [](const LoadingScreen* s) { return s && s->covered() && !s->settling() && s->changingMap() && s->waitsFor(LoadingStage::View); };
    if (!warmupFrame && waits(input_.screen) &&
        std::all_of(input_.others.begin(), input_.others.end(), [&](const OtherView& o) { return waits(o.screen); }))
        return true;
    return !config_.editor && input_.warmup && input_.warmup->blocking() && !input_.warmup->wantsWarmupFrame();
}

void ClientFrame::renderGameView(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (!config_.renderer) return;
    SceneRenderer& renderer = *config_.renderer;
    collectGameItems();
    // the game's own choice (C#: GraphicsSettings.QualityLevel, the game's settings menu) and the player's shadow
    // options, as in a build. In the editor only a played game has them: the edited scene keeps the project's.
    const bool gameQuality = input_.rendering && (!config_.editor || input_.client);
    if (gameQuality) applyGameQuality(renderer, *input_.rendering);
    rhi::Device& device = renderer.device();
    // the editor's other pictures are not the game: pipelines made here count as gameplay only around this one
    if (config_.editor) device.setPipelinePhase(input_.warmup ? input_.warmup->phase() : rhi::PipelinePhase::Editing);
    const bool warmupFrame = input_.warmup && input_.warmup->wantsWarmupFrame();
    const QualityLevel quality = renderer.quality();
    if (!sceneHeld()) {
        if (!split_) {
            renderView(cmd, frameIndex);
        } else {
            const SceneRenderer::TargetHandle output = renderer.target();
            const std::string label = renderer.graph().label();
            const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            renderer.clearPicture(cmd, black);
            renderPart(cmd, frameIndex, *this, partTarget_, input_.part, output);
            for (auto& other : others_) renderPart(cmd, frameIndex, other->frame, other->target, other->part, output);
            renderer.setTarget(output);
            renderer.setLabel(label);
        }
    }
    if (warmupFrame) input_.warmup->warmupFrameDone();
    settleLoadingScreens();
    // frame generation from the next frame on: only the game's own window has a swapchain of its own for it
    const bool whole = !config_.editor && !split_ && drawScreen_ && overlayViews_.empty() && !sceneHeld();
    if (gameQuality) updateUpscaling(device, &quality, screenUpscaler_, whole);
    if (config_.editor) {
        device.setPipelinePhase(rhi::PipelinePhase::Editing);
        if (gameQuality) applyProjectQuality(renderer, *input_.rendering);
    }
}

// One person's picture of several: into a target of its own, in its own size, then into its place.
void ClientFrame::renderPart(rhi::CommandList& cmd, uint32_t frameIndex, ClientFrame& frame, uint32_t& target, const CameraViewport& part, uint32_t output) {
    SceneRenderer& renderer = *config_.renderer;
    renderer.setTarget(output);
    const PixelRect rect = viewportPixels(part, renderer.width(), renderer.height());
    if (rect.width == 0 || rect.height == 0) return;
    if (target == 0) target = renderer.createTarget();
    const HdrState hdr = renderer.hdr();
    renderer.setTarget(target);
    renderer.setHdr(hdr);
    renderer.ensureTarget(rect.width, rect.height);
    frame.renderView(cmd, frameIndex);
    renderer.copyToTarget(cmd, output, rect.x, rect.y);
}

// This frame's own world into the current target.
void ClientFrame::renderView(rhi::CommandList& cmd, uint32_t frameIndex) {
    SceneRenderer& renderer = *config_.renderer;
    const bool warmupFrame = input_.warmup && input_.warmup->wantsWarmupFrame();
    const SceneRenderer::TargetHandle output = renderer.target();  // the caller's: where the screen's picture goes
    const std::string label = renderer.graph().label();
    // game UI drawn into render textures (UiDocument.targetTexture), before the cameras that look at them
    renderer.drawUiTextures(cmd, frameIndex);
    // render textures first: the screen (and cameras later in the list) show this frame's pictures
    for (const CameraView& v : textureViews_) {
        uint32_t width = 0, height = 0;
        if (!renderer.renderTextureSize(v.texture, width, height)) continue;
        renderCameraView(cmd, frameIndex, v, width, height, {}, warmupFrame);
        renderer.copyToRenderTexture(cmd, v.texture);
    }
    renderer.setTarget(output);
    renderer.setLabel(label);
    if (drawScreen_ && input_.world) {
        const CameraQualityScope quality(renderer, screenSettings_);
        renderer.setGenerateFrames(!config_.editor && !split_ && overlayViews_.empty());
        render::renderGameView(renderer, cmd, frameIndex, view_, items_, warmupFrame);
        renderer.setGenerateFrames(false);
        screenUpscaler_ = renderer.lastUpscaler();
    } else if (!overlayViews_.empty()) {  // split screen: the parts go onto black
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        renderer.clearPicture(cmd, black);
    } else {  // nothing to look through: black
        SceneView black;
        black.drawGrid = false;
        black.clearColor[0] = black.clearColor[1] = black.clearColor[2] = 0.0f;
        black.time = view_.time;
        black.deltaTime = view_.deltaTime;
        black.cut = view_.cut;
        items_.clear();
        render::renderGameView(renderer, cmd, frameIndex, black, items_, warmupFrame);
    }
    // parts of the screen, lower priority first: each drawn in its own size, then copied into its place
    const uint32_t screenWidth = renderer.width(), screenHeight = renderer.height();
    const HdrState hdr = renderer.hdr();
    for (const CameraView& v : overlayViews_) {
        const PixelRect rect = viewportPixels(v.viewport, screenWidth, screenHeight);
        if (rect.width == 0 || rect.height == 0) continue;
        renderCameraView(cmd, frameIndex, v, rect.width, rect.height, hdr, warmupFrame);
        renderer.copyToTarget(cmd, output, rect.x, rect.y);
    }
    renderer.setTarget(output);
    renderer.setLabel(label);
}

void ClientFrame::renderCameraView(rhi::CommandList& cmd, uint32_t frameIndex, const CameraView& v, uint32_t width, uint32_t height, const HdrState& hdr,
                                   bool warmupFrame) {
    SceneRenderer& renderer = *config_.renderer;
    const CameraTarget& t = cameraTargets_[v.target];
    if (t.target == 0) return;
    renderer.setTarget(t.target);
    renderer.setHdr(hdr);  // a part of the screen: as the screen
    renderer.ensureTarget(width, height);
    // the Frame Debugger and the profiler name the picture after the camera
    const Name* name = input_.world ? input_.world->get<Name>(v.camera) : nullptr;
    renderer.setLabel(name && name->text[0] ? std::string("Camera ") + name->text : "Camera #" + std::to_string(v.camera));
    const CameraQualityScope quality(renderer, v.settings);
    render::renderGameView(renderer, cmd, frameIndex, v.view, items_, warmupFrame);
}

void ClientFrame::endRender() {
    if (!config_.renderer) return;
    const RenderStats& stats = config_.renderer->stats();
    config_.renderer->reportPerformance();  // draw calls, triangles, GPU time: statistics and profiler counters
    const SceneRenderer& renderer = *config_.renderer;
    const SceneRenderer::TextureStreamingStats textures = renderer.textureStreamingStats();
    const SceneRenderer::TextureStreaming& streaming = renderer.textureStreaming();
    setTextureStreamingInfo({streaming.enabled, renderer.texturesSharp(), textures.waiting, textures.textures, textures.bytes,
                             streaming.enabled ? uint64_t{streaming.memoryMB} << 20 : 0, textures.wanted});
    setLastFrameStats({stats.gpuMs, stats.drawCalls, static_cast<uint64_t>(stats.triangles)});  // C#: GraphicsSettings.LastFrame
}

}  // namespace me::render
