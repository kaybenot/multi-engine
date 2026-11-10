// The runtime part of the package: one object per process (editor, game server, game client).
#include <cstdint>
#include <memory>

#include "me/core/Log.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/ServerHost.h"
#include "me/world/ComponentRegistry.h"

namespace {

// A component every world of the game knows (C# sees it too, as long as a C# struct with the
// same name and fields exists).
struct Hello {
    uint32_t greetings = 0;
};

class HelloPackage final : public me::Package, public me::NetcodeHooks {
public:
    void registerComponents(me::ComponentRegistry& registry) override {
        registry.add<Hello>("Hello", {ME_FIELD(Hello, greetings, UInt, Reliable)});
    }
    // me.netcode calls these for every server / client world (play mode, game builds).
    void onServerCreated(me::ServerHost& /*server*/) override { me::logInfo("hello from {}", manifest().id); }
};

}  // namespace

namespace me {
std::unique_ptr<Package> createHelloPackage() { return std::make_unique<HelloPackage>(); }
}  // namespace me
