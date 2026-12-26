#pragma once
// Offscreen previews of animations: a skinned model posed by a clip or a blend tree, drawn by a
// SceneRenderer of its own on a floor (the Animation Preview window, the Inspector's small preview).
// Like the VFX Graph's preview: draw() puts the image where the cursor is and asks for a frame; the
// package renders it in renderOffscreen(), and only when it was drawn this frame (a hidden window
// costs nothing).
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include "me/animation/AnimationSystem.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

// What poses a figure: a clip of a model file or of a .clip, or a blend tree (its clips by the
// parameters), at a time.
struct PreviewMotion {
    uint64_t asset = 0;  // a model file (with `clip`), a .clip or a .blendtree
    std::string clip;
    float x = 0.0f, y = 0.0f;  // blend tree parameters
    bool valid() const { return asset != 0; }
    std::string label() const;
};

// Weights of blend shapes by the hash of their names (me::blendShapeHash).
using PreviewShapes = std::vector<std::pair<uint32_t, float>>;
// The blend shapes a clip moves on the entity that plays it, at a time in it.
void clipShapes(const anim::AnimationClip& clip, float time, bool loop, PreviewShapes& out);

// Samples a motion on a skeleton (no world, no system): the local pose at a time in seconds (a
// blend tree: its blended cycle, the clips in step). length(): one cycle in seconds.
class MotionSampler {
public:
    void bind(const PreviewMotion& motion, std::shared_ptr<const anim::Skeleton> skeleton);
    bool ready() const { return clip_ || tree_; }
    float length() const;
    void sample(float time, std::vector<anim::BoneTransform>& pose);
    void sampleShapes(float time, PreviewShapes& out) const;  // the blend shapes the motion moves
    const anim::AnimationClip* clip() const { return clip_; }
    const anim::BlendTree* tree() const { return tree_.get(); }
    const std::vector<float>& weights() const { return weights_; }

private:
    PreviewMotion motion_;
    std::shared_ptr<const anim::Skeleton> skeleton_;
    std::shared_ptr<const anim::AnimationClipSet> set_;
    const anim::AnimationClip* clip_ = nullptr;
    std::vector<int> map_;
    std::shared_ptr<const anim::BlendTree> tree_;
    std::vector<std::shared_ptr<const anim::AnimationClipSet>> partSets_;
    std::vector<const anim::AnimationClip*> parts_;
    std::vector<std::vector<int>> partMaps_;
    std::vector<float> weights_;
    std::vector<anim::BoneTransform> scratch_;
    uint64_t generation_ = 0;
};

class PosePreview {
public:
    ~PosePreview();
    bool init(rhi::Device& device, render::AssetLoader loader, const char* label);
    void shutdown();
    bool ready() const { return renderer_ != nullptr; }

    // A figure to draw this frame: the model, its pose (local, the skeleton's order), where it stands.
    struct Figure {
        uint64_t model = 0;
        std::shared_ptr<const anim::Skeleton> skeleton;
        std::vector<anim::BoneTransform> pose;
        Vec3 offset;
        bool tinted = false;  // drawn tinted (the second of a comparison)
        // > 0: drawn as a ghost (see-through, unlit, this opacity, ghostColor; no shadows): onion skin, lead-in poses.
        // Falls back to a tinted solid figure when the renderer has no ghost material.
        float ghost = 0.0f;
        Vec3 ghostColor{0.45f, 0.7f, 1.0f};
        PreviewShapes shapes;  // over the weights of the model file
    };
    std::vector<Figure> figures;

    // A model drawn as it is at a place (a weapon in a figure's hand, a thing on its own): `transform` puts its
    // model space into the preview (rotation, scale and position). `material`: 0 = the importer's materials.
    struct Prop {
        uint64_t model = 0;
        uint64_t material = 0;
        anim::Mat34 transform;
    };
    std::vector<Prop> props;

    // Draws the image at the cursor (orbit: drag, zoom: wheel, middle drag: up / down); overlays are
    // drawn on it afterwards with project().
    void draw(ImVec2 size);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex);
    // World point -> screen point on the last drawn image (false: behind the camera).
    bool project(Vec3 p, ImVec2& out) const;
    // A figure's bone in world space (model space moved by its offset).
    static Vec3 bonePosition(const Figure& f, const std::vector<anim::Mat34>& model, int bone) { return model[static_cast<size_t>(bone)].translation() + f.offset; }
    void frame(Vec3 center, float radius);  // the camera looks at this
    // The bounds of a model's mesh in its own space; false while it is not loaded (or there is no such mesh).
    bool modelBounds(uint64_t model, Vec3& min, Vec3& max);
    void invalidateAsset(uint64_t asset);
    float lastRenderMs() const { return renderMs_; }  // CPU time of the last render (recording)
    uint64_t renders() const { return renders_; }      // frames rendered so far (none while hidden)
    bool ground = true;
    bool grid = true;
    // Whether a left drag on the image orbits the camera (Animation Studio drags bones with it: the right drag
    // and Alt + left drag orbit there).
    bool leftDragOrbits = true;
    // Whether the image was hovered when it was last drawn, and whether the camera moved this frame.
    bool hovered() const { return hovered_; }
    // The ray under a screen point of the last drawn image (world space; false outside it).
    bool ray(ImVec2 screen, Vec3& origin, Vec3& direction) const;
    Vec3 cameraPosition() const;
    // The last rendered picture as RGBA8 rows (top first); false before the first render. Opaque, or with
    // `transparent` alpha 0 where nothing was drawn (from the depth; hide the floor and the grid for that).
    bool readPixels(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height, bool transparent = false);
    // The rectangle of the last drawn image on the screen (for overlays clipped to it).
    ImVec2 imageMin() const { return imageMin_; }
    ImVec2 imageMax() const { return ImVec2(imageMin_.x + imageSize_.x, imageMin_.y + imageSize_.y); }

private:
    render::SceneView makeView() const;
    rhi::Device* device_ = nullptr;
    std::unique_ptr<render::SceneRenderer> renderer_;
    render::MeshHandle plane_ = 0;
    uint64_t texture_ = 0;
    uint32_t width_ = 0, height_ = 0;
    bool wanted_ = false;
    ImVec2 imageMin_{}, imageSize_{};
    bool hovered_ = false;
    float yaw_ = 0.6f, pitch_ = -0.25f, distance_ = 4.0f;
    Vec3 target_{0, 1, 0};
    std::vector<std::vector<float>> palettes_;  // per figure, kept alive while the frame renders
    float renderMs_ = 0.0f;
    uint64_t renders_ = 0;
};

}  // namespace me::editor
