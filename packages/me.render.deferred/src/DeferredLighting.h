#pragma once
// The lighting path "me.render.deferred" (me/render/LightingPath.h): the render path Deferred of the Universal
// Render Pipeline. Registered while the package is loaded (DeferredPackage.cpp); counted, so every package object
// (one per PackageSet) registers and removes it.
#include <memory>

#include "me/render/LightingPath.h"

namespace me::render::deferred {

inline constexpr const char* kLightingPathId = "me.render.deferred";

/// The lighting path's type (what registerDeferredLighting adds to LightingPathRegistry).
LightingPathType deferredLightingType();
std::unique_ptr<LightingPath> createDeferredLighting();

void registerDeferredLighting();
void unregisterDeferredLighting();

}  // namespace me::render::deferred
