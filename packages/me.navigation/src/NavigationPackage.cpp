// Runtime object of package me.navigation: the navigation components, and on servers the navigation
// system of every map instance (its navigation meshes, shared by the instances of a map, and its agents).
#include "me/navigation/NavigationComponents.h"
#include "me/navigation/NavigationSettings.h"
#include "me/navigation/NavigationSystem.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
namespace {

class NavigationPackage final : public Package, public NetcodeHooks {
public:
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<NavigationSettings>(); }
    void registerComponents(ComponentRegistry& registry) override { registerNavigationComponents(registry); }
    void onInstanceCreated(MapInstance& instance) override { instance.addSystem(std::make_unique<NavigationSystem>(instance, settings_)); }

private:
    NavigationSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createNavigationPackage() { return std::make_unique<NavigationPackage>(); }

}  // namespace me
