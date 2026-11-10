// Runtime object of package me.rendering: the rendering components exist in every process
// (servers keep and replicate them; clients and the editor draw them).
#include "me/packages/Package.h"
#include "me/rendering/RenderComponents.h"

namespace me {

namespace {

class RenderingPackage final : public Package {
public:
    void registerComponents(ComponentRegistry& registry) override { registerRenderComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createRenderingPackage() { return std::make_unique<RenderingPackage>(); }

}  // namespace me
