#pragma once
// What is done along a curve, as components (package me.splines, docs/design/curves.md). All of them name the entity with
// the Spline, or use their own. SplineObjects places a model every few meters and SplineMesh bends one along the curve:
// neither makes entities, and every process works out the same ones. SplineFollow moves its entity.
#include <cstdint>

#include "me/core/Curve.h"
#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me {

class ComponentRegistry;

// How what is on a curve is turned.
enum class SplineAlign : uint32_t {
    Along = 0,    // with the curve, uphill and in its banks too
    Upright = 1,  // to where the curve goes, but standing straight (posts, trees, walking people)
    Keep = 2,     // as its own rotation says
};
enum class SplineCollision : uint32_t {
    None = 0,
    Box = 1,
    Capsule = 2,  // standing upright in the object
};
enum SplineToolFlags : uint32_t {
    kSplineNoShadowCasting = 1u << 0,
    kSplineKeepSpacing = 1u << 1,  // objects: exactly `spacing` apart, whatever is left over stays empty at the end. mesh: pieces keep
                                   // their length, the last one is left out when it does not fit
};

// A model every few meters.
struct SplineObjects {
    EntityId spline = kInvalidEntity;  // the entity with the curve; 0 = this one
    uint64_t mesh = 0;                 // AssetId of a model or a BuiltinMesh
    uint64_t material = 0;             // 0 = the model's own
    float spacing = 4.0f;              // m along the curve
    float start = 0.0f, end = 0.0f;    // m left empty at both ends
    Vec3 offset;                       // from the curve: right, up, back (its -Z goes along the curve)
    Vec3 rotation;                     // rad, of the model: pitch (X), yaw (Y), roll (Z)
    uint32_t align = static_cast<uint32_t>(SplineAlign::Upright);
    float scaleMin = 1.0f, scaleMax = 1.0f;
    float randomAlong = 0.0f;          // m each may stand off its place along the curve, ...
    float randomAside = 0.0f;          // ... to either side
    float randomYaw = 0.0f;            // rad it may be turned, either way
    uint32_t seed = 1;
    uint32_t collision = 0;            // SplineCollision
    Vec3 collisionSize{0.3f, 2.0f, 0.3f};  // m at scale 1: a box; a capsule is x wide and y high
    Vec3 collisionCenter{0.0f, 1.0f, 0.0f};
    uint32_t flags = 0;                // SplineToolFlags
    uint32_t layers = 1;               // rendering layers, as Model::layers
};

// A model repeated along the curve and bent to it: rails, a guard rail, a pipe, a wall, a bridge.
struct SplineMesh {
    EntityId spline = kInvalidEntity;
    uint64_t mesh = 0;
    uint64_t material = 0;
    uint32_t axis = 0;                 // which way the model is long: 0 = Z, 1 = X
    float length = 0.0f;               // m one piece takes; 0 = as long as the model
    float start = 0.0f, end = 0.0f;    // m left empty at both ends
    Vec3 offset;                       // of the model from the curve: right, up (Z is not used)
    float scale = 1.0f;                // of its width and height
    uint32_t collision = 0;            // SplineCollision (None, Box)
    Vec3 collisionSize{1.0f, 1.0f, 0.0f};    // m: width and height of the boxes, `offset` and `scale` not applied to it yet
    Vec3 collisionCenter{0.0f, 0.5f, 0.0f};  // right, up
    uint32_t flags = 0;                // SplineToolFlags
    uint32_t layers = 1;
};

enum class SplineFollowMode : uint32_t {
    Once = 0,      // stops at the end
    Loop = 1,      // from the start again (closed curves: round and round)
    PingPong = 2,  // there and back
};
enum class SplineFollowRun : uint32_t {
    Server = 0,   // the server moves it, everybody sees it at the same place
    Clients = 1,  // every client by itself, nothing sent: cameras, birds, what is only looked at
};

// Moves its entity along a curve.
struct SplineFollow {
    EntityId spline = kInvalidEntity;
    float speed = 2.0f;                // m/s; negative: backwards. Not used when `duration` is set
    float duration = 0.0f;             // s from one end to the other
    CurveId progress = 0;              // with `duration`: how far along (0..1) at which part of the time (0..1); none = evenly
    float time = 0.0f;                 // s it is on its way: goes on by itself where it runs. Setting it moves it
    uint32_t mode = static_cast<uint32_t>(SplineFollowMode::Loop);
    uint32_t align = static_cast<uint32_t>(SplineAlign::Along);
    uint32_t run = 0;                  // SplineFollowRun
    uint32_t paused = 0;
    Vec3 offset;                       // from the curve: right, up, back
    EntityId lookAt = kInvalidEntity;  // turned to this entity instead (cameras)
};

inline constexpr const char* kSplineObjectsName = "MultiEngine.SplineObjects";
inline constexpr const char* kSplineMeshName = "MultiEngine.SplineMesh";
inline constexpr const char* kSplineFollowName = "MultiEngine.SplineFollow";

void registerSplineToolComponents(ComponentRegistry& registry);

}  // namespace me
