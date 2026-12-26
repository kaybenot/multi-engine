#pragma once
// One frame of a game's picture, the same in a built client (runtime/client), the editor's Game view and
// anything else that shows what a game's camera sees: these are the steps all of them take, in one place, so
// that a build and play mode cannot drift apart.
//
//   render::GameViewParams p{&world, client, aspect, settings.defaultVolumeProfile, time, dt};
//   const bool hasCamera = render::buildGameView(p, view);          // camera, lighting, environment, time
//   view.cut = cuts.update(client, hasCamera);                      // (WorldView.h)
//   if (hasCamera) render::collectDrawItems(world, renderer, client, items);
//   render::applyGameQuality(renderer, settings);                   // the game's quality level and shadow options
//   render::renderGameView(renderer, cmd, frame, view, items, warmupFrame);
#include <cstdint>
#include <vector>

#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

/// Turns the upscaling settings of a quality level into what the renderer draws with on this device: the upscaler that runs
/// (Upscalers::choose; none does: the engine's temporal anti-aliasing), its render scale, temporal anti-aliasing on.
QualityLevel upscaledQuality(const QualityLevel& quality, rhi::Device& device);

// The quality a camera draws with: the game's level without what the camera leaves out (Camera::effects), its render scale
// times the camera's. An effect the level has off stays off. Only settings that belong to one view change: those of things all
// views share (water, visual effects, the sky's update rate, shadow map sizes) stay the level's, so cameras of different
// quality in one frame do not make each other's resources again.
QualityLevel cameraQuality(const QualityLevel& game, const Camera& camera);
// Shadows the camera leaves out: its lights cast none (the shadow maps stay as the other cameras left them).
void applyCameraShadows(const Camera& camera, SceneLighting& lighting);

struct GameViewParams {
    const World* world = nullptr;
    const ClientHost* client = nullptr;  // where interpolated transforms come from (null: the world as it is stored)
    float aspect = 1.0f;                 // width / height of the picture
    uint64_t defaultVolumeProfile = 0;   // Project Settings > Rendering
    float time = 0.0f;                   // seconds, for animated materials
    float deltaTime = 0.0f;
    EntityId camera = kInvalidEntity;    // the camera to look through (kInvalidEntity: the active one, findActiveCamera)
};

// What the world's active camera (or params.camera) sees this frame: the camera, lighting and environment (volumes)
// of `view`, and its time. False without a world or a camera: `view` keeps what it had, except for the time.
bool buildGameView(const GameViewParams& params, SceneView& view);

// The quality a game draws with: the level its code picked (C#: GraphicsSettings.QualityLevel; the project's
// default when it picked none) and the player's shadow options, over the project's settings.
void applyGameQuality(SceneRenderer& renderer, const RenderingSettings& settings);
// Back to the project's settings (the editor's Scene view shares the renderer with the Game view).
void applyProjectQuality(SceneRenderer& renderer, const RenderingSettings& settings);
/// Texture streaming as the project, the quality level in use and the player's choice (C#: GraphicsSettings.TextureMemoryMB)
/// say. The two above do it too; for a renderer that loads assets before it draws.
void applyTextureStreaming(SceneRenderer& renderer, const RenderingSettings& settings);

/// Every frame, after the game's view: asks for the quality level's frame generation (`generate`: the view fills the game's
/// window; else it stops) and tells what runs (upscalingInfo()). quality null: no game is drawn.
void updateUpscaling(rhi::Device& device, const QualityLevel* quality, std::string_view upscaler, bool generate);

// Draws the view. warmupFrame: the frame of a map's shader warm-up, where every pipeline it needs is made
// side by side instead of one after another (docs/design/pipeline-cache.md).
void renderGameView(SceneRenderer& renderer, rhi::CommandList& cmd, uint32_t frame, const SceneView& view, const std::vector<DrawItem>& items,
                    bool warmupFrame = false);

}  // namespace me::render
