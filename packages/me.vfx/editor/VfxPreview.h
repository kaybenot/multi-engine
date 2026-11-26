#pragma once
// The VFX Graph window's preview: its own SceneRenderer playing the effect being edited
// (compiled in memory, not saved yet) over a lit ground, orbited with the mouse.
#include <memory>
#include <string>

#include <imgui.h>

#include "me/render/SceneRenderer.h"
#include "me/rendering/VfxEffect.h"

namespace me::vfxgraph {

class VfxPreview {
public:
    ~VfxPreview();
    bool init(rhi::Device& context, render::AssetLoader loader);
    void shutdown();
    bool ready() const { return renderer_ != nullptr; }

    // A newly compiled version: plays from the start (or keeps playing when `keepPlaying`
    // and only property values changed).
    void setEffect(const vfx::CompiledEffect& effect);
    void clear();
    void invalidateAsset(uint64_t asset);  // a texture / mesh changed on disk

    void restart() { ++restart_; }
    void sendEvent(const std::string& name);
    void setOverrides(vfx::PropertyOverrides values) { overrides_ = std::move(values); }

    // Draws the image (orbit: drag, zoom: wheel) at the cursor; the next renderOffscreen() fills it.
    void draw(ImVec2 size);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex, float time);

    render::SceneRenderer::EffectStats stats() const;
    std::string error() const;

    bool playing = true;      // false: paused
    bool stopped = false;     // spawning stopped (OnStop)
    float playRate = 1.0f;
    bool ground = true;
    bool lightsOn = true;     // the sun (off: particle lights show better)
    bool moving = false;      // the effect circles around (world space / Per Distance spawning)
    float bloom = 0.0f;

private:
    static constexpr uint64_t kPreviewAsset = 0x7666785072657669ull;  // "vfxPrevi": never a real asset id

    rhi::Device* context_ = nullptr;
    std::unique_ptr<render::SceneRenderer> renderer_;
    std::shared_ptr<vfx::CompiledEffect> effect_;
    render::MeshHandle plane_ = 0, sphere_ = 0;
    static constexpr uint32_t kPreviewEntity = 1;  // the stand-in model of Position: Mesh (This Entity's Model)
    uint64_t texture_ = 0;  // ImGui texture (uiAddTexture)
    uint32_t width_ = 0, height_ = 0;
    bool wanted_ = false;
    uint32_t restart_ = 0;
    uint64_t instance_ = 1;
    std::vector<vfx::EffectEvent> events_;
    vfx::PropertyOverrides overrides_;
    float yaw_ = 0.7f, pitch_ = -0.3f, distance_ = 7.0f;
    float targetY_ = 1.0f;
    float clock_ = 0.0f, lastTime_ = -1.0f;
};

}  // namespace me::vfxgraph
