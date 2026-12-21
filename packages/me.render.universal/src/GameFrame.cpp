#include "me/render/GameFrame.h"

namespace me::render {

bool buildGameView(const GameViewParams& p, SceneView& view) {
    view.time = p.time;
    view.deltaTime = p.deltaTime;
    if (!p.world) return false;
    const EntityId camera = p.camera != kInvalidEntity ? p.camera : findActiveCamera(*p.world);
    if (!cameraView(*p.world, camera, p.aspect, view, p.client)) return false;
    collectLighting(*p.world, view.lighting, p.client);
    collectEnvironment(*p.world, camera, view.cameraPosition, p.defaultVolumeProfile, view.environment, p.client);
    return true;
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
