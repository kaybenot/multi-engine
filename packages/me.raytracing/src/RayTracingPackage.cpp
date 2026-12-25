// Runtime object of package me.raytracing. It holds nothing: who wants rays makes a PathTracer (RayTracer.h) for its device.
#include "me/packages/Package.h"

namespace me {
namespace {

class RayTracingPackage final : public Package {};

}  // namespace

std::unique_ptr<Package> createRayTracingPackage() { return std::make_unique<RayTracingPackage>(); }

}  // namespace me
