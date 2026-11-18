#pragma once
// The navigation mesh on a client (package me.navigation), when Project Settings > Navigation >
// "Navigation mesh on clients" is on: queries of client code (C# Navigation.SamplePosition, Raycast,
// FindPath: a path preview, what is under the cursor) and debugging. Agents run on the server only.
// Follows the client's map: loads the new map's mesh when the server moves the client.
//
// Streaming maps (open worlds): the client does not load the whole mesh. It keeps the tiles of the cells its
// CellStreamer has at the Full level (the ring around the camera; nav::NavMeshStreamer): a cell's tiles are read
// on a thread when the cell comes in and removed when it goes. Queries beyond that ring find nothing.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshStreamer.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationSettings.h"
#include "me/replication/HostSystem.h"

namespace me {

class ClientHost;

class NavigationClient final : public HostSystem {
public:
    NavigationClient(ClientHost& client, const NavigationSettings& settings);
    ~NavigationClient() override;

    void preUpdate(World& world, float dt) override;  // before client code: the map's mesh is there when it asks
    void update(World& /*world*/, float /*dt*/) override {}

    const NavigationSettings& settings() const { return settings_; }
    const nav::NavMeshSet* meshes() const { return meshes_.get(); }  // null on streaming maps (their tiles: agentMesh)
    const nav::LoadedAgentMesh* agentMesh(uint32_t agentType) const;
    nav::NavQuery* query(uint32_t agentType);
    nav::AreaFilter filter(uint32_t areaMask) const;
    std::string error(uint32_t agentType) const;
    const std::string& map() const { return map_; }
    // Streaming maps: the cells whose tiles the client has (null: the map is loaded whole).
    const nav::NavMeshStreamer* streamer() const { return streamer_.get(); }

private:
    void load(const std::string& map);
    void stream();  // streaming maps: the cells of the Full ring to the streamer (every frame)

    ClientHost& client_;
    NavigationSettings settings_;
    std::string map_;
    bool loaded_ = false;
    std::shared_ptr<const nav::NavMeshSet> meshes_;
    std::unique_ptr<nav::NavMeshStreamer> streamer_;
    std::vector<nav::NavMeshStreamer::Cell> wanted_;  // (reused every frame)
    std::vector<const nav::LoadedAgentMesh*> byAgentType_;
    std::vector<std::unique_ptr<nav::NavQuery>> queries_;
    std::string error_;
};

}  // namespace me
