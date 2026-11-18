#pragma once
// The navigation of one map instance (package me.navigation): its navigation meshes (shared with the
// other instances of the map) and its agents. A HostSystem: it runs every server tick after game code and
// before physics (MapInstance::tick).
//
// Agents are data: NavAgent (configuration), NavDestination (where to), NavAgentState (what the system
// says). Every tick the system
//   1. gathers the agents into its own tables (one pass over the dense pool of NavAgent; Transform and the
//      other components through remembered positions in their dense pools, checked in O(1)),
//   2. corrects agents moved by physics or game code (back onto their corridor, or a new path),
//   3. queues path requests (new destinations, invalid or unfinished paths),
//   4. finds paths within a fixed budget of A* nodes per tick (sliced searches in a few query slots),
//   5. steers along the corridors (corners, acceleration, turning, slowing down to stop),
//   6. avoids other agents (reciprocal velocity obstacles; stage 4),
//   7. moves Direct agents along the mesh's surface; CharacterController agents get `move`,
//   8. scatters: Transform, CharacterController.move, NavAgentState, events (NavArrived, NavFailed,
//      NavLinkReached), in entity order.
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/core/Types.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationSettings.h"
#include "me/replication/HostSystem.h"

namespace me {

class MapInstance;
class SimulationCells;

namespace nav {
class PathPool;
struct Corridor;
}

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

    // ---- commands of game code (C#), carried out at the start of the next update
    // Puts an agent somewhere else at once (its Transform now; its path from there next tick).
    void warp(EntityId agent, Vec3 position);

    // ---- statistics (the editor's Instances window, the benchmark)
    struct Stats {
        uint32_t agents = 0;
        uint32_t moving = 0;
        uint32_t queued = 0;        // requests waiting for a query slot
        uint32_t searching = 0;     // requests being searched
        uint32_t completed = 0;     // paths found this tick
        uint32_t nodes = 0;         // A* iterations used this tick
        float msGather = 0, msCorrect = 0, msRequests = 0, msSteer = 0, msAvoid = 0, msMove = 0, msScatter = 0;
        float msTotal = 0;
        size_t pathBytes = 0;       // the pool of paths
        size_t pathsInUse = 0;
    };
    const Stats& stats() const { return stats_; }

    // What the editor draws for a selected agent (the path's corners, velocities).
    struct AgentDebug {
        uint32_t status = 0;
        Vec3 position, target, desiredVelocity, velocity;
        std::vector<Vec3> corners;  // the next corners of its corridor (then the target)
        uint32_t corridorPolys = 0;
        bool partial = false;
    };
    bool debugAgent(EntityId e, AgentDebug& out) const;

    struct Agent;      // (NavigationSystem.cpp)
    struct Search;
    struct ThreadContext;

private:
    void bindMeshes();
    void gather(World& world);
    void addAgent(EntityId e, int64_t index);
    void removeAgent(uint32_t slot);
    void processCommands(World& world);
    void correct(size_t begin, size_t end, ThreadContext& ctx);
    void queueRequests();
    void runSearches();
    void finishSearch(Search& s);
    void steer(size_t begin, size_t end, ThreadContext& ctx, float dt);
    void move(size_t begin, size_t end, ThreadContext& ctx, float dt);
    void scatter(World& world);
    void fail(Agent& a, uint32_t reason);
    ThreadContext& context(size_t worker);
    nav::NavQuery* agentQuery(ThreadContext& ctx, uint32_t agentType);

    World& world_;
    MapInstance* instance_ = nullptr;
    const SimulationCells* cells_ = nullptr;
    NavigationSettings settings_;
    std::shared_ptr<const nav::NavMeshSet> meshes_;
    std::vector<const nav::LoadedAgentMesh*> byAgentType_;
    std::vector<std::unique_ptr<nav::NavQuery>> gameplayQueries_;
    std::unordered_set<uint64_t> disabledPolys_;  // SetAreaEnabled(false) in this instance
    std::vector<nav::AreaFilter> filters_;        // per distinct area mask (index in Agent::filter)
    std::unordered_map<uint32_t, uint32_t> filterOfMask_;
    std::string loadError_;

    // agents: slots (stable while the agent lives), and their order by entity id
    std::vector<Agent> agents_;
    std::vector<uint32_t> freeSlots_;
    std::vector<uint32_t> order_;          // live slots sorted by entity
    std::unordered_map<EntityId, uint32_t> slotOf_;
    bool orderDirty_ = false;
    uint32_t live_ = 0;
    std::unique_ptr<nav::PathPool> paths_;

    // path requests
    std::vector<uint32_t> queue_;          // slots waiting for a search
    std::vector<std::unique_ptr<Search>> searches_;
    std::vector<std::unique_ptr<ThreadContext>> contexts_;

    struct WarpCommand {
        EntityId entity;
        Vec3 position;
    };
    std::vector<WarpCommand> warps_;

    // component ids
    ComponentId agentId_ = kInvalidComponent, transformId_ = kInvalidComponent, destinationId_ = kInvalidComponent;
    ComponentId stateId_ = kInvalidComponent, characterId_ = kInvalidComponent;
    uint32_t transformStride_ = 0, destinationStride_ = 0, stateStride_ = 0, characterStride_ = 0, agentStride_ = 0;
    int32_t arrivedEvent_ = -1, failedEvent_ = -1, linkEvent_ = -1;

    uint64_t tick_ = 0;
    Stats stats_;
};

}  // namespace me
