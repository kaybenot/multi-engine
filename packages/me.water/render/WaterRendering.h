#pragma once
// Package me.water's part of the Universal Render Pipeline (built with the renderer only:
// ME_WATER_RENDERING). Registers the renderer extension "me.water"; counted, so every package
// object (one per PackageSet) registers and removes it.

namespace me::render {

void registerWaterRendering();
void unregisterWaterRendering();

}  // namespace me::render
