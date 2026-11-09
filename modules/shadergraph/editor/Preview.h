#pragma once
// A small 3D preview (sphere / cube / plane) with its own renderer and render target, shown as
// an ImGui image that can be orbited with the mouse. Used by the shader graph window (the graph
// being edited, compiled in memory) and the material inspector (a material asset).
#include <memory>
#include <string>

#include <imgui.h>

#include "me/assets/Material.h"
#include "me/render/SceneRenderer.h"

namespace me::shadergraph {

class Preview {
public:
    enum class Shape : int { Sphere, Cube, Plane };

    ~Preview();
    bool init(render::VulkanContext& context, const render::AssetLoader& loader);
    void shutdown();
    bool ready() const { return renderer_ != nullptr; }

    // What to show: a compiled shader not on disk (graph editor) ...
    bool setShader(const CompiledShader& shader, const MaterialFile& values, std::string* error = nullptr);
    // New values for what is shown (live edits: while dragging, before anything is saved).
    void setValues(const MaterialFile& values);
    // ... or a material / shader graph asset.
    void setAsset(uint64_t assetId);
    void invalidate(uint64_t assetId);  // the asset (or a texture) changed on disk
    void clear();

    // Draws the image (and handles orbiting) at the cursor; the next renderOffscreen() fills it.
    void draw(ImVec2 size);
    void renderOffscreen(VkCommandBuffer cmd, uint32_t frameIndex, float time);

    Shape shape = Shape::Sphere;

private:
    render::VulkanContext* context_ = nullptr;
    std::unique_ptr<render::SceneRenderer> renderer_;
    render::MeshHandle meshes_[3] = {};
    render::ShaderHandle shader_ = 0;
    render::MaterialHandle material_ = 0;
    uint64_t asset_ = 0;
    VkDescriptorSet texture_ = VK_NULL_HANDLE;
    uint32_t width_ = 0, height_ = 0;
    bool wanted_ = false;  // draw() was called this frame
    float yaw_ = 0.6f, pitch_ = -0.35f, distance_ = 2.4f;
};

}  // namespace me::shadergraph
