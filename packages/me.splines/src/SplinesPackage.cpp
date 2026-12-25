// Runtime object of package me.splines: the components, what moves along curves in every world, and what stands along
// them for physics and the renderer.
#include "ShownAlong.h"
#include "SplineBake.h"
#include "SplineColliders.h"
#include "SplineFollowSystem.h"
#include "me/packages/Package.h"
#include "me/runtime/WorldHost.h"
#include "me/splines/SplineToolComponents.h"
#ifdef ME_SPLINES_RENDERING
#include "../render/SplineItems.h"
#endif

namespace me {
namespace {

class SplinesPackage final : public Package, public WorldHooks {
public:
    SplinesPackage() {
        registerSplineColliders();
        addBakeGeometrySource(&splineBakeGeometry);
#ifdef ME_SPLINES_RENDERING
        render::registerSplineItems();
#endif
    }
    ~SplinesPackage() override {
#ifdef ME_SPLINES_RENDERING
        render::unregisterSplineItems();
#endif
        removeBakeGeometrySource(&splineBakeGeometry);
        forgetShownAlong();
        unregisterSplineColliders();
    }
    void registerComponents(ComponentRegistry& registry) override { registerSplineToolComponents(registry); }
    void onServerWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<SplineFollowSystem>(host)); }
    void onClientWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<SplineFollowSystem>(host)); }
};

}  // namespace

std::unique_ptr<Package> createSplinesPackage() { return std::make_unique<SplinesPackage>(); }

}  // namespace me
