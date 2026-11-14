#include "Preview.h"

#include <algorithm>
#include <cmath>

#include <imgui_impl_vulkan.h>

#include "me/core/Log.h"
#include "me/editor/Platform.h"

namespace me::shadergraph {

Preview::~Preview() { shutdown(); }

bool Preview::init(render::VulkanContext& context, const render::AssetLoader& loader) {
    shutdown();
    context_ = &context;
    renderer_ = std::make_unique<render::SceneRenderer>();
    std::string error;
#ifdef ME_SHADER_DIR
    std::string shaderDir = ME_SHADER_DIR;
#else
    std::string shaderDir = "shaders";
#endif
    if (const auto installed = editor::installedEngineDir(); !installed.empty()) shaderDir = editor::pathToUtf8(installed / "bin" / "shaders");
    if (!renderer_->init(context, shaderDir, &error, 64)) {
        logError("shader graph preview: {}", error);
        renderer_.reset();
        return false;
    }
    renderer_->setAssetLoader(loader);
    meshes_[0] = renderer_->addMesh(makeSphereMesh(0.5f, 64, 32));
    meshes_[1] = 0;  // the built-in cube
    meshes_[2] = renderer_->addMesh(makePlaneMesh(1.2f));
    return true;
}

void Preview::shutdown() {
    if (!renderer_) return;
    if (texture_) {
        VkDescriptorSet old = texture_;
        context_->defer([old] { ImGui_ImplVulkan_RemoveTexture(old); });
        texture_ = VK_NULL_HANDLE;
    }
    renderer_->shutdown();
    renderer_.reset();
    shader_ = 0;
    material_ = 0;
    asset_ = 0;
    width_ = height_ = 0;
}

bool Preview::setShader(const CompiledShader& shader, const MaterialFile& values, std::string* error) {
    if (!renderer_) return false;
    clear();
    shader_ = renderer_->createShader(shader, error);
    if (!shader_) return false;
    material_ = renderer_->createMaterial(shader_, values);
    return true;
}

void Preview::setValues(const MaterialFile& values) {
    if (!renderer_) return;
    if (asset_) renderer_->updateMaterial(renderer_->materialFor(asset_), values);  // a material asset being edited
    else if (material_) renderer_->updateMaterial(material_, values);
}

void Preview::setAsset(uint64_t assetId) {
    if (!renderer_ || (asset_ == assetId && !shader_)) return;
    clear();
    asset_ = assetId;
}

void Preview::invalidate(uint64_t assetId) {
    if (renderer_) renderer_->invalidateAsset(assetId);
}

void Preview::clear() {
    if (!renderer_) return;
    if (material_ && !asset_) renderer_->destroyMaterial(material_);
    if (shader_) renderer_->destroyShader(shader_);
    material_ = 0;
    shader_ = 0;
    asset_ = 0;
}

void Preview::draw(ImVec2 size) {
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
    // orbit: drag; zoom: wheel
    if (ImGui::IsItemHovered()) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.MouseWheel != 0) distance_ = std::clamp(distance_ * (io.MouseWheel > 0 ? 0.9f : 1.0f / 0.9f), 1.0f, 8.0f);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0)) {
            yaw_ -= io.MouseDelta.x * 0.01f;
            pitch_ = std::clamp(pitch_ - io.MouseDelta.y * 0.01f, -1.5f, 1.5f);
        }
        ImGui::SetItemTooltip("%s", "Drag: rotate   Wheel: zoom");
    }
    wanted_ = true;
}

void Preview::renderOffscreen(VkCommandBuffer cmd, uint32_t frameIndex, float time) {
    if (!renderer_ || !wanted_) return;
    wanted_ = false;
    render::SceneView view;
    const Vec3 eye{std::sin(yaw_) * std::cos(pitch_) * distance_, -std::sin(pitch_) * distance_, std::cos(yaw_) * std::cos(pitch_) * distance_};
    view.view = render::lookAt(eye, {0, 0, 0}, {0, 1, 0});
    view.projection = render::perspective(0.7f, static_cast<float>(width_) / static_cast<float>(std::max(height_, 1u)), 0.05f, 100.0f);
    view.cameraPosition = eye;
    view.fovY = 0.7f;
    view.nearPlane = 0.05f;
    view.farPlane = 100.0f;
    view.time = time;
    view.drawGrid = false;
    view.clearColor[0] = view.clearColor[1] = view.clearColor[2] = 0.16f;
    render::DrawItem item;
    item.mesh = meshes_[static_cast<int>(shape)];
    item.material = asset_ ? renderer_->materialFor(asset_) : material_;
    render::SceneInstance& in = item.instance;
    for (float& c : in.color) c = 1.0f;
    in.scale[0] = in.scale[1] = in.scale[2] = 1.0f;
    if (shape == Shape::Cube) {
        in.position[1] = -0.4f;
        in.scale[0] = in.scale[1] = in.scale[2] = 0.8f;
    }
    if (shape == Shape::Plane) in.pitch = 1.5707963f;  // facing +Z
    renderer_->render(cmd, frameIndex, view, std::span<const render::DrawItem>(&item, 1));
}

}  // namespace me::shadergraph
