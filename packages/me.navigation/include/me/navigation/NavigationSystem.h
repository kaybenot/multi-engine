#pragma once
// The navigation of one map instance (package me.navigation): its navigation meshes (shared with the
// other instances of the map) and, from stage 3 on, its agents. A HostSystem: it runs every server
// tick after game code and before physics (MapInstance::tick).
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "me/navigation/NavMesh.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationSettings.h"
#include "me/replication/HostSystem.h"

namespace me {

class MapInstance;
class SimulationCells;

class NavigationSystem final : public HostSystem {
public:
    // A map instance: loads the meshes of its map (NavMeshLibrary).
    NavigationSystem(MapInstance& instance, const NavigationSettings& settings);
    // Without an instance (tests, the benchmark): given meshes, optional sleeping cells.
    NavigationSystem(World& world, const NavigationSettings& settings, std::shared_ptr<const nav::NavMeshSet> meshes,
                     const SimulationCells* cells = nullptr);
    ~NavigationSystem() override;

    void update(World& world, float dt) override;

    const NavigationSettings& settings() const { return settings_; }
    const nav::NavMeshSet* meshes() const { return meshes_.get(); }
    // The mesh of an agent type (index of the settings' agent types), matched by name; null when the
    // map was not baked for it.
    const nav::LoadedAgentMesh* agentMesh(uint32_t agentType) const;
    // Why there is no mesh (the map has none, or an agent type was added after the bake).
    const std::string& loadError() const { return loadError_; }

    // Queries of game code (C# Navigation.*) on the instance's thread: one per agent type, null without a mesh.
    nav::NavQuery* gameplayQuery(uint32_t agentType);
    // A filter with the project's area costs, the mask and the polygons switched off in this instance.
    nav::AreaFilter filter(uint32_t areaMask) const;

private:
    void bindMeshes();

    World& world_;
    MapInstance* instance_ = nullptr;
    const SimulationCells* cells_ = nullptr;
    NavigationSettings settings_;
    std::shared_ptr<const nav::NavMeshSet> meshes_;
    std::vector<const nav::LoadedAgentMesh*> byAgentType_;
    std::vector<std::unique_ptr<nav::NavQuery>> gameplayQueries_;
    std::unordered_set<uint64_t> disabledPolys_;  // SetAreaEnabled(false) in this instance
    std::string loadError_;
};

}  // namespace me
