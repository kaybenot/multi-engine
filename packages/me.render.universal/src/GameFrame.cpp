#include "me/render/GameFrame.h"

#include <algorithm>
#include <cmath>

#include "me/render/FrameGeneration.h"
#include "me/render/LightingPath.h"
#include "me/render/Upscaler.h"
#include "me/rendering/TextureStreaming.h"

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

QualityLevel upscaledQuality(const QualityLevel& quality, rhi::Device& device) {
    QualityLevel q = quality;
    if (q.upscaler.empty()) return q;
    const Upscaler* upscaler = Upscalers::instance().choose(device, q.upscaler);
    q.upscaler = upscaler ? upscaler->id() : "";
    q.renderScale = upscaleRenderScale(q.upscaleQuality, q.renderScale);
    q.antiAliasing = AntiAliasing::TAA;
    return q;
}

QualityLevel cameraQuality(const QualityLevel& game, const Camera& camera) {
    QualityLevel q = game;
    const auto draws = [&](uint32_t effect) { return (camera.effects & effect) != 0; };
    if (!draws(kCameraSunShadows)) q.contactShadowSteps = 0;
    if (!draws(kCameraAmbientOcclusion)) q.ambientOcclusion = false;
    if (!draws(kCameraGlobalIllumination)) q.ssgiQuality = q.liveLightQuality = q.surfaceCacheQuality = 0;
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
    if (q.antiAliasing != AntiAliasing::TAA) q.upscaler.clear();  // (an upscaler needs the history too)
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
    const QualityLevel level = withQualityOverrides(settings.quality(chosen >= 0 ? static_cast<uint32_t>(chosen) : settings.defaultQuality));
    const QualityLevel quality = upscaledQuality(level, renderer.device());
    renderer.setQuality(quality);
    renderer.setRenderPath(withRenderPathOverride(settings.renderPath));
    uint32_t paths = 1u << static_cast<uint32_t>(RenderPath::ClusteredForward);
    if (LightingPathRegistry::instance().forPath(RenderPath::Deferred, renderer.device().caps().tier)) paths |= 1u << static_cast<uint32_t>(RenderPath::Deferred);
    setRenderPathsAvailable(paths);
    applyTextureStreaming(renderer, settings);
    // textures as sharp as at the full size (a render scale of the project's own keeps the look it had)
    const float scale = std::clamp(quality.renderScale, 0.1f, 1.0f);
    const Upscaler* upscaler = Upscalers::instance().find(quality.upscaler);
    renderer.setTextureMipBias(level.upscaler.empty() ? 0.0f : upscaler ? upscaler->mipBias(scale) : std::log2(scale));
    renderer.setShadowSettings(withShadowOverrides(settings.shadows));
}

void applyTextureStreaming(SceneRenderer& renderer, const RenderingSettings& settings) {
    // (the quality level the game has chosen, for the edited scene too: both show the same textures)
    const int chosen = activeQualityLevel(), memory = textureStreamingOverride().memoryMB;
    SceneRenderer::TextureStreaming streaming;
    streaming.enabled = settings.textureStreaming;
    streaming.memoryMB = memory >= 0 ? static_cast<uint32_t>(memory) : settings.quality(chosen >= 0 ? static_cast<uint32_t>(chosen) : settings.defaultQuality).textureMemoryMB;
    streaming.uploadMB = settings.textureUploadMB;
    renderer.setTextureStreaming(streaming);
}

void applyProjectQuality(SceneRenderer& renderer, const RenderingSettings& settings) {
    applyTextureStreaming(renderer, settings);
    QualityLevel quality = settings.quality(settings.defaultQuality);
    quality.upscaler.clear();  // the edited scene is drawn as it is
    renderer.setQuality(quality);
    renderer.setRenderPath(settings.renderPath);
    renderer.setShadowSettings(settings.shadows);
}

void updateUpscaling(rhi::Device& device, const QualityLevel* quality, std::string_view upscaler, bool generate) {
    FrameGeneration& generation = FrameGeneration::instance();
    if (quality && generate) generation.request(device, quality->frameGenerator, upscaler, quality->generatedFrames);
    else generation.stop();

    // what runs here is asked once per set of packages: it does not change while the device lives
    static const rhi::Device* askedDevice = nullptr;
    static uint32_t askedVersion = 0;
    static size_t askedGenerators = 0;
    static UpscalingInfo info;
    const Upscalers& upscalers = Upscalers::instance();
    if (askedDevice != &device || askedVersion != upscalers.version() || askedGenerators != generation.generators().size()) {
        askedDevice = &device;
        askedVersion = upscalers.version();
        askedGenerators = generation.generators().size();
        info = {};
        const auto entry = [&](auto& what) {
            UpscalingInfo::Entry e{what.id(), what.name()};
            e.available = what.available(device, &e.reason);
            if (e.available) e.reason.clear();
            return e;
        };
        for (Upscaler* u : upscalers.all()) info.upscalers.push_back(entry(*u));
        for (FrameGenerator* g : generation.generators()) {
            info.frameGenerators.push_back(entry(*g));
            if (info.frameGenerators.back().available) info.frameGenerators.back().maxFrames = g->maxFrames(device);
        }
    }
    info.upscaler = upscaler;
    info.generatedFrames = generation.frames();
    info.frameGenerator = info.generatedFrames ? generation.active()->id() : "";
    setUpscalingInfo(info);

    std::string problem;
    if (quality && quality->generatedFrames > 0 && info.generatedFrames == 0) {
        if (!generate) problem = "not with a split screen or a second camera over the picture";
        else if (!generation.requested()) {
            problem = generation.failure();
            for (const UpscalingInfo::Entry& e : info.frameGenerators)
                if (problem.empty() && e.id == quality->frameGenerator) problem = e.reason;
            if (problem.empty()) problem = "nothing on this computer can generate frames";
        }
    }
    setFrameGenerationProblem(std::move(problem));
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
