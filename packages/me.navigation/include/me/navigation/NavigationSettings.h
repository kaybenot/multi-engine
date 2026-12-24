#pragma once
// Project Settings > Navigation (ProjectSettings/Navigation.json): agent types (one navigation mesh
// each), areas (costs), how meshes are baked and what the runtime may spend per tick.
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Export.h"

namespace me {

// Built-in areas (indices; names can not be changed).
enum NavBuiltinArea : uint32_t {
    kNavAreaWalkable = 0,
    kNavAreaNotWalkable = 1,  // never part of a mesh
    kNavAreaWater = 2,        // swimming (package me.water): water surfaces of agent types that swim
    kNavAreaJump = 3,         // NavLinks by default
};

struct NavAgentType {
    std::string name = "Humanoid";
    float radius = 0.4f;     // m (the default CharacterController)
    float height = 1.8f;     // m
    float maxClimb = 0.35f;  // m: steps (CharacterController.stepHeight)
    float maxSlope = 0.87f;  // radians (~50°, CharacterController.maxSlope)
    bool swim = false;       // walks on water surfaces (area Water) instead of around deep water
};

struct NavArea {
    std::string name;
    float cost = 1.0f;          // multiplier of the distance walked on it (>= 1 keeps paths optimal)
    uint32_t color = 0;         // RGBA8 for the editor's overlay (0: picked from the index)
};

struct NavBakeSettings {
    float cellSize = 0.25f;           // m: voxel size on the ground plane
    float cellHeight = 0.1f;          // m: voxel height
    float tileSize = 32.0f;           // m: one tile (a streaming map's cell of 256 m = 8 x 8 tiles)
    float minRegionArea = 4.0f;       // m²: smaller islands are dropped
    float mergeRegionArea = 20.0f;    // m²
    float maxEdgeLength = 12.0f;      // m
    float maxSimplificationError = 1.3f;  // voxels
    float detailSampleDistance = 6.0f;    // voxels (0: no detail mesh)
    float detailSampleMaxError = 1.0f;    // voxel heights
    uint32_t physicsLayers = ~0u;     // which collision layers of Colliders are walked on (bit n = layer n)
    bool autoBake = false;            // bake changed tiles a moment after the scene changes (editor)
};

struct NavRuntimeSettings {
    uint32_t nodesPerTick = 4096;      // A* nodes every instance may expand per tick (all requests together)
    uint32_t querySlots = 8;           // paths computed at once (each with its own search state)
    uint32_t maxSearchNodes = 4096;    // nodes one search may hold (longer paths: hierarchical planning)
    uint32_t tileRebuildsPerTick = 2;  // tiles rebuilt around carving obstacles per tick and instance
    uint32_t sharedTargetAgents = 8;   // this many agents going to one place share a flow field (0: never)
    float flowFieldRadius = 200.0f;    // m around the shared target the flow field covers
    float longPathDistance = 200.0f;   // m (straight line): longer paths are planned over the hierarchical graph first (0: never)
    bool liveTiles = true;             // the server makes tiles while playing: where terrain is generated, and where the ground changes
    float liveDistance = 100.0f;       // m around players (and TerrainAnchors) that generated terrain gets a mesh
    bool clientNavMesh = false;        // clients load the mesh too (queries in client code, debugging)
};

struct NavigationSettings {
    static constexpr const char* kSection = "Navigation";
    static constexpr uint32_t kMaxAgentTypes = 32;  // bits of the agentTypes masks
    static constexpr uint32_t kMaxAreas = 32;

    std::vector<NavAgentType> agentTypes{NavAgentType{}};
    std::vector<NavArea> areas = defaultAreas();
    NavBakeSettings bake;
    NavRuntimeSettings runtime;

    static std::vector<NavArea> defaultAreas();
    // Name of an area or agent type, or "Area N" / "Agent N" for unnamed ones.
    std::string areaName(uint32_t area) const;
    float areaCost(uint32_t area) const { return area < areas.size() ? areas[area].cost : 1.0f; }
    uint32_t areaColor(uint32_t area) const;
    const NavAgentType* agentType(uint32_t index) const { return index < agentTypes.size() ? &agentTypes[index] : nullptr; }
    int32_t findAgentType(const std::string& name) const;
    // What a mesh depends on (bake settings and one agent type): a changed hash rebuilds every tile.
    uint64_t bakeHash(uint32_t agentType) const;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

}  // namespace me
