// Runtime object of package me.softbody: the components, a system in every world (servers simulate what plays a part in
// the game, clients everything they show), and the source of the vertices the renderer draws them with.
#include <memory>

#include "me/packages/Package.h"
#include "me/rendering/DeformedMesh.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/WorldHost.h"
#include "me/softbody/SoftBodyComponents.h"
#include "me/softbody/SoftBodyModel.h"
#include "me/softbody/SoftBodySystem.h"

namespace me {
namespace {

class SoftBodyPackage final : public Package, public WorldHooks, public DeformedMeshSource {
public:
    SoftBodyPackage() {
        registerSoftBodyAssetLoaders();
        setDeformedMeshSource(this);
    }
    ~SoftBodyPackage() override {
        if (deformedMeshSource() == this) setDeformedMeshSource(nullptr);
        unregisterSoftBodyAssetLoaders();
    }

    void registerComponents(ComponentRegistry& registry) override { registerSoftBodyComponents(registry); }
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<SoftBodySettings>(); }
    void onServerWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<SoftBodySystem>(host, settings_)); }
    void onClientWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<SoftBodySystem>(host, settings_)); }

    bool deformed(const World& world, EntityId entity, DeformedMesh& out) const override {
        if (const SoftBodySystem* system = SoftBodySystem::forWorld(world)) return system->deformed(entity, out);
        return preview_.deformed(world, entity, out);  // the editor's scene: at rest
    }

private:
    SoftBodySettings settings_;
    mutable SoftBodyPreview preview_;
};

}  // namespace

std::unique_ptr<Package> createSoftBodyPackage() { return std::make_unique<SoftBodyPackage>(); }

}  // namespace me
