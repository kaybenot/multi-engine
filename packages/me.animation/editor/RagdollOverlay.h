#pragma once
// The planned bodies of ragdolls in the Scene view (docs/design/ragdolls.md): the capsules the server would make for a
// Ragdoll or RagdollLimb where the model stands now, and how far each joint turns. The plan is the server's own
// (me/animation/Ragdoll.h), so what is drawn is what the game gets. A ragdoll that is active has real bodies, which
// package me.physics draws like all others.
#include <memory>
#include <unordered_map>
#include <vector>

#include "me/animation/Ragdoll.h"

namespace me {
class ClientHost;
}

namespace me::editor {

class EditorContext;
struct SceneOverlay;

class RagdollOverlay {
public:
    explicit RagdollOverlay(EditorContext& context) : context_(context) {}

    void drawMenuItem();  // Gizmos > Show ragdolls
    void draw(const SceneOverlay& view);
    // Under the fields of a Ragdoll / RagdollLimb: what the server makes of the model, or why it makes nothing.
    void drawInspector(World& world, EntityId entity);

private:
    struct Plan {
        std::shared_ptr<const anim::Skeleton> skeleton;
        anim::RagdollOptions options;
        std::vector<anim::RagdollBody> bodies;
        std::vector<anim::Mat34> rest;
    };
    const Plan* planOf(const World& world, EntityId entity);  // null: no skinned model
    // The bones as the Scene view shows them: a playing world's animation, a pose previewed in the edited scene, else the rest pose.
    const std::vector<anim::Mat34>& poseOf(const World& world, EntityId entity, const Plan& plan, Transform& at);
    void drawEntity(const SceneOverlay& view, EntityId entity, bool strong);
    bool showAll() const;

    EditorContext& context_;
    std::unordered_map<EntityId, Plan> plans_;  // kept while the model and the settings stay the same
    std::vector<anim::Mat34> pose_;
};

}  // namespace me::editor
