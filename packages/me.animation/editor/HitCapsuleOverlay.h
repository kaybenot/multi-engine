#pragma once
// Hit capsules in the Scene view (me/animation/HitCapsules.h): what shots and blades hit of a skinned character, drawn over
// it. The selected entity's, or every entity's (the Gizmos menu). While editing they follow the pose shown (the Animation
// window's preview, else the model at rest); in play mode the pose of the client in the view, or the one the server
// makes for hits when the view shows the server.
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "me/animation/HitCapsules.h"
#include "me/editor/EditorPackage.h"

namespace me::editor {

class HitCapsuleOverlay {
public:
    explicit HitCapsuleOverlay(EditorContext& context) : context_(context) {}

    void draw(const SceneOverlay& view);
    void drawMenu();  // items of the Gizmos menu

private:
    struct Shape {
        std::shared_ptr<const anim::Skeleton> skeleton;
        float minRadius = -1.0f;
        std::vector<anim::BoneCapsule> capsules;
        std::vector<anim::Mat34> rest;
    };
    const Shape* shapeOf(uint64_t mesh);
    bool place(const SceneOverlay& view, EntityId entity, uint64_t mesh);  // into placed_
    bool setting(const char* key, bool fallback) const;

    EditorContext& context_;
    std::unordered_map<uint64_t, Shape> shapes_;  // per model
    float minRadius_ = 0.015f;
    std::vector<anim::Mat34> model_;
    std::vector<anim::PlacedCapsule> placed_;
};

}  // namespace me::editor
