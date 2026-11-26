// Runtime object of package me.interactions: the project's interaction types, and the interactions system of every
// map instance and client.
#include "me/interactions/Interactions.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
namespace {

class InteractionsPackage final : public Package, public NetcodeHooks {
public:
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<interactions::InteractionsSettings>(); }
    void onInstanceCreated(MapInstance& instance) override {
        instance.addSystem(std::make_unique<interactions::InteractionsServer>(instance, settings_));
    }
    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<interactions::InteractionsClient>(client, settings_)); }

private:
    interactions::InteractionsSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createInteractionsPackage() { return std::make_unique<InteractionsPackage>(); }

}  // namespace me
