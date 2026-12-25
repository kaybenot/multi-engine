#include "me/render/GameFrame.h"

#include <cmath>

namespace me::render {

bool buildGameView(const GameViewParams& p, SceneView& view) {
    view.time = p.time;
    view.deltaTime = p.deltaTime;
    if (!p.world) return false;
    const EntityId camera = p.camera != kInvalidEntity ? p.camera : findActiveCamera(*p.world);
    const bool seen = cameraView(*p.world, camera, p.aspect, view, p.client);
    view.time = p.time;  // (cameraView makes a new view)
    view.deltaTime = p.deltaTime;
    if (!seen) return false;
    collectLighting(*p.world, view.lighting, p.client);
    collectEnvironment(*p.world, camera, view.cameraPosition, p.defaultVolumeProfile, view.environment, p.client);
    return true;
}

QualityLevel cameraQuality(const QualityLevel& game, const Camera& camera) {
    QualityLevel q = game;
    const auto draws = [&](uint32_t effect) { return (camera.effects & effect) != 0; };
    if (!draws(kCameraSunShadows)) q.contactShadowSteps = 0;
    if (!draws(kCameraAmbientOcclusion)) q.ambientOcclusion = false;
    if (!draws(kCameraGlobalIllumination)) q.ssgiQuality = q.liveLightQuality = 0;
    if (!draws(kCameraReflections)) q.screenSpaceReflections = false;
    if (!draws(kCameraVolumetricFog)) q.volumetricFog = false;
    if (!draws(kCameraVolumetricClouds)) q.cloudsQuality = 0;
    if (!draws(kCameraPostProcessing)) q.postProcessing = false;
    if (!draws(kCameraDepthOfField)) q.depthOfField = false;
    if (!draws(kCameraMotionBlur)) q.motionBlur = false;
    // a texture that is not drawn every frame has no history: TAA would show one jittered, unsmoothed frame
    const bool history = camera.targetTexture == 0 || camera.renderInterval == 1;
    if (q.antiAliasing == AntiAliasing::TAA && (!history || !draws(kCameraAntiAliasing))) q.antiAliasing = AntiAliasing::FXAA;
    if (msaaSamples(q.antiAliasing) > 1 && !draws(kCameraAntiAliasing)) q.antiAliasing = AntiAliasing::FXAA;
    // (the renderer keeps the product within what the GPU can draw)
    if (std::isfinite(camera.renderScale) && camera.renderScale > 0.0f) q.renderScale *= camera.renderScale;
    return q;
}

void applyCameraShadows(const Camera& camera, SceneLighting& lighting) {
    if ((camera.effects & kCameraSunShadows) == 0) lighting.sunCastShadows = false;
    if ((camera.effects & kCameraLocalShadows) == 0)
        for (SceneLight& light : lighting.lights) light.castShadows = false;
}

void applyGameQuality(SceneRenderer& renderer, const RenderingSettings& settings) {
    const int chosen = activeQualityLevel();
    renderer.setQuality(withQualityOverrides(settings.quality(chosen >= 0 ? static_cast<uint32_t>(chosen) : settings.defaultQuality)));
    renderer.setShadowSettings(withShadowOverrides(settings.shadows));
}

void applyProjectQuality(SceneRenderer& renderer, const RenderingSettings& settings) {
    renderer.setQuality(settings.quality(settings.defaultQuality));
    renderer.setShadowSettings(settings.shadows);
}

void renderGameView(SceneRenderer& renderer, rhi::CommandList& cmd, uint32_t frame, const SceneView& view, const std::vector<DrawItem>& items,
                    bool warmupFrame) {
    if (warmupFrame) {
        rhi::AsyncPipelines async(renderer.device());
        renderer.render(cmd, frame, view, items);
    } else {
        renderer.render(cmd, frame, view, items);
    }
}

}  // namespace me::render
