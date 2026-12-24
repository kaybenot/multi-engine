#pragma once
// Navigation components (package me.navigation): data only, mirrored in C# (MultiEngine.Navigation)
// with the same names and layout. Nothing is replicated: the server moves agents and clients see
// their Transform.
//
//   NavAgent        an entity that walks on the navigation mesh (configuration, set by game code)
//   NavDestination  where it goes (game code writes it; a new version is a new request)
//   NavAgentState   what the navigation system says about it (status, path, velocities)
//   NavObstacle     something agents go around (carve: cut out of the mesh; else only avoided)
//   NavModifier     a volume that changes the area of the mesh inside it (or cuts it out)
//   NavLink         a connection the mesh does not have by itself (a jump, a ladder, a gap)
#include <cstdint>

#include "me/core/Export.h"
#include "me/core/Types.h"

namespace me {

class ComponentRegistry;

// How an agent moves.
enum class NavMotion : uint32_t {
    Direct = 0,               // the navigation system moves the Transform along the mesh (crowds; no physics)
    CharacterController = 1,  // the system sets CharacterController.move, physics moves the character
};

// How much an agent cares about others.
enum class NavQuality : uint8_t {
    None = 0,        // walks through other agents
    Separation = 1,  // keeps a little apart (cheap)
    Avoidance = 2,   // reciprocal velocity obstacles: plans around the others (full)
};

enum class NavStatus : uint32_t {
    Idle = 0,     // no destination
    Pending = 1,  // the path is being computed
    Moving = 2,
    Arrived = 3,
    Failed = 4,   // see NavAgentState::failReason
    OnLink = 5,   // on a NavLink: waits for game code (Navigation.CompleteLink) or crosses it by itself
};

enum class NavFailReason : uint32_t {
    None = 0,
    NoNavMesh = 1,       // the map has no navigation mesh for the agent's type (bake it)
    StartOffMesh = 2,    // the agent is not on (or near) the mesh
    TargetOffMesh = 3,   // nothing walkable near the destination
    NoPath = 4,          // the destination cannot be reached (another island, closed area)
    Partial = 5,         // not used as a failure: the agent walks as close as it can (status Arrived when there)
};

enum class NavDestinationMode : uint32_t { Move = 0, Stop = 1 };

// Shapes of NavObstacle / NavModifier.
enum class NavShape : uint32_t { Box = 0, Cylinder = 1 };

enum class NavModifierMode : uint32_t {
    Area = 0,  // the mesh inside gets `area`
    Cut = 1,   // no mesh inside (like NotWalkable)
};

struct NavAgent {
    uint32_t agentType = 0;          // index of Project Settings > Navigation > Agent types (C#: NavAgentTypes.*)
    float speed = 3.5f;              // m/s
    float acceleration = 8.0f;       // m/s²
    float angularSpeed = 540.0f;     // degrees/s: how fast it turns towards where it walks
    float stoppingDistance = 0.1f;   // m: arrived this close to the destination
    uint32_t areaMask = ~0u;         // bit i = it may walk on area i
    uint32_t motion = 0;             // NavMotion
    uint8_t avoidancePriority = 50;  // 0 = most important (others give way), 99 = gives way to all
    uint8_t quality = 2;             // NavQuality
    uint8_t autoTraverseLinks = 1;   // 1: crosses NavLinks by itself (a straight line); 0: waits on them for game code
    uint8_t reserved = 0;
};

struct NavDestination {
    WorldPosition target;
    uint32_t version = 0;  // a new value = a new request (C# Navigation.SetDestination increments it)
    uint32_t mode = 0;     // NavDestinationMode
};

struct NavAgentState {
    uint32_t status = 0;      // NavStatus
    uint32_t failReason = 0;  // NavFailReason
    uint64_t poly = 0;        // the polygon it stands on (0: off the mesh)
    Vec3 desiredVelocity;     // where steering wants to go (m/s)
    Vec3 velocity;            // after avoidance (m/s)
    float remainingDistance = 0.0f;  // along the path to the destination (m; an estimate for long paths)
    uint32_t path = 0;        // handle into the navigation system's pool of paths (0 = none)
    uint32_t link = 0;        // OnLink: the NavLink entity
    uint32_t reserved = 0;
};

struct NavObstacle {
    uint32_t shape = 0;           // NavShape
    Vec3 size{1.0f, 1.0f, 1.0f};  // box: full size; cylinder: x = diameter, y = height (Transform.scale applies)
    uint32_t carve = 0;           // 1: cut out of the mesh (tiles are rebuilt); 0: only avoided by agents
    float moveThreshold = 0.5f;   // carve: m it has to move before the mesh is cut again
};

struct NavModifier {
    uint32_t shape = 0;           // NavShape
    Vec3 size{1.0f, 1.0f, 1.0f};  // like NavObstacle (Transform.scale applies; boxes turn with the Transform's yaw)
    uint32_t mode = 0;            // NavModifierMode
    uint32_t area = 0;            // Area: the area index (C#: NavAreas.*)
    uint32_t agentTypes = ~0u;    // bit i = agent type i
};

struct NavLink {
    Vec3 start;                   // relative to the Transform (turned and moved with it)
    Vec3 end{0.0f, 0.0f, 2.0f};
    float width = 0.0f;           // m; 0 = a point at each end (the agent's radius)
    uint32_t bidirectional = 1;
    uint32_t area = 3;            // the area index (Jump by default)
    uint32_t agentTypes = ~0u;    // bit i = agent type i
    uint32_t autoTraverse = 1;    // 1: agents cross it in a straight line by themselves (unless NavAgent says otherwise)
};

// Events (the server world's EventBus; C#: MultiEngine.NavArrived, ...).
struct NavArrived {
    EntityId entity = kInvalidEntity;
};
struct NavFailed {
    EntityId entity = kInvalidEntity;
    uint32_t reason = 0;  // NavFailReason
};
struct NavLinkReached {
    EntityId entity = kInvalidEntity;
    EntityId link = kInvalidEntity;  // the NavLink entity (0 if it has gone)
    WorldPosition start, end;        // where the agent got on and where it gets off (world space)
};

inline constexpr const char* kNavAgentName = "MultiEngine.NavAgent";
inline constexpr const char* kNavDestinationName = "MultiEngine.NavDestination";
inline constexpr const char* kNavAgentStateName = "MultiEngine.NavAgentState";
inline constexpr const char* kNavObstacleName = "MultiEngine.NavObstacle";
inline constexpr const char* kNavModifierName = "MultiEngine.NavModifier";
inline constexpr const char* kNavLinkName = "MultiEngine.NavLink";
inline constexpr const char* kNavArrivedName = "MultiEngine.NavArrived";
inline constexpr const char* kNavFailedName = "MultiEngine.NavFailed";
inline constexpr const char* kNavLinkReachedName = "MultiEngine.NavLinkReached";

ME_EXPORT void registerNavigationComponents(ComponentRegistry& registry);

}  // namespace me
