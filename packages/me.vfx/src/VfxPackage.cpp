// Runtime object of package me.vfx: the VisualEffect component (every process: the server
// replicates it), and per client world the cleanup of what game code asked of its effects.
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/vfx/VfxComponents.h"
#include "me/vfx/VfxRuntime.h"
#ifdef ME_VFX_RENDERING
#include "../render/VfxRendering.h"
#endif

namespace me {
namespace {

class VfxPackage final : public Package, public NetcodeHooks {
public:
#ifdef ME_VFX_RENDERING
    VfxPackage() { render::registerVfxRendering(); }  // the renderer plays effects while the package is on
    ~VfxPackage() override { render::unregisterVfxRendering(); }
#endif
    void registerComponents(ComponentRegistry& registry) override { registerVfxComponents(registry); }
    void onClientDestroyed(ClientHost& client) override { vfx::VfxRuntime::instance().forget(&client.world()); }
};

}  // namespace

std::unique_ptr<Package> createVfxPackage() { return std::make_unique<VfxPackage>(); }

}  // namespace me
