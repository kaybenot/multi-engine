// Runtime object of package me.projectiles: the projectiles of every map instance and client.
#include "me/interactions/Interactions.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/projectiles/Projectiles.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
namespace {

class ProjectilesPackage final : public Package, public NetcodeHooks {
public:
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<interactions::InteractionsSettings>(); }
    void onInstanceCreated(MapInstance& instance) override {
        auto system = std::make_unique<projectiles::ProjectilesServer>(instance);
        // a shot may start as far back as the longest compensation limit of the interaction types
        float limit = 0.0f;
        for (const auto& t : settings_.types) limit = std::max(limit, t.compensationMs);
        system->setMaxBackdate(settings_.types.empty() ? 200.0f : limit);
        instance.addSystem(std::move(system));
    }
    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<projectiles::ProjectilesClient>(client)); }

private:
    interactions::InteractionsSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createProjectilesPackage() { return std::make_unique<ProjectilesPackage>(); }

}  // namespace me
