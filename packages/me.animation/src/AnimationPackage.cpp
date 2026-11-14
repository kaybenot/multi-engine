// Package me.animation: the AnimationPlayer component (all processes, so it replicates), and on
// clients the system that poses skinned models and hands the poses to the renderer.
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/rendering/SkinnedPose.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me {

namespace {

class AnimationPackage final : public Package, public NetcodeHooks, public SkinPoseSource {
public:
    AnimationPackage() { setSkinPoseSource(this); }
    ~AnimationPackage() override {
        if (skinPoseSource() == this) setSkinPoseSource(nullptr);
        anim::AnimationAssets::instance().clear();
    }

    void registerComponents(ComponentRegistry& registry) override { registerAnimationComponents(registry); }

    // Clients pose what they draw. The server poses nothing: it runs the animator state machines
    // (states, gameplay events), which need no poses.
    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<anim::AnimationSystem>(client.world())); }
    void onInstanceCreated(MapInstance& instance) override { instance.addSystem(std::make_unique<anim::AnimatorServerSystem>(instance.world())); }

    bool pose(const World& world, EntityId entity, SkinPose& out) const override {
        const anim::AnimationSystem* system = anim::AnimationSystem::forWorld(world);
        return system && system->pose(entity, out);
    }
};

}  // namespace

std::unique_ptr<Package> createAnimationPackage() { return std::make_unique<AnimationPackage>(); }

}  // namespace me
