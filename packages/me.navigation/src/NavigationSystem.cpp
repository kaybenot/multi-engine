// The navigation system of a map instance: agents walking on the navigation mesh (see NavigationSystem.h).
#include "me/navigation/NavigationSystem.h"
#include "me/core/Performance.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <queue>

#include <nlohmann/json.hpp>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "NavAvoidance.h"
#include "NavCarving.h"
#include "NavCorridor.h"
#include "NavDetour.h"
#include "NavLive.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/core/Profiler.h"
#include "me/maps/Maps.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/navigation/NavigationComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/replication/MapInstance.h"
#include "me/replication/SimulationCells.h"
#include "me/replication/WorkerPool.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

using nav::Corners;
using nav::Corridor;
using nav::DtPos;
using nav::fromDt;

namespace {

using Clock = std::chrono::steady_clock;
float msBetween(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<float, std::milli>(b - a).count(); }

float length2D(Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); }
float distance2D(const WorldPosition& a, const WorldPosition& b) { return length2D(b - a); }

enum Request : uint8_t { kNoRequest = 0, kQueued = 1, kSearching = 2 };

constexpr float kOptimizeRangeRadii = 30.0f;  // visibility shortcuts look this many agent radii ahead
constexpr uint32_t kVisibilityEvery = 4;       // ticks between visibility optimizations of an agent
constexpr uint32_t kTopologyEvery = 40;         // ticks between topology optimizations
constexpr int kContinueAtPolys = 6;             // an unfinished corridor is planned further when this few polygons are left
constexpr uint32_t kWaitForGround = 200;        // ticks an agent waits for a mesh that is being made
constexpr float kLookaheadTiles = 2.5f;         // long ways: the exact search goes this many tiles along the graph's plan

}  // namespace

// ---------------------------------------------------------------- internal state

struct NavigationSystem::Agent {
    EntityId entity = kInvalidEntity;
    bool alive = false;
    // where its components are in their dense pools (checked every tick, looked up again only when moved)
    int64_t iAgent = -1, iTransform = -1, iDest = -1, iState = -1, iCharacter = -1;
    NavAgent cfg;
    uint32_t filter = 0;  // filters_ index (its area mask)
    float radius = 0.4f, height = 1.8f;
    bool hasTransform = false;

    WorldPosition pos;        // where it is (gathered)
    WorldPosition written;    // where the system put it last tick (Direct): a different Transform = moved by game code
    bool hasWritten = false;
    Vec3 vel, desired, planned;  // velocity; what steering wants; after avoidance
    float yaw = 0.0f;
    uint8_t lod = 0;
    bool active = true;       // simulated this tick (not asleep, its Far tick)
    float stepDt = 0.0f;      // seconds this tick covers (Far agents: several ticks at once)

    uint32_t status = 0, failReason = 0;
    uint32_t seenVersion = 0;
    bool versionSeen = false;
    bool hasDestination = false;
    WorldPosition target;     // what game code asked for
    Corridor corridor;
    bool partial = false;     // the corridor stops before the goal: planned further on the way (long paths)
    bool growing = false;     // partial because the mesh is still being made around it
    bool unreachable = false; // the goal cannot be reached: walks as close as it can
    // long ways over the hierarchical graph: how far the goal was at the last plan, and plans that got no closer
    float planDistance = 0.0f;
    uint8_t stalls = 0;
    // the plan over the graph (PathPool block of node indices; the first kMaxPathPolys portals of it) and the next one
    uint32_t plan = 0;
    uint16_t planCount = 0, planNext = 0;
    bool planComplete = false;  // the goal follows its last portal (not cut at the block size)
    uint8_t request = kNoRequest;
    bool wantRequest = false;
    uint32_t waited = 0;      // ticks for the mesh at its start or its goal (made while playing)
    uint64_t queuedAt = 0;
    float remaining = 0.0f;
    bool arrivedNow = false, failedNow = false;
    bool avoided = false;   // planned by ORCA this tick: the velocity is taken as it is (acceleration was applied before)
    bool teleport = false;  // moved by the system itself (catching up after sleep, links): written even for characters
    // on a NavLink (off-mesh connection): from linkStart to linkEnd in a straight line, or waiting for CompleteLink
    EntityId link = kInvalidEntity;
    WorldPosition linkStart, linkEnd;
    float linkProgress = 0.0f;  // 0..1
    bool linkWaiting = false;
    bool linkReachedNow = false;
};

struct NavigationSystem::Search {
    uint32_t slot = UINT32_MAX;
    EntityId entity = kInvalidEntity;
    uint32_t agentType = 0;
    std::vector<std::unique_ptr<nav::NavQuery>> queries;  // per agent type (each holds its own node pool)
    nav::AreaFilter filter;   // Detour keeps a pointer to it while the search runs
    dtNavMeshQuery* query = nullptr;
    bool active = false;
    dtStatus status = 0;
    dtPolyRef goalRef = 0;
    WorldPosition start, goal;
    uint32_t budget = 0;
    uint32_t used = 0;
    int done = 0;  // iterations of the last round
    bool segment = false;  // a long way: this search goes only to a waypoint of the hierarchical plan
    // the request: where it starts, where it ends (the exact search may go only to a waypoint)
    dtPolyRef startRef = 0, finalRef = 0;
    double startPos[3] = {0, 0, 0}, finalPos[3] = {0, 0, 0};
    // first a plan over the hierarchical graph (long ways), then the exact search
    std::unique_ptr<nav::HierarchyPlanner> planner;
    bool planning = false;
    nav::HierarchyPlanner::Result planResult = nav::HierarchyPlanner::Result::NoWay;
};

namespace {
// Forgets an agent's plan over the graph (a new destination, no progress, a waypoint it could not reach).
void dropPlan(nav::PathPool& paths, NavigationSystem::Agent& a) {
    if (a.plan) paths.release(a.plan);
    a.plan = 0;
    a.planCount = a.planNext = 0;
    a.planComplete = false;
}
}  // namespace

struct NavigationSystem::Carving {
    std::vector<std::unique_ptr<nav::CarvedMesh>> meshes;  // per agent type
    std::vector<uint8_t> failed;                            // per agent type: could not carve (reported once)
    std::unordered_map<EntityId, nav::CarveObstacle> obstacles;
    std::unordered_map<EntityId, float> thresholds;
    std::vector<uint64_t> changed;
};

struct NavigationSystem::ThreadContext {
    std::vector<std::unique_ptr<nav::NavQuery>> queries;  // per agent type
    uint32_t moving = 0;
    float msSteer = 0, msAvoid = 0, msMove = 0;
    uint32_t neighbors[16];
};

// ---------------------------------------------------------------- construction

namespace {
std::vector<FieldDesc> entityField(const char* name, uint32_t offset) { return {FieldDesc{name, offset, sizeof(EntityId), FieldKind::UInt}}; }
}  // namespace

NavigationSystem::NavigationSystem(MapInstance& instance, const NavigationSettings& settings)
    : world_(instance.world()), instance_(&instance), cells_(&instance.simulation()), settings_(settings), paths_(std::make_unique<nav::PathPool>()) {
    const MapDefinition* map = instance.host().mapDefinition(instance.map());
    const AssetDatabase* assets = activeAssets();
    if (!map || !assets) {
        loadError_ = map ? "no asset database in this process" : "map " + instance.map() + " is not known to the server";
    } else {
        const std::filesystem::path folder = nav::navMeshFolder(*map, *assets);
        if (folder.empty()) loadError_ = "map " + map->name + " has no file to keep a navigation mesh next to";
        else meshes_ = nav::NavMeshLibrary::instance().acquire(folder, &loadError_);
    }
    if (meshes_)
        logInfo("{}: navigation mesh {} ({} agent types, {:.1f} MB, shared by the instances of the map)", instance.name(),
                meshes_->folder.filename().string(), meshes_->agents.size(), static_cast<double>(meshes_->bytes()) / (1024.0 * 1024.0));
    bindMeshes();
}

NavigationSystem::NavigationSystem(World& world, const NavigationSettings& settings, std::shared_ptr<const nav::NavMeshSet> meshes,
                                   const SimulationCells* cells)
    : world_(world), cells_(cells), settings_(settings), meshes_(std::move(meshes)), paths_(std::make_unique<nav::PathPool>()) {
    if (!meshes_) loadError_ = "no navigation mesh";
    bindMeshes();
}

NavigationSystem::~NavigationSystem() = default;

// ---------------------------------------------------------------- ground made while playing

void NavigationSystem::startLive() {
    if (ground_) return;
    ground_ = std::make_unique<nav::LiveNavMesh>(settings_, meshes_, activeAssets());
    meshes_ = ground_->meshes();
    // the hierarchical graphs stay: a portal that is gone is a waypoint that cannot be reached (planned again)
    byAgentType_.assign(settings_.agentTypes.size(), nullptr);
    for (size_t i = 0; i < byAgentType_.size(); ++i) byAgentType_[i] = &meshes_->agents[i];
    loadError_.clear();
    if (carving_)  // (searches and queries take the new meshes by themselves; copies of the old ones are made again)
        for (size_t i = 0; i < carving_->meshes.size(); ++i) {
            carving_->meshes[i].reset();
            carving_->failed[i] = 0;
        }
    typeChanged_.assign(byAgentType_.size(), 1);
    tilesChanged_ = true;
    logInfo("{}: tiles of the navigation mesh are made while playing (the ground is generated or changes)", instance_ ? instance_->name() : std::string("navigation"));
}

void NavigationSystem::rebuild(const WorldPosition& center, float radius) { rebuilds_.push_back({center, radius}); }

void NavigationSystem::updateLive(World& world) {
    stats_.msLive = 0.0f;
    if (!ground_ && rebuilds_.empty() && (!settings_.runtime.liveTiles || tick_ % 4 != 1 || !nav::LiveNavMesh::needed(world, meshes_ != nullptr))) return;
    const auto t0 = Clock::now();
    startLive();
    for (const RebuildCommand& r : rebuilds_) ground_->rebuild(r.center, r.radius);
    rebuilds_.clear();
    std::vector<Vec3> players;
    if (instance_) instance_->hostPlayers(players);
    for (auto& list : liveChanged_) list.clear();
    ground_->update(world, players, liveChanged_);
    bool any = false;
    for (uint32_t type = 0; type < byAgentType_.size() && type < liveChanged_.size(); ++type) {
        if (liveChanged_[type].empty()) continue;
        any = true;
        typeChanged_[type] = 1;
        tilesChanged_ = true;
        // the instance's carved copy gets the new tiles too
        if (!carving_ || type >= carving_->meshes.size() || !carving_->meshes[type]) continue;
        nav::CarvedMesh& carved = *carving_->meshes[type];
        carved.setShared(byAgentType_[type]->mesh.get());
        for (const uint64_t key : liveChanged_[type]) {
            const auto x = static_cast<int32_t>(static_cast<uint32_t>(key >> 32)), z = static_cast<int32_t>(static_cast<uint32_t>(key));
            if (carved.replace(x, z, ground_->tile(type, key))) continue;
            carving_->meshes[type].reset();  // no room: carve() makes a larger one; its references mean other polygons
            for (Agent& a : agents_)
                if (a.alive && a.cfg.agentType == type) a.corridor.count = 0, a.wantRequest = a.hasDestination && a.status == static_cast<uint32_t>(NavStatus::Moving);
            break;
        }
    }
    if (any)  // volumes that game code switched off: their polygons in the new tiles too
        for (const auto& [volume, enabled] : areaState_)
            if (!enabled && disabledVolumes_.count(volume)) {
                applyAreaCommand(world, {volume, true});
                applyAreaCommand(world, {volume, false});
            }
    stats_.liveTiles = ground_->stats().tiles;
    stats_.liveWaiting = ground_->stats().waiting;
    stats_.msPerLiveTile = ground_->stats().msPerTile;
    stats_.msLive = msBetween(t0, Clock::now());
}

void NavigationSystem::bindMeshes() {
    byAgentType_.assign(settings_.agentTypes.size(), nullptr);
    disabledPolys_.resize(settings_.agentTypes.size());  // never resized again: filters point into it
    if (meshes_)
        for (size_t i = 0; i < settings_.agentTypes.size(); ++i) {
            const nav::LoadedAgentMesh* mesh = meshes_->find(settings_.agentTypes[i].name);
            byAgentType_[i] = mesh;
            if (!mesh && loadError_.empty())
                loadError_ = "agent type " + settings_.agentTypes[i].name + " has no navigation mesh in this map (bake it again)";
        }
    // the hierarchical graphs (read from the map's folder now, not in a tick)
    graphs_.assign(settings_.agentTypes.size(), nullptr);
    if (meshes_)
        for (size_t i = 0; i < settings_.agentTypes.size(); ++i)
            if (byAgentType_[i]) graphs_[i] = meshes_->hierarchyOf(settings_.agentTypes[i].name);
    const ComponentRegistry& reg = world_.registry();
    agentId_ = reg.idOf(kNavAgentName);
    transformId_ = reg.idOf(kTransformName);
    destinationId_ = reg.idOf(kNavDestinationName);
    stateId_ = reg.idOf(kNavAgentStateName);
    characterId_ = reg.idOf(kCharacterControllerName);
    auto stride = [&](ComponentId c) { return c == kInvalidComponent ? 0u : reg.get(c).stride; };
    agentStride_ = stride(agentId_);
    transformStride_ = stride(transformId_);
    destinationStride_ = stride(destinationId_);
    stateStride_ = stride(stateId_);
    characterStride_ = stride(characterId_);
    // events, described with the field names of their C# mirrors
    EventBus& events = world_.events();
    arrivedEvent_ = events.registerType<NavArrived>(kNavArrivedName, entityField("Entity", offsetof(NavArrived, entity)));
    failedEvent_ = events.registerType<NavFailed>(kNavFailedName, {FieldDesc{"Entity", offsetof(NavFailed, entity), sizeof(EntityId), FieldKind::UInt},
                                                                   FieldDesc{"Reason", offsetof(NavFailed, reason), sizeof(uint32_t), FieldKind::UInt}});
    linkEvent_ = events.registerType<NavLinkReached>(kNavLinkReachedName,
                                                     {FieldDesc{"Entity", offsetof(NavLinkReached, entity), sizeof(EntityId), FieldKind::UInt},
                                                      FieldDesc{"Link", offsetof(NavLinkReached, link), sizeof(EntityId), FieldKind::UInt},
                                                      FieldDesc{"Start", offsetof(NavLinkReached, start), sizeof(WorldPosition), FieldKind::Vec3},
                                                      FieldDesc{"End", offsetof(NavLinkReached, end), sizeof(WorldPosition), FieldKind::Vec3}});
}

const nav::LoadedAgentMesh* NavigationSystem::agentMesh(uint32_t agentType) const {
    return agentType < byAgentType_.size() ? byAgentType_[agentType] : nullptr;
}

nav::NavQuery* NavigationSystem::gameplayQuery(uint32_t agentType) {
    // (game code that asks before the first update: an empty mesh is no error, the ground is on its way)
    if (!ground_ && !agentMesh(agentType) && settings_.runtime.liveTiles && nav::LiveNavMesh::needed(world_, meshes_ != nullptr)) startLive();
    const dtNavMesh* mesh = activeMesh(agentType);
    if (!mesh) return nullptr;
    if (gameplayQueries_.size() < byAgentType_.size()) gameplayQueries_.resize(byAgentType_.size());
    auto& q = gameplayQueries_[agentType];
    if (!q) q = std::make_unique<nav::NavQuery>();
    if (q->mesh() != mesh) q->init(mesh, settings_.runtime.maxSearchNodes);  // (the instance started carving)
    return q.get();
}

nav::AreaFilter NavigationSystem::filter(uint32_t agentType, uint32_t areaMask) const {
    nav::AreaFilter f;
    f.setAreas(settings_, areaMask);
    if (agentType < disabledPolys_.size()) f.setDisabled(&disabledPolys_[agentType]);
    return f;
}

const dtNavMesh* NavigationSystem::activeMesh(uint32_t agentType) const {
    if (carving_ && agentType < carving_->meshes.size() && carving_->meshes[agentType]) return carving_->meshes[agentType]->mesh();
    const nav::LoadedAgentMesh* mesh = agentMesh(agentType);
    return mesh ? mesh->mesh.get() : nullptr;
}

NavigationSystem::ThreadContext& NavigationSystem::context(size_t worker) {
    while (contexts_.size() <= worker) contexts_.push_back(std::make_unique<ThreadContext>());
    return *contexts_[worker];
}

nav::NavQuery* NavigationSystem::agentQuery(ThreadContext& ctx, uint32_t agentType) {
    const dtNavMesh* mesh = activeMesh(agentType);
    if (!mesh) return nullptr;
    if (ctx.queries.size() < byAgentType_.size()) ctx.queries.resize(byAgentType_.size());
    auto& q = ctx.queries[agentType];
    if (!q) q = std::make_unique<nav::NavQuery>();
    if (q->mesh() != mesh) q->init(mesh, 256);  // corridor work only needs small searches (topology: 32 nodes)
    return q.get();
}

void NavigationSystem::warp(EntityId agent, const WorldPosition& position) {
    if (transformId_ != kInvalidComponent)
        if (auto* t = static_cast<Transform*>(world_.get(transformId_, agent))) t->position = position;
    warps_.push_back({agent, position});
}

void NavigationSystem::completeLink(EntityId agent) { linkCompletions_.push_back(agent); }

void NavigationSystem::setAreaEnabled(EntityId volume, bool enabled) {
    areaCommands_.push_back({volume, enabled});
    areaState_[volume] = enabled;
}

// ---------------------------------------------------------------- tick

template <class F>
void NavigationSystem::forAgents(size_t grain, F&& fn) {
    WorkerPool::parallelFor(order_.size(), grain, [&](size_t begin, size_t end, unsigned worker) { fn(begin, end, *contexts_[worker]); });
}

void NavigationSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Navigation");
    struct Report {  // the profiler's Navigation module and the performance statistics, on every path out
        const Stats& s;
        ~Report() {
            static const perf::MetricId agents = perf::metric("Navigation: agents", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
            static const perf::MetricId paths = perf::metric("Navigation: paths found", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
            static const perf::MetricId nodes = perf::metric("Navigation: search nodes", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
            static const perf::MetricId queued = perf::metric("Navigation: queued requests", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
            static const perf::MetricId time = perf::metric("Navigation: update", perf::Unit::Milliseconds, perf::Kind::Time, "Navigation");
            perf::add(agents, s.agents);
            perf::add(paths, s.completed);
            perf::add(nodes, s.nodes);
            perf::add(queued, s.queued);
            perf::add(time, s.msTotal);
        }
    } report{stats_};
    const auto t0 = Clock::now();
    ++tick_;
    tickDt_ = dt;
    stats_.completed = stats_.nodes = stats_.fromFields = 0;
    if (agentId_ == kInvalidComponent || transformId_ == kInvalidComponent) return;
    for (Agent& a : agents_) a.arrivedNow = a.failedNow = a.teleport = a.linkReachedNow = false;
    // scratch of every thread that may run a chunk (made here, not inside the parallel phases)
    const unsigned workers = WorkerPool::maxWorkers();
    for (unsigned w = 0; w < workers; ++w) {
        ThreadContext& c = context(w);
        c.moving = 0;
        c.msSteer = c.msAvoid = c.msMove = 0.0f;
    }
    gather(world);
    tilesChanged_ = false;
    typeChanged_.assign(byAgentType_.size(), 0);
    updateLive(world);
    for (Agent& a : agents_)
        if (a.alive) a.stepDt = a.active ? dt * (a.lod == static_cast<uint8_t>(SimulationLod::Far) && cells_ ? static_cast<float>(cells_->settings().farTickInterval) : 1.0f) : 0.0f;
    processCommands(world);
    carve(world);  // obstacles that cut the mesh: tile rebuilds within the budget
    if (!hash_) hash_ = std::make_unique<nav::SpatialHash>();
    hash_->build(neighbors_, 4.0f);  // last tick's agents and obstacles
    const auto t1 = Clock::now();
    forAgents(512, [&](size_t b, size_t e, ThreadContext& c) { correct(b, e, c); });  // cheap unless agents were pushed
    const auto t2 = Clock::now();
    queueRequests();
    runSearches();
    const auto t3 = Clock::now();
    // steering, avoidance and movement in one pass: an agent's avoidance needs only its own steering and last
    // tick's neighbors, its movement only its own velocity (per-phase times: CPU time summed over the threads)
    forAgents(128, [&](size_t b, size_t e, ThreadContext& c) {
        const auto s0 = Clock::now();
        steer(b, e, c, dt);
        const auto s1 = Clock::now();
        avoid(b, e, c);
        const auto s2 = Clock::now();
        move(b, e, c, dt);
        const auto s3 = Clock::now();
        c.msSteer += msBetween(s0, s1);
        c.msAvoid += msBetween(s1, s2);
        c.msMove += msBetween(s2, s3);
    });
    const auto t6 = Clock::now();
    scatter(world);
    buildNeighbors(world);
    const auto t7 = Clock::now();
    stats_.moving = 0;
    stats_.msSteer = stats_.msAvoid = stats_.msMove = 0.0f;
    for (unsigned w = 0; w < workers; ++w) {
        const ThreadContext& c = *contexts_[w];
        stats_.moving += c.moving;
        stats_.msSteer += c.msSteer;
        stats_.msAvoid += c.msAvoid;
        stats_.msMove += c.msMove;
    }
    stats_.msGather = msBetween(t0, t1);
    stats_.msCorrect = msBetween(t1, t2);
    stats_.msRequests = msBetween(t2, t3);
    stats_.msScatter = msBetween(t6, t7);
    stats_.msTotal = msBetween(t0, t7);
    stats_.msAverage = stats_.msAverage > 0.0f ? stats_.msAverage * 0.95f + stats_.msTotal * 0.05f : stats_.msTotal;
    stats_.pathBytes = paths_->bytes();
    stats_.pathsInUse = paths_->blocksInUse();
}

void NavigationSystem::describe(nlohmann::json& out) const {
    nlohmann::json values = nlohmann::json::array();
    values.push_back({"agents", stats_.agents});
    values.push_back({"moving", stats_.moving});
    values.push_back({"waiting for a path", stats_.queued + stats_.searching});
    values.push_back({"ms per tick", std::round(stats_.msAverage * 1000.0f) / 1000.0f});
    if (stats_.obstacles) values.push_back({"carving obstacles", stats_.obstacles});
    if (ground_) {
        values.push_back({"tiles made while playing", stats_.liveTiles});
        values.push_back({"tiles being made", stats_.liveWaiting});
        values.push_back({"ms per tile (background)", std::round(stats_.msPerLiveTile * 100.0f) / 100.0f});
    }
    if (stats_.privateMeshBytes) values.push_back({"own mesh (MB)", std::round(static_cast<double>(stats_.privateMeshBytes) / 10485.76) / 100.0});
    if (!loadError_.empty() && !meshes_) values.push_back({"no navigation mesh", 1});
    out["navigation"] = {{"title", "Navigation"}, {"values", std::move(values)}};
}

// ---------------------------------------------------------------- carving obstacles

void NavigationSystem::carve(World& world) {
    const auto c0 = Clock::now();
    stats_.tilesRebuilt = stats_.obstacles = 0;
    stats_.privateMeshBytes = 0;
    if (obstacleId_ == kInvalidComponent) obstacleId_ = world.registry().idOf(kNavObstacleName);
    if (!carving_) {
        carving_ = std::make_unique<Carving>();
        carving_->meshes.resize(byAgentType_.size());
        carving_->failed.assign(byAgentType_.size(), 0);
    }
    Carving& c = *carving_;
    c.obstacles.clear();
    c.thresholds.clear();
    if (obstacleId_ != kInvalidComponent)
        world.forEachWith(obstacleId_, [&](EntityId e, const void* data) {
            const auto* o = static_cast<const NavObstacle*>(data);
            if (!o->carve) return;
            const auto* t = static_cast<const Transform*>(world.get(transformId_, e));
            if (!t) return;
            nav::CarveObstacle shape;
            shape.shape = o->shape;
            shape.position = t->position;
            const Vec3 s = t->scale;
            shape.halfSize = o->shape == static_cast<uint32_t>(NavShape::Cylinder)
                                 ? Vec3{0.5f * std::abs(o->size.x * std::max(s.x, s.z)), 0.5f * std::abs(o->size.y * s.y), 0.0f}
                                 : Vec3{0.5f * std::abs(o->size.x * s.x), 0.5f * std::abs(o->size.y * s.y), 0.5f * std::abs(o->size.z * s.z)};
            shape.yaw = yawOf(t->rotation);
            c.obstacles[e] = shape;
            c.thresholds[e] = o->moveThreshold;
        });
    for (uint32_t type = 0; type < byAgentType_.size(); ++type) {
        const nav::LoadedAgentMesh* shared = byAgentType_[type];
        auto& mesh = c.meshes[type];
        if (!shared || (!mesh && c.obstacles.empty())) continue;
        if (!mesh) {
            if (c.failed[type]) continue;
            // the first carving obstacle: a private copy of the mesh for this instance (the map's stays shared)
            mesh = std::make_unique<nav::CarvedMesh>();
            std::string error;
            if (!mesh->init(*meshes_, *shared, ground_ ? ground_->layers(type) : meshes_->layersOf(shared->type.name), settings_.agentTypes[type], 1024, &error,
                            ground_ ? 1024 + ground_->stats().tiles : 0)) {
                logWarn("navigation: carving obstacles for {}: {}", shared->type.name, error);
                c.failed[type] = 1;
                mesh.reset();
                continue;
            }
            typeChanged_[type] = 1;  // the same polygons, but searches run on the copy from now on
            logInfo("navigation: carving obstacles: this instance walks {} on its own copy of the mesh from now on ({:.1f} MB)", shared->type.name,
                    static_cast<double>(mesh->bytes()) / (1024.0 * 1024.0));
        }
        mesh->sync(c.obstacles, c.thresholds);
        c.changed.clear();
        stats_.tilesRebuilt += static_cast<uint32_t>(mesh->update(static_cast<int>(settings_.runtime.tileRebuildsPerTick), c.changed));
        if (!c.changed.empty()) {
            typeChanged_[type] = 1;
            tilesChanged_ = true;
        }
        stats_.obstacles += static_cast<uint32_t>(mesh->obstacleCount());
        stats_.privateMeshBytes += mesh->bytes();
    }
    // flow fields lead over polygons that may be gone
    if (tilesChanged_) {
        dropFields();
        // areas switched off stay off: the new tiles have other polygons
        for (auto& [volume, refs] : disabledVolumes_) {
            std::vector<std::pair<uint32_t, uint64_t>> now;
            if (!areaPolys(world, volume, now)) continue;  // (the volume is gone)
            for (const auto& [type, ref] : refs) disabledPolys_[type].erase(ref);
            refs = std::move(now);
        }
        for (const auto& [volume, refs] : disabledVolumes_)  // (after all of them: volumes may share polygons)
            for (const auto& [type, ref] : refs) disabledPolys_[type].insert(ref);
    }
    // searches on a mesh whose tiles changed start again (their nodes may point at polygons that are gone)
    for (auto& s : searches_) {
        if (!s->active || s->agentType >= typeChanged_.size() || !typeChanged_[s->agentType]) continue;
        s->active = false;
        auto it = slotOf_.find(s->entity);
        if (it == slotOf_.end()) continue;
        Agent& a = agents_[it->second];
        a.request = kQueued;
        a.queuedAt = tick_;
        queue_.push_back(it->second);
    }
    stats_.msCarve = msBetween(c0, Clock::now());
}

// ---------------------------------------------------------------- 6. avoidance

namespace {
float avoidanceWeight(uint8_t priority) { return (static_cast<float>(std::min<uint8_t>(priority, 99)) + 1.0f) / 100.0f; }
}  // namespace

void NavigationSystem::avoid(size_t begin, size_t end, ThreadContext& ctx) {
    nav::OrcaParams params;
    params.timeStep = std::max(tickDt_, 0.001f);
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        a.planned = a.desired;
        a.avoided = false;
        if (!a.active || a.status != static_cast<uint32_t>(NavStatus::Moving) || a.cfg.quality == static_cast<uint8_t>(NavQuality::None)) continue;
        const float speed = std::max(a.cfg.speed, 0.0f);
        const float range = std::max(a.radius * 6.0f, speed * params.timeHorizon + a.radius * 2.0f);
        const WorldPosition p = a.corridor.count ? a.corridor.pos : a.pos;
        const int n = hash_->query(neighbors_, p.exactX(), p.exactZ(), p.y, a.height, range, a.entity, ctx.neighbors, 10);
        if (n == 0) continue;
        // full avoidance near players; far away (and for Separation) only keeping apart
        if (a.cfg.quality == static_cast<uint8_t>(NavQuality::Avoidance) && a.lod == static_cast<uint8_t>(SimulationLod::Near)) {
            // ORCA assumes the agent can take the velocity it picks: the acceleration limit goes into the preferred
            // velocity first (otherwise the agent would lag behind its share of avoiding)
            Vec3 dv = a.desired - a.vel;
            const float maxDv = std::max(a.cfg.acceleration, 0.1f) * a.stepDt, l = length2D(dv);
            if (l > maxDv && l > 0.0f) dv = dv * (maxDv / l);
            a.planned = nav::orcaVelocity(p.exactX(), p.exactZ(), a.vel, a.radius, avoidanceWeight(a.cfg.avoidancePriority), a.vel + dv, speed, neighbors_, ctx.neighbors,
                                          n, params);
            a.avoided = true;
        }
        else
            a.planned = nav::separationVelocity(p.exactX(), p.exactZ(), a.radius, a.desired, speed, neighbors_, ctx.neighbors, n);
    }
}

void NavigationSystem::buildNeighbors(World& world) {
    neighbors_.clear();
    for (uint32_t s : order_) {
        const Agent& a = agents_[s];
        if (!a.hasTransform) continue;
        const WorldPosition p = a.corridor.count && a.cfg.motion != static_cast<uint32_t>(NavMotion::CharacterController) ? a.corridor.pos : a.pos;
        // an agent that does not avoid this tick (standing, asleep, without avoidance) does none of the work:
        // to the others it is an obstacle
        const bool avoids = a.active && a.status == static_cast<uint32_t>(NavStatus::Moving) && a.cfg.quality == static_cast<uint8_t>(NavQuality::Avoidance) &&
                            a.lod == static_cast<uint8_t>(SimulationLod::Near);
        neighbors_.push_back({p.exactX(), p.exactZ(), a.vel.x, a.vel.z, p.y, a.radius, avoids ? avoidanceWeight(a.cfg.avoidancePriority) : 0.0f, a.entity});
    }
    // obstacles that are only avoided (carving ones are cut out of the mesh): circles that never give way
    if (obstacleId_ == kInvalidComponent) obstacleId_ = world.registry().idOf(kNavObstacleName);
    if (obstacleId_ == kInvalidComponent) return;
    world.forEachWith(obstacleId_, [&](EntityId e, const void* data) {
        const auto* o = static_cast<const NavObstacle*>(data);
        if (o->carve) return;
        const auto* t = static_cast<const Transform*>(world.get(transformId_, e));
        if (!t) return;
        const float sx = std::abs(o->size.x * t->scale.x), sz = std::abs(o->size.z * t->scale.z);
        const float r = o->shape == static_cast<uint32_t>(NavShape::Cylinder) ? 0.5f * sx : 0.5f * std::sqrt(sx * sx + sz * sz);
        neighbors_.push_back({t->position.exactX(), t->position.exactZ(), 0.0f, 0.0f, t->position.y, r, 0.0f, e});
    });
}

// ---------------------------------------------------------------- sleeping cells

void NavigationSystem::catchUp(Agent& a, float seconds, ThreadContext& ctx) {
    nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
    if (!q || a.corridor.empty()) return;
    const dtQueryFilter& f = filters_[a.filter].detour();
    // where it would be by now: along its corridor, corner by corner (no simulation of the time in between)
    float left = std::max(a.cfg.speed, 0.0f) * seconds;
    for (int step = 0; step < 64 && left > 0.01f; ++step) {
        Corners c;
        nav::corridorFindCorners(*paths_, a.corridor, *q->detour(), c);
        if (c.count == 0 || (c.flags[0] & DT_STRAIGHTPATH_OFFMESH_CONNECTION)) break;
        const WorldPosition corner = fromDt(&c.verts[0]);
        const float d = distance2D(a.corridor.pos, corner);
        const WorldPosition to = d <= left ? corner : a.corridor.pos + (corner - a.corridor.pos) * (left / std::max(d, 1e-4f));
        if (!nav::corridorMovePosition(*paths_, a.corridor, to, *q->detour(), f)) break;
        left -= std::min(d, left);
    }
    a.pos = a.corridor.pos;
    a.teleport = true;
    a.vel = Vec3{};
    if (!a.partial && distance2D(a.corridor.pos, a.corridor.target) <= std::max(a.cfg.stoppingDistance, 0.05f) + 0.01f) {
        a.status = static_cast<uint32_t>(NavStatus::Arrived);
        a.arrivedNow = true;
    }
}


// ---------------------------------------------------------------- 1. gather

void NavigationSystem::addAgent(EntityId e, int64_t index) {
    uint32_t slot;
    if (!freeSlots_.empty()) {
        slot = freeSlots_.back();
        freeSlots_.pop_back();
        agents_[slot] = Agent{};
    } else {
        slot = static_cast<uint32_t>(agents_.size());
        agents_.emplace_back();
    }
    Agent& a = agents_[slot];
    a.entity = e;
    a.alive = true;
    a.iAgent = index;
    a.corridor.handle = paths_->allocate();  // here, not in the parallel phases (the pool is not thread-safe)
    slotOf_[e] = slot;
    ++live_;
    orderDirty_ = true;
}

void NavigationSystem::removeAgent(uint32_t slot) {
    Agent& a = agents_[slot];
    if (a.corridor.handle) paths_->release(a.corridor.handle);
    if (a.plan) paths_->release(a.plan);
    for (auto& s : searches_)
        if (s->active && s->slot == slot) s->active = false;  // its search is dropped
    slotOf_.erase(a.entity);
    a = Agent{};
    freeSlots_.push_back(slot);
    --live_;
    orderDirty_ = true;
}

namespace {
// Where entity e's component c is in its dense pool, from a remembered index (O(1) when it did not move).
int64_t locate(const World& world, ComponentId c, EntityId e, int64_t remembered) {
    if (c == kInvalidComponent) return -1;
    const std::vector<EntityId>& dense = world.entitiesWith(c);
    if (remembered >= 0 && static_cast<size_t>(remembered) < dense.size() && dense[static_cast<size_t>(remembered)] == e) return remembered;
    return world.denseIndex(c, e);
}
template <class T>
T* at(World& world, ComponentId c, int64_t index, uint32_t stride) {
    return index < 0 ? nullptr : reinterpret_cast<T*>(static_cast<uint8_t*>(world.denseData(c)) + static_cast<size_t>(index) * stride);
}
}  // namespace

void NavigationSystem::gather(World& world) {
    // agents that went away (entity destroyed, NavAgent removed): their slot and path are freed
    for (uint32_t slot = 0; slot < agents_.size(); ++slot) {
        Agent& a = agents_[slot];
        if (!a.alive) continue;
        a.iAgent = locate(world, agentId_, a.entity, a.iAgent);
        if (a.iAgent < 0) removeAgent(slot);
    }
    // new ones (only looked for when the pool holds more than we know)
    const std::vector<EntityId>& dense = world.entitiesWith(agentId_);
    if (dense.size() != live_)
        for (size_t i = 0; i < dense.size(); ++i)
            if (!slotOf_.count(dense[i])) addAgent(dense[i], static_cast<int64_t>(i));
    if (orderDirty_) {
        order_.clear();
        for (uint32_t s = 0; s < agents_.size(); ++s)
            if (agents_[s].alive) order_.push_back(s);
        std::sort(order_.begin(), order_.end(), [&](uint32_t x, uint32_t y) { return agents_[x].entity < agents_[y].entity; });
        orderDirty_ = false;
    }
    const auto* agentData = static_cast<const uint8_t*>(world.denseData(agentId_));
    for (uint32_t s : order_) {
        Agent& a = agents_[s];
        std::memcpy(&a.cfg, agentData + static_cast<size_t>(a.iAgent) * agentStride_, sizeof(NavAgent));
        const NavAgentType* type = settings_.agentType(a.cfg.agentType);
        a.radius = type ? type->radius : 0.4f;
        a.height = type ? type->height : 1.8f;
        // the filter of its area mask (a handful of distinct masks per map)
        const uint64_t filterKey = (static_cast<uint64_t>(a.cfg.agentType) << 32) | a.cfg.areaMask;
        auto f = filterOfMask_.find(filterKey);
        if (f == filterOfMask_.end()) {
            f = filterOfMask_.emplace(filterKey, static_cast<uint32_t>(filters_.size())).first;
            filters_.push_back(filter(a.cfg.agentType, a.cfg.areaMask));
        }
        if (a.filter != f->second && !a.corridor.empty()) {  // game code changed its type or its areas: planned again with them
            a.corridor.count = 0;
            dropPlan(*paths_, a);
            if (a.status == static_cast<uint32_t>(NavStatus::OnLink)) a.status = static_cast<uint32_t>(NavStatus::Moving), a.link = kInvalidEntity;
            if (a.hasDestination && (a.status == static_cast<uint32_t>(NavStatus::Moving) || a.status == static_cast<uint32_t>(NavStatus::Pending)))
                a.wantRequest = true;
        }
        a.filter = f->second;
        a.iTransform = locate(world, transformId_, a.entity, a.iTransform);
        a.hasTransform = a.iTransform >= 0;
        if (a.hasTransform) {
            const Transform* t = at<Transform>(world, transformId_, a.iTransform, transformStride_);
            a.pos = t->position;
            // it starts turning from where it faces: game code may have turned it while it stood
            if (length2D(a.vel) <= 0.05f && a.status != static_cast<uint32_t>(NavStatus::OnLink)) a.yaw = yawOf(t->rotation);
        }
        a.iDest = locate(world, destinationId_, a.entity, a.iDest);
        a.iCharacter = characterId_ == kInvalidComponent ? -1 : locate(world, characterId_, a.entity, a.iCharacter);
        a.iState = locate(world, stateId_, a.entity, a.iState);
        if (a.iState < 0 && stateId_ != kInvalidComponent) {
            world.add(stateId_, a.entity);  // appended: nothing else in the pool moves
            a.iState = static_cast<int64_t>(world.entitiesWith(stateId_).size()) - 1;
        }
        // sleeping cells: frozen; far from players: every few ticks (with the time of those ticks)
        a.lod = 0;
        a.active = a.hasTransform;
        if (cells_ && a.hasTransform) {
            const SimulationLod lod = cells_->lod(a.pos);
            a.lod = static_cast<uint8_t>(lod);
            const Tick tick = instance_ ? instance_->currentTick() : static_cast<Tick>(tick_);
            a.active = lod != SimulationLod::Asleep && cells_->shouldTick(a.pos, a.entity, tick);
        }
    }
    stats_.agents = static_cast<uint32_t>(order_.size());
    // links agents wait on (game code finishes them: Navigation.CompleteLink)
    waitingLinks_.clear();
    if (linkId_ == kInvalidComponent) linkId_ = world.registry().idOf(kNavLinkName);  // (once: the registry is this instance's)
    if (const ComponentId linkId = linkId_; linkId != kInvalidComponent)
        world.forEachWith(linkId, [&](EntityId e, const void* d) {
            if (!static_cast<const NavLink*>(d)->autoTraverse) waitingLinks_.insert(e);
        });
    // cells that woke up: their agents are where they would be by now (no simulation of the time asleep)
    // (each agent once, by the cell it slept in: catching up may carry it into another cell that woke too)
    if (cells_ && !cells_->woke().empty()) {
        std::unordered_map<uint64_t, float> woke;
        for (const CellWoke& w : cells_->woke()) woke[SimulationCells::cellKey(w.cellX, w.cellZ)] = w.sleptSeconds;
        for (uint32_t s : order_) {
            Agent& a = agents_[s];
            if (a.status != static_cast<uint32_t>(NavStatus::Moving) || !a.hasTransform) continue;
            auto it = woke.find(SimulationCells::cellKey(cells_->cellOf(a.pos.x), cells_->cellOf(a.pos.z)));
            if (it != woke.end()) catchUp(a, it->second, context(0));
        }
    }
}

void NavigationSystem::processCommands(World& world) {
    for (const WarpCommand& w : warps_) {
        auto it = slotOf_.find(w.entity);
        if (it == slotOf_.end()) continue;
        Agent& a = agents_[it->second];
        a.pos = w.position;
        a.corridor.count = 0;  // found again where it is now
        a.vel = a.desired = a.planned = Vec3{};
        a.hasWritten = false;
        if (a.status == static_cast<uint32_t>(NavStatus::OnLink)) a.status = static_cast<uint32_t>(NavStatus::Moving), a.link = kInvalidEntity;
        if (a.hasDestination && (a.status == static_cast<uint32_t>(NavStatus::Moving) || a.status == static_cast<uint32_t>(NavStatus::Pending)))
            a.wantRequest = true;
    }
    warps_.clear();
    // agents waiting on a link get off at its end
    for (EntityId e : linkCompletions_) {
        auto it = slotOf_.find(e);
        if (it == slotOf_.end()) continue;
        Agent& a = agents_[it->second];
        if (a.status != static_cast<uint32_t>(NavStatus::OnLink)) continue;
        a.pos = a.linkEnd;
        a.teleport = true;
        a.linkWaiting = false;
        a.status = static_cast<uint32_t>(NavStatus::Moving);
        a.link = kInvalidEntity;
    }
    linkCompletions_.clear();
    areasChanged_ = !areaCommands_.empty();
    if (areasChanged_) dropFields(true);  // the ways through a door that closed or opened
    for (const AreaCommand& c : areaCommands_) applyAreaCommand(world, c);
    areaCommands_.clear();
}

void NavigationSystem::applyAreaCommand(World& world, const AreaCommand& c) {
    if (c.enabled) {
        auto it = disabledVolumes_.find(c.volume);
        if (it == disabledVolumes_.end()) return;
        for (const auto& [type, ref] : it->second) disabledPolys_[type].erase(ref);
        disabledVolumes_.erase(it);
        for (const auto& [volume, refs] : disabledVolumes_)  // (polygons another volume keeps off)
            for (const auto& [type, ref] : refs) disabledPolys_[type].insert(ref);
        return;
    }
    if (disabledVolumes_.count(c.volume)) return;
    std::vector<std::pair<uint32_t, uint64_t>> refs;
    if (!areaPolys(world, c.volume, refs)) {
        logWarn("Navigation.SetAreaEnabled: entity {} has no NavModifier (and Transform)", c.volume);
        return;
    }
    for (const auto& [type, ref] : refs) disabledPolys_[type].insert(ref);
    disabledVolumes_[c.volume] = std::move(refs);
}

// The polygons a NavModifier volume made, per agent type. False: the entity has no volume.
bool NavigationSystem::areaPolys(World& world, EntityId volume, std::vector<std::pair<uint32_t, uint64_t>>& refs) {
    if (modifierId_ == kInvalidComponent) modifierId_ = world.registry().idOf(kNavModifierName);
    const auto* mod = static_cast<const NavModifier*>(world.get(modifierId_, volume));
    const auto* t = static_cast<const Transform*>(world.get(transformId_, volume));
    if (!mod || !t) return false;
    // the volume as the bake saw it (gatherBakeInput): a box turned around Y, or an upright cylinder
    const bool cylinder = mod->shape == static_cast<uint32_t>(NavShape::Cylinder);
    const Vec3 s = t->scale;
    const Vec3 half = cylinder ? Vec3{0.5f * std::abs(mod->size.x * std::max(s.x, s.z)), 0.5f * std::abs(mod->size.y * s.y), 0.0f}
                               : Vec3{0.5f * std::abs(mod->size.x * s.x), 0.5f * std::abs(mod->size.y * s.y), 0.5f * std::abs(mod->size.z * s.z)};
    const float yaw = yawOf(t->rotation), cy = std::cos(yaw), sy = std::sin(yaw);
    auto inside = [&](const double* p) {
        const Vec3 d = fromDt(p) - t->position;
        const float dx = d.x, dz = d.z;
        if (std::abs(d.y) > half.y + 0.5f) return false;
        if (cylinder) return dx * dx + dz * dz <= half.x * half.x;
        const float lx = cy * dx - sy * dz, lz = sy * dx + cy * dz;
        return std::abs(lx) <= half.x && std::abs(lz) <= half.z;
    };
    const float reach = cylinder ? half.x : std::sqrt(half.x * half.x + half.z * half.z);
    const DtPos center(t->position);
    const double extents[3] = {reach, half.y + 0.5f, reach};
    for (uint32_t type = 0; type < byAgentType_.size(); ++type) {
        if (!byAgentType_[type] || !(mod->agentTypes >> type & 1u)) continue;
        nav::NavQuery* q = agentQuery(context(0), type);
        nav::AreaFilter all;  // every polygon, whatever its area
        dtPolyRef found[512];
        int n = 0;
        q->detour()->queryPolygons(center, extents, &all.detour(), found, &n, 512);
        const dtNavMesh* mesh = q->detour()->getAttachedNavMesh();
        for (int i = 0; i < n; ++i) {
            const dtMeshTile* tile = nullptr;
            const dtPoly* poly = nullptr;
            if (dtStatusFailed(mesh->getTileAndPolyByRef(found[i], &tile, &poly)) || poly->getType() != DT_POLYTYPE_GROUND) continue;
            // the polygons the volume made: their area is the volume's, and their middle is inside it
            if (mod->mode != static_cast<uint32_t>(NavModifierMode::Cut) && nav::areaOfDetour(poly->getArea()) != mod->area) continue;
            double middle[3] = {0, 0, 0};
            for (int v = 0; v < poly->vertCount; ++v) dtVadd(middle, middle, &tile->verts[poly->verts[v] * 3]);
            dtVscale(middle, middle, 1.0 / std::max<int>(poly->vertCount, 1));
            if (!inside(middle)) continue;
            refs.emplace_back(type, found[i]);
        }
    }
    return true;
}

// ---------------------------------------------------------------- 2. correction

void NavigationSystem::correct(size_t begin, size_t end, ThreadContext& ctx) {
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        if (!a.hasTransform) continue;
        if (a.status == static_cast<uint32_t>(NavStatus::OnLink)) continue;  // the system carries it over the link
        // tiles rebuilt around carving obstacles: a corridor through them is gone (its polygons were replaced)
        if (tilesChanged_ && a.cfg.agentType < typeChanged_.size() && typeChanged_[a.cfg.agentType] && !a.corridor.empty()) {
            nav::NavQuery* tq = agentQuery(ctx, a.cfg.agentType);
            if (tq && !nav::corridorValid(*paths_, a.corridor, a.corridor.count, *tq->detour(), filters_[a.filter].detour())) {
                a.corridor.count = 0;  // placed on the mesh again below
                if (a.hasDestination && (a.status == static_cast<uint32_t>(NavStatus::Moving) || a.status == static_cast<uint32_t>(NavStatus::Pending)))
                    a.wantRequest = true;
            }
        }
        // polygons switched on or off in this instance (SetAreaEnabled): walking agents plan again
        if (areasChanged_ && (a.status == static_cast<uint32_t>(NavStatus::Moving) || a.status == static_cast<uint32_t>(NavStatus::Pending)) && a.hasDestination)
            a.wantRequest = true;
        nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
        if (!q) continue;  // no mesh: fails when it gets a destination
        const dtQueryFilter& f = filters_[a.filter].detour();
        const double ext[3] = {std::max(a.radius * 2.0f, 1.0f), std::max(a.height * 0.75f, 2.0f), std::max(a.radius * 2.0f, 1.0f)};
        auto placeOnMesh = [&] {
            const DtPos p(a.pos);
            dtPolyRef ref = 0;
            double nearest[3];
            if (dtStatusSucceed(q->detour()->findNearestPoly(p, ext, &f, &ref, nearest)) && ref)
                nav::corridorReset(*paths_, a.corridor, ref, fromDt(nearest));
            else
                nav::corridorReset(*paths_, a.corridor, 0, a.pos);
        };
        if (a.corridor.empty()) {
            placeOnMesh();
            continue;
        }
        // moved by physics (CharacterController) or by game code (Transform of a Direct agent changed)
        const bool character = a.cfg.motion == static_cast<uint32_t>(NavMotion::CharacterController);
        const bool moved = character || !a.hasWritten || length2D(a.pos - a.written) > 1e-3f;
        if (!moved) continue;
        const WorldPosition wanted = a.pos;
        if (!nav::corridorMovePosition(*paths_, a.corridor, wanted, *q->detour(), f) ||
            distance2D(a.corridor.pos, wanted) > std::max(a.radius * 2.0f, 1.0f)) {
            // pushed off its corridor: where is it now, and a new path from there
            placeOnMesh();
            if (a.status == static_cast<uint32_t>(NavStatus::Moving)) a.wantRequest = true;
        }
    }
}

// ---------------------------------------------------------------- 3. requests

void NavigationSystem::fail(Agent& a, uint32_t reason) {
    a.status = static_cast<uint32_t>(NavStatus::Failed);
    a.failReason = reason;
    a.failedNow = true;
    a.wantRequest = false;
    a.vel = a.desired = a.planned = Vec3{};
    if (a.request == kQueued) a.request = kNoRequest;  // dropped from the queue below
}

void NavigationSystem::queueRequests() {
    for (uint32_t s : order_) {
        Agent& a = agents_[s];
        if (a.iDest >= 0) {
            const NavDestination& d = *at<NavDestination>(world_, destinationId_, a.iDest, destinationStride_);
            // on a link: it gets off at the end first, then goes to the new destination (its corridor is on the other side
            // already). Stop lets one that waits for CompleteLink go: it stays where it is
            const bool onLink = a.status == static_cast<uint32_t>(NavStatus::OnLink);
            const bool leaves = onLink && a.linkWaiting && d.mode == static_cast<uint32_t>(NavDestinationMode::Stop);
            if ((!onLink || leaves) && (!a.versionSeen || d.version != a.seenVersion)) {
                if (leaves) {
                    a.corridor.count = 0;  // found again where it stands
                    a.corridor.pos = a.pos;
                    a.linkWaiting = false;
                    a.link = kInvalidEntity;
                }
                a.versionSeen = true;
                const bool fresh = d.version != a.seenVersion || d.version != 0;
                a.seenVersion = d.version;
                if (fresh && d.mode == static_cast<uint32_t>(NavDestinationMode::Stop)) {
                    a.status = static_cast<uint32_t>(NavStatus::Idle);
                    a.failReason = 0;
                    a.hasDestination = false;
                    a.wantRequest = false;
                    a.partial = a.unreachable = false;
                    dropPlan(*paths_, a);
                    if (a.corridor.count > 1) a.corridor.count = 1;
                    a.corridor.target = a.corridor.pos;
                    a.desired = a.planned = Vec3{};
                    if (a.request == kQueued) a.request = kNoRequest;
                } else if (fresh) {
                    a.target = d.target;
                    a.waited = 0;
                    a.growing = false;
                    a.stalls = 0;
                    a.planDistance = 0.0f;
                    dropPlan(*paths_, a);
                    a.hasDestination = true;
                    a.wantRequest = true;
                    a.status = static_cast<uint32_t>(NavStatus::Pending);
                    a.failReason = 0;
                }
            }
        }
        // an unfinished corridor (search limit): planned further before its end
        if (a.status == static_cast<uint32_t>(NavStatus::Moving) && a.partial && a.corridor.count <= kContinueAtPolys && a.request == kNoRequest) {
            if (a.growing) ++a.waited;
            a.wantRequest = !a.growing || a.waited % 5 == 0 || a.waited >= kWaitForGround;
        }
        if (!a.wantRequest) continue;
        if (!agentMesh(a.cfg.agentType)) {
            fail(a, static_cast<uint32_t>(NavFailReason::NoNavMesh));
            continue;
        }
        a.wantRequest = false;
        if (a.request == kSearching)
            for (auto& search : searches_)
                if (search->active && search->slot == s) search->active = false;  // started again with the new goal
        if (a.request != kQueued) queue_.push_back(s);
        a.request = kQueued;
        a.queuedAt = tick_;
    }
    // the queue: nearer players first (level of detail), then the oldest
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [&](uint32_t s) { return !agents_[s].alive || agents_[s].request != kQueued; }),
                 queue_.end());
    std::sort(queue_.begin(), queue_.end(), [&](uint32_t x, uint32_t y) {
        const Agent &a = agents_[x], &b = agents_[y];
        if (a.lod != b.lod) return a.lod < b.lod;
        if (a.queuedAt != b.queuedAt) return a.queuedAt < b.queuedAt;
        return a.entity < b.entity;
    });
}

// ---------------------------------------------------------------- 4. path finding

void NavigationSystem::runSearches() {
    const uint32_t slots = std::max<uint32_t>(1, settings_.runtime.querySlots);
    while (searches_.size() < slots) searches_.push_back(std::make_unique<Search>());
    // free query slots take the first requests of the queue; a slot that finishes takes the next one while
    // the tick's budget of A* nodes lasts (the budget, not the number of requests, decides the cost)
    size_t taken = 0;
    uint32_t budget = settings_.runtime.nodesPerTick;  // A* nodes of this tick (graph nodes of long plans count too)
    serveSharedTargets(budget);  // many agents to one place: one flow field instead of a search each
    auto assign = [&] {
        for (auto& sp : searches_) {
            Search& s = *sp;
            while (!s.active && taken < queue_.size()) {
                const uint32_t slot = queue_[taken++];
                Agent& a = agents_[slot];
                if (!a.alive || a.request != kQueued) continue;
                const dtNavMesh* mesh = activeMesh(a.cfg.agentType);
                if (s.queries.size() < byAgentType_.size()) s.queries.resize(byAgentType_.size());
                auto& q = s.queries[a.cfg.agentType];
                if (!q) q = std::make_unique<nav::NavQuery>();
                if (q->mesh() != mesh) q->init(mesh, settings_.runtime.maxSearchNodes);
                s.query = q->detour();
                s.filter = filters_[a.filter];
                const dtQueryFilter& f = s.filter.detour();
                const double ext[3] = {std::max(a.radius * 2.0f, 2.0f), std::max(a.height, 4.0f), std::max(a.radius * 2.0f, 2.0f)};
                dtPolyRef startRef = a.corridor.count ? paths_->polys(a.corridor.handle)[0] : 0;
                double start[3] = {a.corridor.pos.exactX(), a.corridor.pos.exactY(), a.corridor.pos.exactZ()};
                if (!startRef || !s.query->isValidPolyRef(startRef, &f)) {
                    const DtPos p(a.pos);
                    s.query->findNearestPoly(p, ext, &f, &startRef, start);
                }
                const auto waits = [&](const WorldPosition& at) {  // for ground that gets its mesh in a moment
                    if (!ground_ || a.waited >= kWaitForGround || !ground_->pending(at)) return false;
                    ++a.waited;
                    a.request = kNoRequest;
                    a.wantRequest = true;
                    return true;
                };
                if (!startRef && waits(a.pos)) continue;
                if (!startRef) {
                    fail(a, static_cast<uint32_t>(NavFailReason::StartOffMesh));
                    a.request = kNoRequest;
                    continue;
                }
                const DtPos t(a.target);
                double goal[3];
                dtPolyRef goalRef = 0;
                s.query->findNearestPoly(t, ext, &f, &goalRef, goal);
                if (!goalRef && waits(a.target)) continue;
                if (!goalRef) {
                    fail(a, static_cast<uint32_t>(NavFailReason::TargetOffMesh));
                    a.request = kNoRequest;
                    continue;
                }
                s.active = true;
                s.slot = slot;
                s.entity = a.entity;
                s.agentType = a.cfg.agentType;
                s.used = 0;
                s.startRef = startRef;
                s.finalRef = goalRef;
                dtVcopy(s.startPos, start);
                dtVcopy(s.finalPos, goal);
                a.request = kSearching;
                // a long way without a plan: planned over the hierarchical graph first (in this slot, within the budget)
                s.planning = false;
                const nav::NavHierarchy* graph = a.cfg.agentType < graphs_.size() ? graphs_[a.cfg.agentType].get() : nullptr;
                const float tileSize = meshes_ ? meshes_->tileSize : 32.0f;
                if (graph && !a.plan && a.stalls < 3 && settings_.runtime.longPathDistance > 0.0f &&
                    distance2D(fromDt(start), fromDt(goal)) > std::max(settings_.runtime.longPathDistance, (kLookaheadTiles + 1.0f) * tileSize)) {
                    if (!s.planner) s.planner = std::make_unique<nav::HierarchyPlanner>();
                    if (s.planner->begin(*graph, *s.query->getAttachedNavMesh(), fromDt(start), startRef, fromDt(goal), goalRef)) {
                        s.planning = true;
                        continue;
                    }
                    a.stalls = 3;  // the graph cannot help (no portals in the start's or the goal's part): searched without it
                }
                beginExact(s, a);
            }
        }
    };
    for (int round = 0; round < 64; ++round) {
        assign();
        uint32_t running = 0;
        for (auto& s : searches_) running += s->active ? 1 : 0;
        if (!running || budget < 16) break;
        // the rest of the budget, split evenly between the running searches; they run side by side (each
        // slot has its own query), then the finished ones are handed out in slot order
        const uint32_t each = std::max<uint32_t>(16, budget / running);
        running_.clear();
        for (auto& sp : searches_)
            if (sp->active) running_.push_back(sp.get());
        // side by side only when a slot gets enough work to pay for waking threads
        WorkerPool::parallelFor(running_.size(), each >= 256 ? 1 : running_.size(), [&](size_t b, size_t e, unsigned) {
            for (size_t k = b; k < e; ++k) {
                Search& s = *running_[k];
                if (s.planning) {
                    uint32_t used = 0;
                    s.planResult = s.planner->update(each, used);
                    s.done = static_cast<int>(used);
                    continue;
                }
                int done = 0;
                s.status = s.query->updateSlicedFindPath(static_cast<int>(each), &done);
                s.done = done;
            }
        });
        for (Search* s : running_) {
            s->used += static_cast<uint32_t>(s->done);
            stats_.nodes += static_cast<uint32_t>(s->done);
            budget -= std::min<uint32_t>(budget, static_cast<uint32_t>(std::max(s->done, 1)));
            if (s->planning) {
                if (s->planResult != nav::HierarchyPlanner::Result::Running) finishPlan(*s);
            } else if (!dtStatusInProgress(s->status)) {
                finishSearch(*s);
            }
        }
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(taken));
    uint32_t searching = 0;
    for (auto& s : searches_) searching += s->active ? 1 : 0;
    stats_.searching = searching;
    stats_.queued = static_cast<uint32_t>(queue_.size());
}

// ---------------------------------------------------------------- flow fields

struct NavigationSystem::Fields {
    struct Field {
        uint32_t agentType = 0, filter = 0;
        const dtNavMesh* mesh = nullptr;
        dtPolyRef goal = 0;
        WorldPosition goalPos;
        uint64_t built = 0;  // tick
        std::unordered_map<dtPolyRef, dtPolyRef> next;  // polygon -> the next one towards the goal
    };
    std::unordered_map<uint64_t, Field> byKey;
    std::unordered_map<uint64_t, uint32_t> counts;  // (scratch) queued requests per key
    std::vector<uint32_t> keep;                      // (scratch)
};

namespace {
uint64_t sharedKey(uint32_t agentType, uint32_t filter, const WorldPosition& target) {
    // the same destination: the same agent type and areas, within half a meter
    uint64_t h = 1469598103934665603ull;
    const int64_t parts[5] = {agentType, filter, std::llround(target.exactX() * 2.0), std::llround(target.exactY()), std::llround(target.exactZ() * 2.0)};
    for (int64_t p : parts) h = (h ^ static_cast<uint64_t>(p)) * 1099511628211ull;
    return h;
}

WorldPosition polyCenter(const dtMeshTile* tile, const dtPoly* poly) {
    double c[3] = {0, 0, 0};
    for (int v = 0; v < poly->vertCount; ++v) dtVadd(c, c, &tile->verts[poly->verts[v] * 3]);
    dtVscale(c, c, 1.0 / std::max<int>(poly->vertCount, 1));
    return fromDt(c);
}
}  // namespace

void NavigationSystem::dropFields(bool all) {
    if (fields_)
        std::erase_if(fields_->byKey, [&](const auto& f) { return all || (f.second.agentType < typeChanged_.size() && typeChanged_[f.second.agentType]); });
}

void NavigationSystem::serveSharedTargets(uint32_t& budget) {
    const uint32_t threshold = settings_.runtime.sharedTargetAgents;
    if (threshold == 0 || queue_.size() < threshold) return;
    if (!fields_) fields_ = std::make_unique<Fields>();
    Fields& fs = *fields_;
    fs.counts.clear();
    for (uint32_t s : queue_) {
        const Agent& a = agents_[s];
        if (a.alive && a.request == kQueued) ++fs.counts[sharedKey(a.cfg.agentType, a.filter, a.target)];
    }
    // fields nobody asked for in a while (10 s), or made on a mesh that changed since, are dropped
    for (auto it = fs.byKey.begin(); it != fs.byKey.end();)
        it = tick_ - it->second.built > 200 || it->second.mesh != activeMesh(it->second.agentType) ? fs.byKey.erase(it) : std::next(it);
    ThreadContext& ctx = context(0);
    const float radius = std::max(settings_.runtime.flowFieldRadius, 1.0f);
    fs.keep.clear();
    for (uint32_t s : queue_) {
        Agent& a = agents_[s];
        if (!a.alive || a.request != kQueued) continue;
        const uint64_t key = sharedKey(a.cfg.agentType, a.filter, a.target);
        nav::NavQuery* q = fs.counts[key] >= threshold ? agentQuery(ctx, a.cfg.agentType) : nullptr;
        if (!q) {
            fs.keep.push_back(s);
            continue;
        }
        const dtQueryFilter& f = filters_[a.filter].detour();
        const dtNavMesh* mesh = activeMesh(a.cfg.agentType);
        Fields::Field& field = fs.byKey[key];
        if (field.mesh != mesh || !field.goal) {
            // Dijkstra from the destination over the polygons around it: the tree of the shortest ways there
            field = Fields::Field{};
            field.agentType = a.cfg.agentType;
            field.filter = a.filter;
            field.mesh = mesh;
            field.built = tick_;
            const DtPos t(a.target);
            const double ext[3] = {2.0, 4.0, 2.0};
            double g[3] = {t.v[0], t.v[1], t.v[2]};
            q->detour()->findNearestPoly(t, ext, &f, &field.goal, g);
            field.goalPos = fromDt(g);
            if (field.goal) {
                // links are walked backwards here: one-way NavLinks (a drop) by the polygon they end on
                std::unordered_multimap<dtPolyRef, dtPolyRef> drops;
                for (int i = 0; i < mesh->getMaxTiles(); ++i) {
                    const dtMeshTile* tile = mesh->getTile(i);
                    if (!tile || !tile->header) continue;
                    for (int k = 0; k < tile->header->offMeshConCount; ++k) {
                        const dtOffMeshConnection& con = tile->offMeshCons[k];
                        if (con.flags & DT_OFFMESH_CON_BIDIR) continue;
                        const dtPoly& poly = tile->polys[con.poly];
                        for (unsigned int l = poly.firstLink; l != DT_NULL_LINK; l = tile->links[l].next)
                            if (tile->links[l].edge == 1) drops.emplace(tile->links[l].ref, mesh->getPolyRefBase(tile) | static_cast<dtPolyRef>(con.poly));
                    }
                }
                std::unordered_map<dtPolyRef, float> cost;
                using Item = std::pair<float, dtPolyRef>;
                std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
                cost[field.goal] = 0.0f;
                field.next[field.goal] = 0;
                open.push({0.0f, field.goal});
                uint32_t expanded = 0;
                while (!open.empty()) {
                    const float c = open.top().first;
                    const dtPolyRef ref = open.top().second;
                    open.pop();
                    if (c > cost[ref]) continue;
                    ++expanded;
                    const dtMeshTile* tile = nullptr;
                    const dtPoly* poly = nullptr;
                    mesh->getTileAndPolyByRefUnsafe(ref, &tile, &poly);
                    const WorldPosition center = polyCenter(tile, poly);
                    const auto reach = [&](dtPolyRef other) {
                        const dtMeshTile* ot = nullptr;
                        const dtPoly* op = nullptr;
                        mesh->getTileAndPolyByRefUnsafe(other, &ot, &op);
                        if (!f.passFilter(other, ot, op)) return;
                        const WorldPosition oc = polyCenter(ot, op);
                        if (distance2D(oc, field.goalPos) > radius) return;
                        const Vec3 d = oc - center;
                        const float step = std::sqrt(dot(d, d)) * settings_.areaCost(nav::areaOfDetour(op->getArea()));
                        auto found = cost.find(other);
                        if (found != cost.end() && found->second <= c + step) return;
                        cost[other] = c + step;
                        field.next[other] = ref;  // from `other`, the way goes on to `ref`
                        open.push({c + step, other});
                    };
                    bool oneWay = false;
                    if (poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
                        if (const dtOffMeshConnection* con = mesh->getOffMeshConnectionByRef(ref)) oneWay = (con->flags & DT_OFFMESH_CON_BIDIR) == 0;
                    for (unsigned int k = poly->firstLink; k != DT_NULL_LINK; k = tile->links[k].next)
                        if (tile->links[k].ref && !(oneWay && tile->links[k].edge == 1)) reach(tile->links[k].ref);  // (not up a drop)
                    const auto [first, last] = drops.equal_range(ref);
                    for (auto d = first; d != last; ++d) reach(d->second);
                }
                budget -= std::min(budget, expanded);
                stats_.nodes += expanded;
            }
        }
        // this agent's corridor: its polygon, then the next ones of the field up to the destination
        const dtPolyRef start = a.corridor.count ? paths_->polys(a.corridor.handle)[0] : 0;
        if (!field.goal || !field.next.count(start)) {
            fs.keep.push_back(s);  // outside the field: a search of its own
            continue;
        }
        dtPolyRef path[nav::kMaxPathPolys];
        int n = 0;
        for (dtPolyRef ref = start; ref && n < nav::kMaxPathPolys; ref = field.next[ref]) {
            path[n++] = ref;
            if (ref == field.goal) break;
        }
        const WorldPosition now = a.corridor.pos;
        nav::corridorSet(*paths_, a.corridor, field.goalPos, path, n);
        a.corridor.pos = now;
        a.growing = false;
        a.partial = path[n - 1] != field.goal;  // a very long way through the field: planned further on the way
        a.unreachable = false;
        a.status = static_cast<uint32_t>(NavStatus::Moving);
        a.failReason = 0;
        a.request = kNoRequest;
        ++stats_.completed;
        ++stats_.fromFields;
    }
    queue_.swap(fs.keep);
}

void NavigationSystem::beginExact(Search& s, Agent& a) {
    const dtQueryFilter& f = s.filter.detour();
    dtPolyRef goalRef = s.finalRef;
    double goal[3];
    dtVcopy(goal, s.finalPos);
    s.segment = false;
    const nav::NavHierarchy* graph = a.cfg.agentType < graphs_.size() ? graphs_[a.cfg.agentType].get() : nullptr;
    const float tileSize = meshes_ ? meshes_->tileSize : 32.0f, lookahead = kLookaheadTiles * tileSize;
    if (graph && a.plan && a.stalls < 3 && distance2D(fromDt(s.startPos), fromDt(s.finalPos)) > lookahead + tileSize) {
        // the exact search goes to the first portal of the plan a few tiles along it
        const dtPolyRef* nodes = paths_->polys(a.plan);
        float along = 0.0f;
        WorldPosition previous = fromDt(s.startPos);
        uint32_t k = a.planNext;
        for (; k < a.planCount; ++k) {
            const WorldPosition& p = graph->nodes[static_cast<size_t>(nodes[k])].position;
            along += distance2D(previous, p);
            previous = p;
            if (along >= lookahead) break;
        }
        if (k < a.planCount) {
            const DtPos wp(graph->nodes[static_cast<size_t>(nodes[k])].position);
            const double ext[3] = {std::max(a.radius * 2.0f, 2.0f), std::max(a.height, 4.0f), std::max(a.radius * 2.0f, 2.0f)};
            dtPolyRef wpRef = 0;
            double wpPos[3];
            s.query->findNearestPoly(wp, ext, &f, &wpRef, wpPos);
            if (wpRef) {
                goalRef = wpRef;
                dtVcopy(goal, wpPos);
                s.segment = true;
            }
            a.planNext = static_cast<uint16_t>(k + 1);
        } else if (!a.planComplete) {
            // the plan was longer than its block: planned again from here
            dropPlan(*paths_, a);
            if (!s.planner) s.planner = std::make_unique<nav::HierarchyPlanner>();
            if (s.planner->begin(*graph, *s.query->getAttachedNavMesh(), fromDt(s.startPos), s.startRef, fromDt(s.finalPos), s.finalRef)) {
                s.planning = true;
                return;
            }
            a.stalls = 3;
        }
    }
    s.query->initSlicedFindPath(s.startRef, goalRef, s.startPos, goal, &f);
    s.goalRef = goalRef;
    s.start = fromDt(s.startPos);
    s.goal = fromDt(goal);
}

void NavigationSystem::finishPlan(Search& s) {
    s.planning = false;
    auto it = slotOf_.find(s.entity);
    if (it == slotOf_.end() || it->second != s.slot || agents_[s.slot].request != kSearching) {
        s.active = false;  // the agent went away or asked for something else
        return;
    }
    Agent& a = agents_[s.slot];
    dropPlan(*paths_, a);
    const std::vector<uint32_t>& nodes = s.planner->nodes();
    if (s.planResult == nav::HierarchyPlanner::Result::Found && !nodes.empty()) {
        a.plan = paths_->allocate();
        const size_t n = std::min<size_t>(nodes.size(), nav::kMaxPathPolys);
        dtPolyRef* out = paths_->polys(a.plan);
        for (size_t i = 0; i < n; ++i) out[i] = nodes[i];
        a.planCount = static_cast<uint16_t>(n);
        a.planNext = 0;
        a.planComplete = n == nodes.size();
    } else {
        a.stalls = 3;  // no way over the graph: the exact search alone finds out whether there is one
    }
    beginExact(s, a);
}

void NavigationSystem::finishSearch(Search& s) {
    s.active = false;
    auto it = slotOf_.find(s.entity);
    if (it == slotOf_.end() || it->second != s.slot) return;  // the agent went away
    Agent& a = agents_[s.slot];
    a.request = kNoRequest;
    if (a.status != static_cast<uint32_t>(NavStatus::Pending) && a.status != static_cast<uint32_t>(NavStatus::Moving)) return;
    dtPolyRef path[nav::kMaxPathPolys];
    int n = 0;
    const dtStatus status = dtStatusFailed(s.status) ? s.status : s.query->finalizeSlicedFindPath(path, &n, nav::kMaxPathPolys);
    if (dtStatusFailed(status) || n == 0) {
        fail(a, static_cast<uint32_t>(NavFailReason::NoPath));
        return;
    }
    const bool reached = path[n - 1] == s.goalRef;
    // ran out of nodes or of corridor: an unfinished path, planned further on the way; otherwise the goal
    // cannot be reached and the agent walks as close as it can
    const bool limited = dtStatusDetail(s.status, DT_OUT_OF_NODES) || dtStatusDetail(status, DT_BUFFER_TOO_SMALL) || n >= nav::kMaxPathPolys;
    WorldPosition end = s.goal;
    if (!reached) {
        double closest[3];
        if (dtStatusSucceed(s.query->closestPointOnPoly(path[n - 1], DtPos(s.goal), closest, nullptr))) end = fromDt(closest);
    }
    if (s.segment) {
        // to a waypoint of a long way: planned further on the way; a plan that brings the goal no closer counts
        // (after three, the agent searches without the graph: its areas may differ from the graph's)
        const float left = distance2D(s.start, a.target);
        a.stalls = a.planDistance > 0.0f && left > a.planDistance - 1.0f ? static_cast<uint8_t>(a.stalls + 1) : uint8_t{0};
        a.planDistance = left;
        if (!reached && !limited) {
            // the waypoint cannot be reached (carved, an area switched off): planned again from where the corridor ends
            dropPlan(*paths_, a);
            a.stalls = static_cast<uint8_t>(a.stalls + 1);
        }
        a.partial = true;
        a.unreachable = false;
    } else {
        a.partial = !reached && limited;
        a.unreachable = !reached && !limited;
        // tiles of the mesh are still being made: the rest of the way may be in one of them
        a.growing = a.unreachable && ground_ && ground_->stats().waiting > 0 && a.waited < kWaitForGround;
        if (a.growing) a.partial = true, a.unreachable = false;
    }
    // the search started where the agent was; it may have walked on since
    Corridor& c = a.corridor;
    const WorldPosition now = c.count ? c.pos : a.pos;
    nav::corridorSet(*paths_, c, end, path, n);
    c.pos = s.start;
    if (distance2D(now, s.start) > 1e-3f) {
        ThreadContext& ctx = context(0);
        if (nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType)) nav::corridorMovePosition(*paths_, c, now, *q->detour(), filters_[a.filter].detour());
    }
    a.status = static_cast<uint32_t>(NavStatus::Moving);
    a.failReason = a.unreachable ? static_cast<uint32_t>(NavFailReason::Partial) : 0u;
    ++stats_.completed;
}

// ---------------------------------------------------------------- 5. steering

void NavigationSystem::steer(size_t begin, size_t end, ThreadContext& ctx, float) {
    uint32_t moving = 0;
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        a.desired = Vec3{};
        if (a.status != static_cast<uint32_t>(NavStatus::Moving) || !a.hasTransform || a.corridor.empty()) continue;
        ++moving;
        if (!a.active) continue;  // asleep or not its tick: keeps its velocity
        nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
        if (!q) continue;
        const dtQueryFilter& f = filters_[a.filter].detour();
        Corners corners;
        nav::corridorFindCorners(*paths_, a.corridor, *q->detour(), corners);
        // shortcuts: a straight line further along when nothing is in the way, a better start of the corridor
        const uint64_t phase = tick_ + a.entity;
        if (corners.count > 0 && !(corners.flags[0] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) && phase % kVisibilityEvery == 0) {
            const int target = std::min(1, corners.count - 1);
            nav::corridorOptimizeVisibility(*paths_, a.corridor, fromDt(&corners.verts[3 * target]), a.radius * kOptimizeRangeRadii, *q->detour(), f);
            nav::corridorFindCorners(*paths_, a.corridor, *q->detour(), corners);
        }
        if (phase % kTopologyEvery == 0) nav::corridorOptimizeTopology(*paths_, a.corridor, *q->detour(), f);
        const WorldPosition pos = a.corridor.pos;
        // the start of a NavLink (an off-mesh connection, always the last corner) close enough: gets on it
        if (corners.count > 0 && (corners.flags[corners.count - 1] & DT_STRAIGHTPATH_OFFMESH_CONNECTION)) {
            const WorldPosition start = fromDt(&corners.verts[3 * (corners.count - 1)]);
            const float trigger = std::max(a.radius * 1.5f, 0.3f);
            if (distance2D(pos, start) < trigger) {
                const dtPolyRef linkPoly = corners.polys[corners.count - 1];
                dtPolyRef refs[2];
                WorldPosition s, e;
                if (nav::corridorMoveOverLink(*paths_, a.corridor, linkPoly, refs, s, e, *q->detour())) {
                    const dtOffMeshConnection* con = q->detour()->getAttachedNavMesh()->getOffMeshConnectionByRef(linkPoly);
                    a.link = con ? static_cast<EntityId>(con->userId) : kInvalidEntity;
                    a.linkStart = pos;
                    a.linkEnd = e;
                    a.linkProgress = 0.0f;
                    a.linkWaiting = !a.cfg.autoTraverseLinks || waitingLinks_.count(a.link) != 0;
                    a.linkReachedNow = true;
                    a.status = static_cast<uint32_t>(NavStatus::OnLink);
                    a.vel = a.planned = Vec3{};
                    continue;
                }
            }
        }
        if (corners.count == 0) {  // nothing left to walk
            if (a.partial) continue;  // waits for the rest of its path
            a.status = static_cast<uint32_t>(NavStatus::Arrived);
            a.arrivedNow = true;
            a.remaining = 0.0f;
            continue;
        }
        const bool lastIsEnd = (corners.flags[corners.count - 1] & DT_STRAIGHTPATH_END) != 0;
        // the distance left: along the known corners, then straight to the target
        float remaining = 0.0f;
        WorldPosition from = pos;
        for (int k = 0; k < corners.count; ++k) {
            const WorldPosition c = fromDt(&corners.verts[3 * k]);
            remaining += distance2D(from, c);
            from = c;
        }
        if (!lastIsEnd) remaining += distance2D(from, a.corridor.target);
        a.remaining = remaining;
        const float stop = std::max(a.cfg.stoppingDistance, 0.05f);
        if (lastIsEnd && corners.count == 1 && remaining <= stop) {
            if (a.partial) continue;
            a.status = static_cast<uint32_t>(NavStatus::Arrived);
            a.arrivedNow = true;
            continue;
        }
        const WorldPosition next = fromDt(&corners.verts[0]);
        Vec3 dir = next - pos;
        dir.y = 0.0f;
        const float len = length2D(dir);
        if (len < 1e-4f) continue;
        dir = dir * (1.0f / len);
        // slows down to stop at the end (from the speed it can brake in), not at corners
        float speed = std::max(a.cfg.speed, 0.0f);
        if (lastIsEnd && !a.partial) {
            const float accel = std::max(a.cfg.acceleration, 0.1f);
            speed = std::min(speed, std::sqrt(2.0f * accel * std::max(remaining - stop * 0.5f, 0.0f)) + 0.05f);
        }
        a.desired = dir * speed;
    }
    ctx.moving += moving;
}

// ---------------------------------------------------------------- 7. movement

void NavigationSystem::move(size_t begin, size_t end, ThreadContext& ctx, float) {
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        if (!a.hasTransform || a.corridor.empty() || !a.active) continue;
        if (a.status == static_cast<uint32_t>(NavStatus::OnLink)) {  // crossing a link in a straight line (unless waiting)
            if (a.linkWaiting) continue;
            const Vec3 d = a.linkEnd - a.linkStart;
            const float len = std::max(std::sqrt(dot(d, d)), 0.01f);
            a.linkProgress = std::min(1.0f, a.linkProgress + std::max(a.cfg.speed, 0.1f) * a.stepDt / len);
            a.pos = a.linkStart + d * a.linkProgress;
            a.teleport = true;
            if (length2D(d) > 0.01f) a.yaw = std::atan2(-d.x, -d.z);
            if (a.linkProgress >= 1.0f) {
                a.pos = a.linkEnd;
                a.status = static_cast<uint32_t>(NavStatus::Moving);
                a.link = kInvalidEntity;
            }
            continue;
        }
        const float dt = a.stepDt;
        // velocity towards the planned one, as fast as the agent accelerates (ORCA's velocity as it is)
        if (a.status != static_cast<uint32_t>(NavStatus::Moving)) a.planned = Vec3{}, a.avoided = false;
        Vec3 dv = a.planned - a.vel;
        dv.y = 0.0f;
        const float maxDv = std::max(a.cfg.acceleration, 0.1f) * dt;
        const float dvLen = length2D(dv);
        if (!a.avoided && dvLen > maxDv && dvLen > 0.0f) dv = dv * (maxDv / dvLen);
        a.vel = a.vel + dv;
        a.vel.y = 0.0f;
        if (a.status != static_cast<uint32_t>(NavStatus::Moving) && length2D(a.vel) < 0.05f) a.vel = Vec3{};
        // turning towards where it walks
        const float speed = length2D(a.vel);
        if (speed > 0.05f) {
            const float want = std::atan2(-a.vel.x, -a.vel.z);
            float d = want - a.yaw;
            while (d > 3.14159265f) d -= 6.2831853f;
            while (d < -3.14159265f) d += 6.2831853f;
            const float step = std::max(a.cfg.angularSpeed, 0.0f) * 3.14159265f / 180.0f * dt;
            a.yaw += std::clamp(d, -step, step);
        }
        if (a.cfg.motion == static_cast<uint32_t>(NavMotion::CharacterController)) continue;  // physics moves it (next tick)
        if (speed < 1e-4f) continue;
        nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
        if (!q) continue;
        const WorldPosition next = a.corridor.pos + a.vel * dt;
        if (!nav::corridorMovePosition(*paths_, a.corridor, next, *q->detour(), filters_[a.filter].detour())) continue;
        a.pos = a.corridor.pos;
    }
}

// ---------------------------------------------------------------- 8. scatter

void NavigationSystem::scatter(World& world) {
    EventBus& events = world.events();
    for (uint32_t s : order_) {
        Agent& a = agents_[s];
        if (!a.hasTransform) continue;
        const bool character = a.cfg.motion == static_cast<uint32_t>(NavMotion::CharacterController);
        if (!character) {
            Transform* t = at<Transform>(world, transformId_, a.iTransform, transformStride_);
            if (a.corridor.count) {
                t->position = a.pos;
                a.written = a.pos;
                a.hasWritten = true;
            }
            if (length2D(a.vel) > 0.05f || (a.status == static_cast<uint32_t>(NavStatus::OnLink) && !a.linkWaiting)) t->rotation = quatFromYawPitchRoll(a.yaw);
        } else if (a.iCharacter >= 0) {
            CharacterController* cc = at<CharacterController>(world, characterId_, a.iCharacter, characterStride_);
            if (a.teleport) at<Transform>(world, transformId_, a.iTransform, transformStride_)->position = a.pos;  // physics sees a teleport
            const float ms = std::max(cc->moveSpeed, 0.01f);
            Vec3 m{a.vel.x / ms, 0.0f, a.vel.z / ms};
            const float l = length2D(m);
            if (l > 1.0f) m = m * (1.0f / l);
            cc->move = a.status == static_cast<uint32_t>(NavStatus::Moving) || l > 0.05f ? m : Vec3{};
        }
        if (a.iState >= 0) {
            NavAgentState* st = at<NavAgentState>(world, stateId_, a.iState, stateStride_);
            st->status = a.status;
            st->failReason = a.failReason;
            st->poly = a.corridor.count ? paths_->polys(a.corridor.handle)[0] : 0;
            st->desiredVelocity = a.desired;
            st->velocity = a.vel;
            st->remainingDistance = a.status == static_cast<uint32_t>(NavStatus::Moving) ? a.remaining : 0.0f;
            st->path = a.corridor.handle;
            st->link = a.status == static_cast<uint32_t>(NavStatus::OnLink) ? a.link : 0u;
        }
        if (a.arrivedNow && arrivedEvent_ >= 0) {
            const NavArrived e{a.entity};
            events.emit(static_cast<uint32_t>(arrivedEvent_), &e, "Navigation");
        }
        if (a.linkReachedNow && linkEvent_ >= 0) {
            NavLinkReached e;
            e.entity = a.entity;
            e.link = a.link;
            e.start = a.linkStart;
            e.end = a.linkEnd;
            events.emit(static_cast<uint32_t>(linkEvent_), &e, "Navigation");
        }
        if (a.failedNow && failedEvent_ >= 0) {
            const NavFailed e{a.entity, a.failReason};
            events.emit(static_cast<uint32_t>(failedEvent_), &e, "Navigation");
        }
    }
}

// ---------------------------------------------------------------- debugging

bool NavigationSystem::debugAgent(EntityId e, AgentDebug& out) const {
    auto it = slotOf_.find(e);
    if (it == slotOf_.end()) return false;
    const Agent& a = agents_[it->second];
    out = AgentDebug{};
    out.status = a.status;
    out.position = a.corridor.count ? a.corridor.pos : a.pos;
    out.target = a.corridor.target;
    out.desiredVelocity = a.desired;
    out.velocity = a.vel;
    out.corridorPolys = static_cast<uint32_t>(a.corridor.count);
    out.partial = a.partial;
    auto* self = const_cast<NavigationSystem*>(this);
    if (nav::NavQuery* q = self->gameplayQuery(a.cfg.agentType); q && a.corridor.count) {
        Corners corners;
        nav::corridorFindCorners(*paths_, a.corridor, *q->detour(), corners);
        for (int k = 0; k < corners.count; ++k) out.corners.push_back(fromDt(&corners.verts[3 * k]));
    }
    return true;
}

}  // namespace me
