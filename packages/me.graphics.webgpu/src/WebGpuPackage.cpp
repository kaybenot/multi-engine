// Runtime object of package me.graphics.webgpu: while the package is loaded, AppWindow can use WebGPU.
#include "me/packages/Package.h"
#include "me/render/WebGpuBackend.h"

namespace me {
namespace {

class WebGpuPackage final : public Package {
public:
    WebGpuPackage() { render::registerWebGpuBackend(); }
    ~WebGpuPackage() override { render::unregisterWebGpuBackend(); }
};

}  // namespace

std::unique_ptr<Package> createWebGpuPackage() { return std::make_unique<WebGpuPackage>(); }

}  // namespace me
