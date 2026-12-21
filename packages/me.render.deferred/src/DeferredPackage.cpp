// Runtime object of package me.render.deferred: while it exists, the Universal Render Pipeline can light with the
// render path Deferred (Project Settings > Rendering > Render path). Nothing else: no components, no systems.
#include "DeferredLighting.h"
#include "me/packages/Package.h"

namespace me {
namespace {

class DeferredPackage final : public Package {
public:
    DeferredPackage() { render::deferred::registerDeferredLighting(); }
    ~DeferredPackage() override { render::deferred::unregisterDeferredLighting(); }
};

}  // namespace

std::unique_ptr<Package> createDeferredPackage() { return std::make_unique<DeferredPackage>(); }

}  // namespace me
