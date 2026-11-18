// The navigation system of a map instance: agents walking on the navigation mesh (see NavigationSystem.h).
#include "me/navigation/NavigationSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "NavCorridor.h"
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
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

using nav::Corners;
using nav::Corridor;

namespace {

using Clock = std::chrono::steady_clock;
float msBetween(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<float, std::milli>(b - a).count(); }

float length2D(Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); }
float distance2D(Vec3 a, Vec3 b) { return length2D(b - a); }
Vec3 fromDt(const float* p) { return {p[0], p[1], p[2]}; }

enum Request : uint8_t { kNoRequest = 0, kQueued = 1, kSearching = 2 };

constexpr float kOptimizeRangeRadii = 30.0f;  // visibility shortcuts look this many agent radii ahead
constexpr uint32_t kVisibilityEvery = 4;       // ticks between visibility optimizations of an agent
constexpr uint32_t kTopologyEvery = 40;         // ticks between topology optimizations
constexpr int kContinueAtPolys = 6;             // an unfinished corridor is planned further when this few polygons are left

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

    Vec3 pos;                 // where it is (gathered)
    Vec3 written;             // where the system put it last tick (Direct): a different Transform = moved by game code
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
    Vec3 target;              // what game code asked for
    Corridor corridor;
    bool partial = false;     // the corridor stops before the goal: planned further on the way (long paths)
    bool unreachable = false; // the goal cannot be reached: walks as close as it can
    uint8_t request = kNoRequest;
    bool wantRequest = false;
    uint64_t queuedAt = 0;
    float remaining = 0.0f;
    bool arrivedNow = false, failedNow = false;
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
    Vec3 start, goal;
    uint32_t budget = 0;
    uint32_t used = 0;
};

struct NavigationSystem::ThreadContext {
    std::vector<std::unique_ptr<nav::NavQuery>> queries;  // per agent type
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

void NavigationSystem::bindMeshes() {
    byAgentType_.assign(settings_.agentTypes.size(), nullptr);
    if (meshes_)
        for (size_t i = 0; i < settings_.agentTypes.size(); ++i) {
            const nav::LoadedAgentMesh* mesh = meshes_->find(settings_.agentTypes[i].name);
            byAgentType_[i] = mesh;
            if (!mesh && loadError_.empty())
                loadError_ = "agent type " + settings_.agentTypes[i].name + " has no navigation mesh in this map (bake it again)";
        }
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
                                                      FieldDesc{"Start", offsetof(NavLinkReached, start), sizeof(Vec3), FieldKind::Vec3},
                                                      FieldDesc{"End", offsetof(NavLinkReached, end), sizeof(Vec3), FieldKind::Vec3}});
}

const nav::LoadedAgentMesh* NavigationSystem::agentMesh(uint32_t agentType) const {
    return agentType < byAgentType_.size() ? byAgentType_[agentType] : nullptr;
}

nav::NavQuery* NavigationSystem::gameplayQuery(uint32_t agentType) {
    const nav::LoadedAgentMesh* mesh = agentMesh(agentType);
    if (!mesh) return nullptr;
    if (gameplayQueries_.size() < byAgentType_.size()) gameplayQueries_.resize(byAgentType_.size());
    auto& q = gameplayQueries_[agentType];
    if (!q) {
        q = std::make_unique<nav::NavQuery>();
        q->init(mesh->mesh.get(), settings_.runtime.maxSearchNodes);
    }
    return q.get();
}

nav::AreaFilter NavigationSystem::filter(uint32_t areaMask) const {
    nav::AreaFilter f;
    f.setAreas(settings_, areaMask);
    f.setDisabled(&disabledPolys_);
    return f;
}

NavigationSystem::ThreadContext& NavigationSystem::context(size_t worker) {
    while (contexts_.size() <= worker) contexts_.push_back(std::make_unique<ThreadContext>());
    return *contexts_[worker];
}

nav::NavQuery* NavigationSystem::agentQuery(ThreadContext& ctx, uint32_t agentType) {
    const nav::LoadedAgentMesh* mesh = agentMesh(agentType);
    if (!mesh) return nullptr;
    if (ctx.queries.size() < byAgentType_.size()) ctx.queries.resize(byAgentType_.size());
    auto& q = ctx.queries[agentType];
    if (!q) {
        q = std::make_unique<nav::NavQuery>();
        q->init(mesh->mesh.get(), 256);  // corridor work only needs small searches (topology: 32 nodes)
    }
    return q.get();
}

void NavigationSystem::warp(EntityId agent, Vec3 position) {
    if (transformId_ != kInvalidComponent)
        if (auto* t = static_cast<Transform*>(world_.get(transformId_, agent))) t->position = position;
    warps_.push_back({agent, position});
}

// ---------------------------------------------------------------- tick

void NavigationSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Navigation");
    const auto t0 = Clock::now();
    ++tick_;
    stats_.completed = stats_.nodes = 0;
    if (agentId_ == kInvalidComponent || transformId_ == kInvalidComponent) return;
    gather(world);
    for (Agent& a : agents_)
        if (a.alive) a.stepDt = a.active ? dt * (a.lod == static_cast<uint8_t>(SimulationLod::Far) && cells_ ? static_cast<float>(cells_->settings().farTickInterval) : 1.0f) : 0.0f;
    processCommands(world);
    const auto t1 = Clock::now();
    correct(0, order_.size(), context(0));
    const auto t2 = Clock::now();
    queueRequests();
    runSearches();
    const auto t3 = Clock::now();
    steer(0, order_.size(), context(0), dt);
    const auto t4 = Clock::now();
    for (uint32_t s : order_) agents_[s].planned = agents_[s].desired;  // avoidance: stage 4
    const auto t5 = Clock::now();
    move(0, order_.size(), context(0), dt);
    const auto t6 = Clock::now();
    scatter(world);
    const auto t7 = Clock::now();
    stats_.msGather = msBetween(t0, t1);
    stats_.msCorrect = msBetween(t1, t2);
    stats_.msRequests = msBetween(t2, t3);
    stats_.msSteer = msBetween(t3, t4);
    stats_.msAvoid = msBetween(t4, t5);
    stats_.msMove = msBetween(t5, t6);
    stats_.msScatter = msBetween(t6, t7);
    stats_.msTotal = msBetween(t0, t7);
    stats_.pathBytes = paths_->bytes();
    stats_.pathsInUse = paths_->blocksInUse();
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
    slotOf_[e] = slot;
    ++live_;
    orderDirty_ = true;
}

void NavigationSystem::removeAgent(uint32_t slot) {
    Agent& a = agents_[slot];
    if (a.corridor.handle) paths_->release(a.corridor.handle);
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
        auto f = filterOfMask_.find(a.cfg.areaMask);
        if (f == filterOfMask_.end()) {
            f = filterOfMask_.emplace(a.cfg.areaMask, static_cast<uint32_t>(filters_.size())).first;
            filters_.push_back(filter(a.cfg.areaMask));
        }
        a.filter = f->second;
        a.iTransform = locate(world, transformId_, a.entity, a.iTransform);
        a.hasTransform = a.iTransform >= 0;
        if (a.hasTransform) a.pos = at<Transform>(world, transformId_, a.iTransform, transformStride_)->position;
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
}

void NavigationSystem::processCommands(World&) {
    for (const WarpCommand& w : warps_) {
        auto it = slotOf_.find(w.entity);
        if (it == slotOf_.end()) continue;
        Agent& a = agents_[it->second];
        a.pos = w.position;
        a.corridor.count = 0;  // found again where it is now
        a.vel = a.desired = a.planned = Vec3{};
        a.hasWritten = false;
        if (a.hasDestination && (a.status == static_cast<uint32_t>(NavStatus::Moving) || a.status == static_cast<uint32_t>(NavStatus::Pending)))
            a.wantRequest = true;
    }
    warps_.clear();
}

// ---------------------------------------------------------------- 2. correction

void NavigationSystem::correct(size_t begin, size_t end, ThreadContext& ctx) {
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        if (!a.hasTransform) continue;
        nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
        if (!q) continue;  // no mesh: fails when it gets a destination
        const dtQueryFilter& f = filters_[a.filter].detour();
        const float ext[3] = {std::max(a.radius * 2.0f, 1.0f), std::max(a.height * 0.75f, 2.0f), std::max(a.radius * 2.0f, 1.0f)};
        auto placeOnMesh = [&] {
            const float p[3] = {a.pos.x, a.pos.y, a.pos.z};
            dtPolyRef ref = 0;
            float nearest[3];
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
        const bool moved = character || !a.hasWritten || distance2D(a.pos, a.written) > 1e-3f;
        if (!moved) continue;
        const Vec3 wanted = a.pos;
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
        a.arrivedNow = a.failedNow = false;
        if (a.iDest >= 0) {
            const NavDestination& d = *at<NavDestination>(world_, destinationId_, a.iDest, destinationStride_);
            if (!a.versionSeen || d.version != a.seenVersion) {
                a.versionSeen = true;
                const bool fresh = d.version != a.seenVersion || d.version != 0;
                a.seenVersion = d.version;
                if (fresh && d.mode == static_cast<uint32_t>(NavDestinationMode::Stop)) {
                    a.status = static_cast<uint32_t>(NavStatus::Idle);
                    a.failReason = 0;
                    a.hasDestination = false;
                    a.wantRequest = false;
                    a.partial = a.unreachable = false;
                    if (a.corridor.count > 1) a.corridor.count = 1;
                    a.corridor.target = a.corridor.pos;
                    a.desired = a.planned = Vec3{};
                    if (a.request == kQueued) a.request = kNoRequest;
                } else if (fresh) {
                    a.target = d.target;
                    a.hasDestination = true;
                    a.wantRequest = true;
                    a.status = static_cast<uint32_t>(NavStatus::Pending);
                    a.failReason = 0;
                }
            }
        }
        // an unfinished corridor (search limit): planned further before its end
        if (a.status == static_cast<uint32_t>(NavStatus::Moving) && a.partial && a.corridor.count <= kContinueAtPolys && a.request == kNoRequest)
            a.wantRequest = true;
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
    auto assign = [&] {
        for (auto& sp : searches_) {
            Search& s = *sp;
            while (!s.active && taken < queue_.size()) {
                const uint32_t slot = queue_[taken++];
                Agent& a = agents_[slot];
                if (!a.alive || a.request != kQueued) continue;
                const nav::LoadedAgentMesh* mesh = agentMesh(a.cfg.agentType);
                if (s.queries.size() < byAgentType_.size()) s.queries.resize(byAgentType_.size());
                auto& q = s.queries[a.cfg.agentType];
                if (!q) {
                    q = std::make_unique<nav::NavQuery>();
                    q->init(mesh->mesh.get(), settings_.runtime.maxSearchNodes);
                }
                s.query = q->detour();
                s.filter = filters_[a.filter];
                const dtQueryFilter& f = s.filter.detour();
                const float ext[3] = {std::max(a.radius * 2.0f, 2.0f), std::max(a.height, 4.0f), std::max(a.radius * 2.0f, 2.0f)};
                dtPolyRef startRef = a.corridor.count ? paths_->polys(a.corridor.handle)[0] : 0;
                float start[3] = {a.corridor.pos.x, a.corridor.pos.y, a.corridor.pos.z};
                if (!startRef || !s.query->isValidPolyRef(startRef, &f)) {
                    const float p[3] = {a.pos.x, a.pos.y, a.pos.z};
                    s.query->findNearestPoly(p, ext, &f, &startRef, start);
                }
                if (!startRef) {
                    fail(a, static_cast<uint32_t>(NavFailReason::StartOffMesh));
                    a.request = kNoRequest;
                    continue;
                }
                const float t[3] = {a.target.x, a.target.y, a.target.z};
                float goal[3];
                dtPolyRef goalRef = 0;
                s.query->findNearestPoly(t, ext, &f, &goalRef, goal);
                if (!goalRef) {
                    fail(a, static_cast<uint32_t>(NavFailReason::TargetOffMesh));
                    a.request = kNoRequest;
                    continue;
                }
                s.query->initSlicedFindPath(startRef, goalRef, start, goal, &f);
                s.active = true;
                s.slot = slot;
                s.entity = a.entity;
                s.agentType = a.cfg.agentType;
                s.goalRef = goalRef;
                s.start = fromDt(start);
                s.goal = fromDt(goal);
                s.used = 0;
                a.request = kSearching;
            }
        }
    };
    uint32_t budget = settings_.runtime.nodesPerTick;
    for (int round = 0; round < 64; ++round) {
        assign();
        uint32_t running = 0;
        for (auto& s : searches_) running += s->active ? 1 : 0;
        if (!running || budget < 16) break;
        // the rest of the budget, split evenly between the running searches
        const uint32_t each = std::max<uint32_t>(16, budget / running);
        for (auto& sp : searches_) {
            Search& s = *sp;
            if (!s.active || budget == 0) continue;
            int done = 0;
            s.status = s.query->updateSlicedFindPath(static_cast<int>(std::min(each, budget)), &done);
            s.used += static_cast<uint32_t>(done);
            stats_.nodes += static_cast<uint32_t>(done);
            budget -= std::min<uint32_t>(budget, static_cast<uint32_t>(std::max(done, 1)));
            if (!dtStatusInProgress(s.status)) finishSearch(s);
        }
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(taken));
    uint32_t searching = 0;
    for (auto& s : searches_) searching += s->active ? 1 : 0;
    stats_.searching = searching;
    stats_.queued = static_cast<uint32_t>(queue_.size());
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
    Vec3 end = s.goal;
    if (!reached) {
        float g[3] = {s.goal.x, s.goal.y, s.goal.z}, closest[3];
        if (dtStatusSucceed(s.query->closestPointOnPoly(path[n - 1], g, closest, nullptr))) end = fromDt(closest);
    }
    a.partial = !reached && limited;
    a.unreachable = !reached && !limited;
    // the search started where the agent was; it may have walked on since
    Corridor& c = a.corridor;
    const Vec3 now = c.count ? c.pos : a.pos;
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
        const Vec3 pos = a.corridor.pos;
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
        Vec3 from = pos;
        for (int k = 0; k < corners.count; ++k) {
            const Vec3 c = fromDt(&corners.verts[3 * k]);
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
        const Vec3 next = fromDt(&corners.verts[0]);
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
    stats_.moving = moving;
}

// ---------------------------------------------------------------- 7. movement

void NavigationSystem::move(size_t begin, size_t end, ThreadContext& ctx, float) {
    for (size_t i = begin; i < end; ++i) {
        Agent& a = agents_[order_[i]];
        if (!a.hasTransform || a.corridor.empty() || !a.active) continue;
        const float dt = a.stepDt;
        // velocity towards the planned one, as fast as the agent accelerates
        if (a.status != static_cast<uint32_t>(NavStatus::Moving)) a.planned = Vec3{};
        Vec3 dv = a.planned - a.vel;
        dv.y = 0.0f;
        const float maxDv = std::max(a.cfg.acceleration, 0.1f) * dt;
        const float dvLen = length2D(dv);
        if (dvLen > maxDv && dvLen > 0.0f) dv = dv * (maxDv / dvLen);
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
            const float step = a.cfg.angularSpeed * 3.14159265f / 180.0f * dt;
            a.yaw += std::clamp(d, -step, step);
        }
        if (a.cfg.motion == static_cast<uint32_t>(NavMotion::CharacterController)) continue;  // physics moves it (next tick)
        if (speed < 1e-4f) continue;
        nav::NavQuery* q = agentQuery(ctx, a.cfg.agentType);
        if (!q) continue;
        const Vec3 next = a.corridor.pos + a.vel * dt;
        if (nav::corridorMovePosition(*paths_, a.corridor, next, *q->detour(), filters_[a.filter].detour())) a.pos = a.corridor.pos;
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
            if (length2D(a.vel) > 0.05f) t->rotation = quatFromYawPitchRoll(a.yaw);
        } else if (a.iCharacter >= 0) {
            CharacterController* cc = at<CharacterController>(world, characterId_, a.iCharacter, characterStride_);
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
        }
        if (a.arrivedNow && arrivedEvent_ >= 0) {
            const NavArrived e{a.entity};
            events.emit(static_cast<uint32_t>(arrivedEvent_), &e, "Navigation");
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
