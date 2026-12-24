#pragma once
// Navigation mesh files of a map (package me.navigation):
//
//   Assets/Maps/Overworld.map
//   Assets/Maps/Overworld.navmesh/       next to the .map file (a map without one: next to its first scene)
//     navmesh.json                       version, tile size, voxel size, agent types (with the hash of their settings)
//     Humanoid.navtiles                  every tile of an agent type: Detour tile data (dtNavMesh::addTile)
//     Humanoid.navlayers                 their TileCache layers (tiles rebuilt around carving obstacles)
//     Humanoid/3_-1.navtiles             streaming maps: the tiles of one map cell per file (clients stream them)
//
// Tile files: "MENAVT" + version byte, uint32 tile count, then per tile int32 x, int32 z, uint64 input
// hash, uint32 polygons, uint32 blob count, per blob uint32 size + bytes. Little endian. A tile without
// blobs had nothing walkable (its hash is kept, so it is not built again). Version 2; files of version 1 (positions in
// floats) are read as well: their tiles are converted.
#include <filesystem>
#include <string>
#include <vector>

#include "me/navigation/NavMeshBuild.h"

namespace me {

struct MapDefinition;
class AssetDatabase;

namespace nav {

inline constexpr const char* kNavMeshFolderExtension = ".navmesh";
inline constexpr const char* kNavMeshIndexFile = "navmesh.json";

// Where a map's navigation meshes are: next to its .map file, else next to its first scene. Empty
// when neither is known.
std::filesystem::path navMeshFolder(const MapDefinition& map, const AssetDatabase& assets);
// A scene file's folder (Assets/Scenes/Level.scene -> Assets/Scenes/Level.navmesh).
std::filesystem::path navMeshFolderOf(const std::filesystem::path& file);

// File name part of an agent type ("Big Ogre" -> "Big_Ogre").
std::string agentFileName(const std::string& agentName);

// Writes a bake (files of agent types and cells that no longer exist are removed). Atomic per file.
bool writeNavMeshFolder(const std::filesystem::path& folder, const NavMeshBake& bake, std::string* error = nullptr);
// Reads a folder. layers: also the TileCache layers (the editor's incremental bake, carving obstacles).
bool readNavMeshFolder(const std::filesystem::path& folder, NavMeshBake& out, bool layers, std::string* error = nullptr);
// The time navmesh.json was written (0: none); a different value = baked again.
int64_t navMeshStamp(const std::filesystem::path& folder);

// Only navmesh.json: the agent types (without tiles) and how many tiles each has in the files (streaming clients
// size their meshes by it before any cell is read).
bool readNavMeshIndex(const std::filesystem::path& folder, NavMeshBake& out, std::vector<uint32_t>* tileCounts = nullptr, std::string* error = nullptr);
// The tiles of one map cell of one agent type (streaming clients). Missing file: empty, true.
bool readNavMeshCell(const std::filesystem::path& folder, const std::string& agentName, int32_t cellX, int32_t cellZ, std::vector<TileData>& out,
                     std::string* error = nullptr);

// One tile container (.navtiles / .navlayers): blobs per tile.
bool writeTileFile(const std::filesystem::path& file, const std::vector<const TileData*>& tiles, bool layers, std::string* error);
bool readTileFile(const std::filesystem::path& file, std::vector<TileData>& tiles, bool layers, std::string* error);

}  // namespace nav
}  // namespace me
