// Package me.animation: the components (all processes, so they replicate), the server's animation
// system in every map instance (state machines, clip start ticks, fields, gameplay events) and the
// client's in every client world (poses for the renderer, fields, cosmetic events).
#include <cmath>

#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/rendering/SkinnedPose.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

namespace me {

namespace {

class AnimationPackage final : public Package, public NetcodeHooks, public SkinPoseSource {
public:
    AnimationPackage() {
        anim::AnimationAssets::registerLoaders();
        setSkinPoseSource(this);
        setAttachmentBoneLocator(&locateBone);  // Attachment::bone: entities that follow a bone
    }
    ~AnimationPackage() override {
        if (skinPoseSource() == this) setSkinPoseSource(nullptr);
        if (attachmentBoneLocator() == &locateBone) setAttachmentBoneLocator(nullptr);
        anim::AnimationAssets::unregisterLoaders();  // (also forgets what was loaded)
    }

    void registerComponents(ComponentRegistry& registry) override { registerAnimationComponents(registry); }

    // Clients pose what they draw. The server poses nothing: it runs the animator state machines
    // (states, gameplay events), which need no poses.
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<anim::AnimationSettings>(); }
    void onClientCreated(ClientHost& client) override {
        auto system = std::make_unique<anim::AnimationSystem>(client.world(), &client);
        system->setSettings(settings_);
        client.addSystem(std::move(system));
    }
    void onInstanceCreated(MapInstance& instance) override {
        auto system = std::make_unique<anim::AnimationServerSystem>(instance.world(), &instance);
        system->setSettings(settings_);
        instance.addSystem(std::move(system));
    }

    static bool locateBone(const World& world, EntityId entity, const char* bone, Vec3& position, Quat& rotation) {
        const anim::AnimationSystem* system = anim::AnimationSystem::forWorld(world);
        anim::Mat34 m;
        if (!system || !system->boneMatrix(entity, bone, m)) return false;
        position = {m.m[0][3], m.m[1][3], m.m[2][3]};
        float r[3][3];
        for (int col = 0; col < 3; ++col) {  // without the bone's scale
            const float len = std::sqrt(m.m[0][col] * m.m[0][col] + m.m[1][col] * m.m[1][col] + m.m[2][col] * m.m[2][col]);
            for (int row = 0; row < 3; ++row) r[row][col] = len > 1e-8f ? m.m[row][col] / len : 0.0f;
        }
        rotation = quatFromMatrix(r);
        return true;
    }

    bool pose(const World& world, EntityId entity, SkinPose& out) const override {
        const anim::AnimationSystem* system = anim::AnimationSystem::forWorld(world);
        if (system && system->pose(entity, out)) return true;
        return anim::PoseOverrides::instance().pose(world, entity, out);  // the editor's previews
    }
    bool capsules(const World& world, EntityId entity, std::vector<PosedCapsule>& out) const override {
        out.clear();
        anim::AnimationSystem* system = anim::AnimationSystem::forWorld(world);
        std::vector<anim::PlacedCapsule> placed;
        if (!system || !system->hitCapsules(entity, placed)) return false;
        out.reserve(placed.size());
        for (const anim::PlacedCapsule& c : placed) out.push_back({c.a, c.b, c.radius});
        return !out.empty();
    }
    void viewed(const World& world, const SkinPoseView* views, size_t count) override {
        if (anim::AnimationSystem* system = anim::AnimationSystem::forWorld(world)) system->viewed(views, count);
    }

private:
    anim::AnimationSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createAnimationPackage() { return std::make_unique<AnimationPackage>(); }

}  // namespace me
