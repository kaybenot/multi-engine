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
//   6. avoids other agents (reciprocal velocity obstacles, the previous tick's neighbors: any thread, any order),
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
struct Neighbor;
class SpatialHash;
class CarvedMesh;
class LiveNavMesh;
struct NavHierarchy;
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
    void describe(nlohmann::json& out) const override;  // agents, paths, ms per tick (the Instances window)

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
    nav::AreaFilter filter(uint32_t agentType, uint32_t areaMask) const;

    // ---- commands of game code (C#), carried out at the start of the next update
    // Puts an agent somewhere else at once (its Transform now; its path from there next tick).
    void warp(EntityId agent, const WorldPosition& position);
    // An agent waiting on a NavLink (its own or the link's auto traverse is off) gets off at the link's end.
    void completeLink(EntityId agent);
    // Switches the polygons inside a NavModifier volume off (closed doors, a raised bridge) or on again, for
    // every agent type, in this instance only (the shared mesh is not changed: the instance's filters skip
    // them). Agents walking through them plan again.
    void setAreaEnabled(EntityId volume, bool enabled);
    // The mesh around a place is made again from what is there now (something was built or torn down), in the background.
    // Works on baked maps and on generated terrain.
    void rebuild(const WorldPosition& center, float radius);
    bool areaEnabled(EntityId volume) const {
        auto it = areaState_.find(volume);
        return it == areaState_.end() || it->second;
    }

    // ---- statistics (the editor's Instances window, the benchmark)
    struct Stats {
        uint32_t agents = 0;
        uint32_t moving = 0;
        uint32_t queued = 0;        // requests waiting for a query slot
        uint32_t searching = 0;     // requests being searched
        uint32_t completed = 0;     // paths found this tick
        uint32_t fromFields = 0;    // of them: taken from a shared flow field (no search of their own)
        uint32_t nodes = 0;         // A* iterations used this tick
        // gather, correction, requests, scatter: wall time; steering, avoidance, movement: CPU time of all threads
        float msGather = 0, msCorrect = 0, msRequests = 0, msSteer = 0, msAvoid = 0, msMove = 0, msScatter = 0;
        float msTotal = 0;
        float msAverage = 0;        // msTotal over the last second or so (the editor's Instances window)
        size_t pathBytes = 0;       // the pool of paths
        size_t pathsInUse = 0;
        uint32_t obstacles = 0;     // carving obstacles in the instance's private meshes
        uint32_t tilesRebuilt = 0;  // this tick
        float msCarve = 0;
        uint32_t liveTiles = 0;     // made while playing (generated or changed ground)
        uint32_t liveWaiting = 0;   // of them: to be made, or being made
        float msLive = 0;           // this tick, on the instance's thread
        float msPerLiveTile = 0;    // in the background, all agent types
        size_t privateMeshBytes = 0;  // copies of meshes this instance carves into (0: it shares the map's)
    };
    const Stats& stats() const { return stats_; }

    // What the editor draws for a selected agent (the path's corners, velocities).
    struct AgentDebug {
        uint32_t status = 0;
        WorldPosition position, target;
        Vec3 desiredVelocity, velocity;
        std::vector<WorldPosition> corners;  // the next corners of its corridor (then the target)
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
    void beginExact(Search& s, Agent& a);  // the exact search of a request (to the next waypoint of a long way)
    void finishPlan(Search& s);             // a plan over the hierarchical graph is ready
    void steer(size_t begin, size_t end, ThreadContext& ctx, float dt);
    void avoid(size_t begin, size_t end, ThreadContext& ctx);
    void catchUp(Agent& a, float seconds, ThreadContext& ctx);
    void buildNeighbors(World& world);
    void carve(World& world);
    // Meshes of ground that no bake has seen: made when the world has some.
    void startLive();
    void updateLive(World& world);
    // The mesh an agent type walks on in this instance: the map's shared one, or the instance's carved copy.
    const dtNavMesh* activeMesh(uint32_t agentType) const;
    // fn(begin, end, context) over the agents (order_), on the threads of the instance's pool
    template <class F>
    void forAgents(size_t grain, F&& fn);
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
    std::vector<std::shared_ptr<const nav::NavHierarchy>> graphs_;  // per agent type (long ways); null: none
    std::vector<const nav::LoadedAgentMesh*> byAgentType_;
    std::vector<std::unique_ptr<nav::NavQuery>> gameplayQueries_;
    // SetAreaEnabled(false) in this instance: polygons per agent type (references of different meshes may be equal),
    // and what each switched-off volume contributed
    std::vector<std::unordered_set<uint64_t>> disabledPolys_;
    std::unordered_map<EntityId, std::vector<std::pair<uint32_t, uint64_t>>> disabledVolumes_;
    std::unordered_map<EntityId, bool> areaState_;  // what game code asked for (at once; applied next update)
    bool areasChanged_ = false;
    std::vector<nav::AreaFilter> filters_;        // per agent type and area mask (index in Agent::filter)
    std::unordered_map<uint64_t, uint32_t> filterOfMask_;
    std::unordered_set<EntityId> waitingLinks_;   // NavLinks with autoTraverse = 0 (agents wait on them)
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
    std::vector<Search*> running_;
    std::vector<std::unique_ptr<ThreadContext>> contexts_;
    // avoidance: the previous tick's positions and velocities (agents, then obstacles) and their grid
    std::vector<nav::Neighbor> neighbors_;
    std::unique_ptr<nav::SpatialHash> hash_;
    // carving obstacles: per agent type, the instance's private copy of the mesh (made at the first one)
    struct Carving;
    std::unique_ptr<Carving> carving_;
    // flow fields: one search from a destination many agents share serves them all
    struct Fields;
    std::unique_ptr<Fields> fields_;
    void serveSharedTargets(uint32_t& budget);
    void dropFields(bool all = false);  // of the agent types whose tiles changed
    // ground generated or changed while playing: meshes_ are its own then
    std::unique_ptr<nav::LiveNavMesh> ground_;
    std::vector<std::vector<uint64_t>> liveChanged_;  // (scratch)
    struct RebuildCommand {
        WorldPosition center;
        float radius;
    };
    std::vector<RebuildCommand> rebuilds_;
    bool tilesChanged_ = false;
    std::vector<uint8_t> typeChanged_;  // per agent type: its tiles changed this tick
    ComponentId obstacleId_ = kInvalidComponent;
    ComponentId linkId_ = kInvalidComponent, modifierId_ = kInvalidComponent;  // resolved at first use

    struct WarpCommand {
        EntityId entity;
        WorldPosition position;
    };
    std::vector<WarpCommand> warps_;
    std::vector<EntityId> linkCompletions_;
    struct AreaCommand {
        EntityId volume;
        bool enabled;
    };
    std::vector<AreaCommand> areaCommands_;
    void applyAreaCommand(World& world, const AreaCommand& c);
    bool areaPolys(World& world, EntityId volume, std::vector<std::pair<uint32_t, uint64_t>>& refs);

    // component ids
    ComponentId agentId_ = kInvalidComponent, transformId_ = kInvalidComponent, destinationId_ = kInvalidComponent;
    ComponentId stateId_ = kInvalidComponent, characterId_ = kInvalidComponent;
    uint32_t transformStride_ = 0, destinationStride_ = 0, stateStride_ = 0, characterStride_ = 0, agentStride_ = 0;
    int32_t arrivedEvent_ = -1, failedEvent_ = -1, linkEvent_ = -1;

    uint64_t tick_ = 0;
    float tickDt_ = 0.05f;
    Stats stats_;
};

}  // namespace me
