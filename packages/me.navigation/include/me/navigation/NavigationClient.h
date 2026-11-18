#pragma once
// The navigation mesh on a client (package me.navigation), when Project Settings > Navigation >
// "Navigation mesh on clients" is on: queries of client code (C# Navigation.SamplePosition, Raycast,
// FindPath: a path preview, what is under the cursor) and debugging. Agents run on the server only.
// Follows the client's map: loads the new map's mesh when the server moves the client.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/navigation/NavMesh.h"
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
    const nav::NavMeshSet* meshes() const { return meshes_.get(); }
    const nav::LoadedAgentMesh* agentMesh(uint32_t agentType) const;
    nav::NavQuery* query(uint32_t agentType);
    nav::AreaFilter filter(uint32_t areaMask) const;
    std::string error(uint32_t agentType) const;
    const std::string& map() const { return map_; }

private:
    void load(const std::string& map);

    ClientHost& client_;
    NavigationSettings settings_;
    std::string map_;
    bool loaded_ = false;
    std::shared_ptr<const nav::NavMeshSet> meshes_;
    std::vector<const nav::LoadedAgentMesh*> byAgentType_;
    std::vector<std::unique_ptr<nav::NavQuery>> queries_;
    std::string error_;
};

}  // namespace me
