#include "VfxPreview.h"

#include <algorithm>
#include <cmath>

#include <imgui_impl_vulkan.h>

#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/editor/Platform.h"

namespace me::vfxgraph {

VfxPreview::~VfxPreview() { shutdown(); }

bool VfxPreview::init(render::VulkanContext& context, render::AssetLoader loader) {
    shutdown();
    context_ = &context;
    renderer_ = std::make_unique<render::SceneRenderer>();
#ifdef ME_SHADER_DIR
    std::string shaderDir = ME_SHADER_DIR;
#else
    std::string shaderDir = "shaders";
#endif
    if (const auto installed = editor::installedEngineDir(); !installed.empty()) shaderDir = editor::pathToUtf8(installed / "bin" / "shaders");
    std::string error;
    if (!renderer_->init(context, shaderDir, &error, 64)) {
        logError("VFX Graph preview: {}", error);
        renderer_.reset();
        return false;
    }
    // the effect being edited comes from memory, everything it uses (textures, meshes) from the project
    auto fallback = loader.effect;
    loader.effect = [this, fallback](uint64_t id, vfx::CompiledEffect& out) {
        if (id == kPreviewAsset) {
            if (!effect_) return false;
            out = *effect_;
            return true;
        }
        return fallback ? fallback(id, out) : false;
    };
    renderer_->setAssetLoader(std::move(loader));
    plane_ = renderer_->addMesh(makePlaneMesh(40.0f));
    sphere_ = renderer_->addMesh(makeSphereMesh(1.0f, 32, 16));
    return true;
}

void VfxPreview::shutdown() {
    if (!renderer_) return;
    if (texture_) {
        VkDescriptorSet old = texture_;
        context_->defer([old] { ImGui_ImplVulkan_RemoveTexture(old); });
        texture_ = VK_NULL_HANDLE;
    }
    renderer_->shutdown();
    renderer_.reset();
    effect_.reset();
    width_ = height_ = 0;
}

void VfxPreview::setEffect(const vfx::CompiledEffect& effect) {
    if (!renderer_) return;
    effect_ = std::make_shared<vfx::CompiledEffect>(effect);
    renderer_->invalidateAsset(kPreviewAsset);  // the GPU copy is made again, the instance starts over
    ++instance_;
    // the bounds of the first system frame the camera the first time
    if (!effect.systems.empty() && lastTime_ < 0.0f) {
        const Vec3 size = effect.systems[0].boundsSize;
        distance_ = std::clamp(std::max({size.x, size.y, size.z}) * 1.6f, 2.5f, 60.0f);
        targetY_ = effect.systems[0].boundsCenter.y;
    }
}

void VfxPreview::clear() {
    if (!renderer_) return;
    effect_.reset();
    renderer_->invalidateAsset(kPreviewAsset);
}

void VfxPreview::invalidateAsset(uint64_t asset) {
    if (renderer_) renderer_->invalidateAsset(asset);
}

void VfxPreview::sendEvent(const std::string& name) {
    vfx::EffectEvent e;
    e.name = name;
    events_.push_back(std::move(e));
}

render::SceneRenderer::EffectStats VfxPreview::stats() const { return renderer_ ? renderer_->effectStats() : render::SceneRenderer::EffectStats{}; }

std::string VfxPreview::error() const { return renderer_ && effect_ ? renderer_->effectError(kPreviewAsset) : std::string(); }

void VfxPreview::draw(ImVec2 size) {
    if (!renderer_) {
        ImGui::Dummy(size);
        return;
    }
    const uint32_t w = static_cast<uint32_t>(std::max(16.0f, size.x)), h = static_cast<uint32_t>(std::max(16.0f, size.y));
    if (renderer_->ensureTarget(w, h) || !texture_) {
        if (texture_) {
            VkDescriptorSet old = texture_;
            context_->defer([old] { ImGui_ImplVulkan_RemoveTexture(old); });
        }
        texture_ = ImGui_ImplVulkan_AddTexture(renderer_->colorView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    width_ = w;
    height_ = h;
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uint64_t>(texture_))), ImVec2(static_cast<float>(w), static_cast<float>(h)));
    if (ImGui::IsItemHovered()) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.MouseWheel != 0) distance_ = std::clamp(distance_ * (io.MouseWheel > 0 ? 0.9f : 1.0f / 0.9f), 0.5f, 200.0f);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0)) {
            yaw_ -= io.MouseDelta.x * 0.01f;
            pitch_ = std::clamp(pitch_ - io.MouseDelta.y * 0.01f, -1.5f, 1.5f);
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) targetY_ += io.MouseDelta.y * 0.002f * distance_;
        ImGui::SetItemTooltip("%s", "Drag: rotate   Wheel: zoom   Middle drag: up / down");
    }
    wanted_ = true;
}

void VfxPreview::renderOffscreen(VkCommandBuffer cmd, uint32_t frameIndex, float time) {
    if (!renderer_ || !wanted_) return;
    wanted_ = false;
    const float dt = lastTime_ < 0.0f ? 0.0f : std::clamp(time - lastTime_, 0.0f, 0.1f);
    lastTime_ = time;
    if (playing) clock_ += dt * playRate;

    render::SceneView view;
    const Vec3 target{0, targetY_, 0};
    const Vec3 eye = target + Vec3{std::sin(yaw_) * std::cos(pitch_) * distance_, -std::sin(pitch_) * distance_, std::cos(yaw_) * std::cos(pitch_) * distance_};
    view.view = render::lookAt(eye, target, {0, 1, 0});
    view.fovY = 0.9f;
    view.nearPlane = 0.05f;
    view.farPlane = 500.0f;
    view.projection = render::perspective(view.fovY, static_cast<float>(width_) / static_cast<float>(std::max(height_, 1u)), view.nearPlane, view.farPlane);
    view.cameraPosition = eye;
    view.time = time;
    view.deltaTime = dt;
    view.drawGrid = !ground;
    view.clearColor[0] = view.clearColor[1] = view.clearColor[2] = lightsOn ? 0.16f : 0.02f;
    if (!lightsOn) {
        // night: particle lights and emission show
        view.lighting.sunIntensity = 0.0f;
        view.lighting.ambientIntensity = 15.0f;
        view.environment.exposure.fixedEV = 3.5f;
    }
    view.environment.bloom.intensity = bloom;

    render::SceneEffect e;
    e.id = instance_;
    e.asset = effect_ ? kPreviewAsset : 0;
    if (moving) {
        const float a = clock_ * 1.2f;
        e.position = Vec3{std::cos(a) * 2.5f, 0, std::sin(a) * 2.5f};
        e.yaw = -a;
    }
    e.playRate = playRate;
    e.paused = !playing;
    e.stopped = stopped;
    e.restart = restart_;
    e.overrides = overrides_;
    e.events = std::move(events_);
    events_.clear();
    if (effect_) view.lighting.effects.push_back(std::move(e));

    std::vector<render::DrawItem> items;
    if (ground) {
        render::DrawItem item;
        item.mesh = plane_;
        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
        for (float& c : item.instance.color) c = 0.55f;
        item.instance.color[3] = 1.0f;
        items.push_back(item);
    }
    // effects that sample "This Entity's Model" (Position: Mesh) get a stand-in: a sphere
    bool entityMesh = false;
    if (effect_)
        for (const vfx::EffectSystem& s : effect_->systems) entityMesh = entityMesh || s.sampleEntity;
    if (entityMesh) {
        render::DrawItem item;
        item.mesh = sphere_;
        item.entity = kPreviewEntity;
        item.instance.position[1] = 1.0f;
        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 0.8f;
        for (float& c : item.instance.color) c = 0.35f;
        item.instance.color[3] = 1.0f;
        if (moving) {
            const float a = clock_ * 1.2f;
            item.instance.position[0] = std::cos(a) * 2.5f;
            item.instance.position[2] = std::sin(a) * 2.5f;
        }
        items.push_back(item);
        if (!view.lighting.effects.empty()) view.lighting.effects[0].entity = kPreviewEntity;
    }
    renderer_->render(cmd, frameIndex, view, items);
}

}  // namespace me::vfxgraph
