#pragma once
// Package me.terrain's part of the Universal Render Pipeline (built with the renderer only:
// ME_TERRAIN_RENDERING). Registers the renderer extension "me.terrain"; counted, so every package
// object (one per PackageSet) registers and removes it.

namespace me::render {

void registerTerrainRendering();
void unregisterTerrainRendering();

}  // namespace me::render
