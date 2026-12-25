#pragma once
// Package me.lightmaps's part of the Universal Render Pipeline (built with the renderer only: ME_LIGHTMAPS_RENDERING): pages
// loaded around the cameras, and the objects that have a place in them (ExtensionType::light). Counted.
#include <cstdint>

#include "me/lightmaps/LightmapFile.h"

namespace me::render {

class SceneRenderer;

void registerLightmapRendering();
void unregisterLightmapRendering();

/// Reads the bakes again (one was written). Main thread.
void reloadLightmaps();
/// The table of a bake once it has been read (it starts reading it; null: not yet, or it cannot be read: `error`). Main thread.
std::shared_ptr<const lightmaps::LightmapHeader> lightmapTable(uint64_t asset, std::string* error = nullptr);

/// What a renderer has of lightmaps right now (the editor's window, tests).
struct LightmapStats {
    uint32_t pages = 0;        // of the bakes shown
    uint32_t loadedPages = 0;  // of them at full size on the GPU
    uint32_t loading = 0;
    uint32_t objects = 0;      // drawn with a lightmap in the last frame
    uint64_t gpuBytes = 0;
};
LightmapStats lightmapStats(const SceneRenderer& renderer);

}  // namespace me::render
