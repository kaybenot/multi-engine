// Runtime object of package me.actions: the ActionState component, the project's tags, and the actions system of
// every map instance and client.
#include "me/actions/Actions.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
namespace {

class ActionsPackage final : public Package, public NetcodeHooks {
public:
    ActionsPackage() { actions::ActionLibrary::registerLoaders(); }
    ~ActionsPackage() override { actions::ActionLibrary::unregisterLoaders(); }
    void configure(const ProjectSettings& settings) override {
        settings_ = settings.get<actions::ActionsSettings>();
        actions::ActionLibrary::instance().setTags(settings_.tags);
    }
    void registerComponents(ComponentRegistry& registry) override { actions::registerActionComponents(registry); }
    void onInstanceCreated(MapInstance& instance) override {
        instance.addSystem(std::make_unique<actions::ActionsServerSystem>(instance, settings_));
    }
    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<actions::ActionsClientSystem>(client)); }

private:
    actions::ActionsSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createActionsPackage() { return std::make_unique<ActionsPackage>(); }

}  // namespace me
