// Runtime object of package me.netcode: registers the replication components and calls the
// NetcodeHooks of other packages.
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"

namespace me {

void notifyServerCreated(const PackageSet* packages, ServerHost& server) {
    if (packages) packages->each<NetcodeHooks>([&](NetcodeHooks& h) { h.onServerCreated(server); });
}
void notifyServerDestroyed(const PackageSet* packages, ServerHost& server) {
    if (packages) packages->eachReverse<NetcodeHooks>([&](NetcodeHooks& h) { h.onServerDestroyed(server); });
}
void notifyInstanceCreated(const PackageSet* packages, MapInstance& instance) {
    if (packages) packages->each<NetcodeHooks>([&](NetcodeHooks& h) { h.onInstanceCreated(instance); });
}
void notifyInstanceDestroyed(const PackageSet* packages, MapInstance& instance) {
    if (packages) packages->eachReverse<NetcodeHooks>([&](NetcodeHooks& h) { h.onInstanceDestroyed(instance); });
}
void notifyClientCreated(const PackageSet* packages, ClientHost& client) {
    if (packages) packages->each<NetcodeHooks>([&](NetcodeHooks& h) { h.onClientCreated(client); });
}
void notifyClientDestroyed(const PackageSet* packages, ClientHost& client) {
    if (packages) packages->eachReverse<NetcodeHooks>([&](NetcodeHooks& h) { h.onClientDestroyed(client); });
}

namespace {

class NetcodePackage final : public Package {
public:
    void registerComponents(ComponentRegistry& registry) override { registerNetComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createNetcodePackage() { return std::make_unique<NetcodePackage>(); }

}  // namespace me
