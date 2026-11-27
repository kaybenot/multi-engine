#include "me/render/ClientFrame.h"

#include <algorithm>

#include "me/assets/AssetManager.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/packages/Package.h"
#include "me/render/GameWarmup.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/FrameHooks.h"

namespace me::render {

float ClientFrame::begin() {
    perf::frame();  // performance statistics: the frame that ended goes into the ring
    ME_PROFILE_FRAME(config_.profilerFrame);
    AssetManager::instance().pollChanges();  // files of loaded assets that changed are read again (nothing in a build)
    const auto now = std::chrono::steady_clock::now();
    const float dt = last_.time_since_epoch().count() ? std::min(std::chrono::duration<float>(now - last_).count(), 0.25f) : 0.0f;
    last_ = now;
    time_ += dt;
    collected_ = false;
    return dt;
}

void ClientFrame::endUpdate(float dt) {
    if (!config_.packages) return;
    ME_PROFILE_SCOPE("Frame: packages");
    config_.packages->each<FrameHooks>([dt](FrameHooks& hooks) { hooks.onFrameUpdated(dt); });
}

bool ClientFrame::prepareGameView(const GameViewInput& input) {
    input_ = input;
    collected_ = false;
    items_.clear();
    GameViewParams params;
    params.world = input.world;
    params.client = input.client && input.interpolate ? input.client : nullptr;
    params.aspect = input.aspect;
    params.defaultVolumeProfile = input.rendering ? input.rendering->defaultVolumeProfile : 0;
    params.time = static_cast<float>(input.time >= 0.0 ? input.time : time_);
    params.deltaTime = input.deltaTime;
    hasCamera_ = buildGameView(params, view_);
    // a new game or map: the picture starts over (exposure at once, no TAA history)
    view_.cut = cuts_.update(input.client, hasCamera_);
    // the shader warm-up: steps within a time budget (docs/design/pipeline-cache.md)
    if (input.warmup) input.warmup->update(input.client, hasCamera_);
    return hasCamera_;
}

void ClientFrame::drawGameOverlays(ViewOverlay overlay) {
    if (!config_.packages || !input_.world) return;
    overlay.world = const_cast<World*>(input_.world);
    overlay.client = input_.client;
    overlay.renderer = config_.renderer;
    overlay.camera = hasCamera_ ? &view_ : nullptr;
    overlay.editor = config_.editor;
    overlay.dt = input_.deltaTime;
    drawViewOverlays(*config_.packages, overlay);
}

void ClientFrame::collectGameItems() {
    if (collected_) return;
    collected_ = true;
    items_.clear();
    if (!hasCamera_ || !input_.world || !config_.renderer) return;
    collectDrawItems(*input_.world, *config_.renderer, input_.client && input_.interpolate ? input_.client : nullptr, items_);
}

void ClientFrame::dropGameView() {
    input_ = GameViewInput{};
    hasCamera_ = false;
    collected_ = true;  // nothing to collect
    items_.clear();
}

bool ClientFrame::sceneHeldByWarmup() const {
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
    if (!sceneHeldByWarmup()) {
        if (hasCamera_ && input_.world) {
            render::renderGameView(renderer, cmd, frameIndex, view_, items_, warmupFrame);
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
    }
    if (warmupFrame) input_.warmup->warmupFrameDone();
    if (config_.editor) {
        device.setPipelinePhase(rhi::PipelinePhase::Editing);
        if (gameQuality) applyProjectQuality(renderer, *input_.rendering);
    }
}

void ClientFrame::endRender() {
    if (!config_.renderer) return;
    const RenderStats& stats = config_.renderer->stats();
    config_.renderer->reportPerformance();  // draw calls, triangles, GPU time: statistics and profiler counters
    setLastFrameStats({stats.gpuMs, stats.drawCalls, static_cast<uint64_t>(stats.triangles)});  // C#: GraphicsSettings.LastFrame
}

}  // namespace me::render
