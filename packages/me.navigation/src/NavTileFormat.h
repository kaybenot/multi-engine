#pragma once
// Baked tiles of version 1 files (package me.navigation): Detour's data with positions in floats, as the engine wrote it
// before its Detour worked in doubles. They are converted when they are read, so an old bake keeps working.
#include <cstdint>
#include <vector>

namespace me::nav {

// Tile data for dtNavMesh::addTile. False (and `data` as it was): not a tile in floats.
bool tileFromFloats(std::vector<uint8_t>& data);
// A layer of the TileCache.
bool layerFromFloats(std::vector<uint8_t>& data);

}  // namespace me::nav
