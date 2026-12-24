#pragma once
// Cloth, ropes and jelly as components (package me.softbody, docs/design/soft-bodies.md): a SoftBody makes an entity a
// sheet of cloth, a rope, or its Model soft; Wind blows on them. By default every client simulates its own for looks;
// SoftBodySimulate::Server puts one into the server's physics, where it pushes and is pushed.
#include <cstdint>

#include "me/core/Export.h"
#include "me/core/Types.h"

namespace me {

class ComponentRegistry;

enum class SoftBodyForm : uint32_t {
    Model = 0,  // the entity's Model.mesh: jelly, a balloon, a flag or a cape made in a modeling program
    Cloth = 1,  // a sheet of width x height in the entity's XY plane, facing +Z, its middle at the Transform
    Rope = 2,   // from the Transform down (or to `attached`)
};
enum class SoftBodySimulate : uint32_t {
    Clients = 0,  // for looks: every client its own, nothing over the network
    Server = 1,   // the server too, in its physics: things rest on it, rays hit it, its Transform follows it
};
// The parts of a cloth or rope that are held. Models are held where their .softbody says.
enum SoftBodyPins : uint32_t {
    kPinTopLeft = 1u << 0,
    kPinTopRight = 1u << 1,
    kPinBottomLeft = 1u << 2,
    kPinBottomRight = 1u << 3,
    kPinTop = 1u << 4,
    kPinBottom = 1u << 5,
    kPinLeft = 1u << 6,
    kPinRight = 1u << 7,
    kPinStart = 1u << 8,  // of a rope
    kPinEnd = 1u << 9,
};
enum SoftBodyFlags : uint32_t {
    kSoftBodyOneSided = 1u << 0,  // cloth: only the +Z side is drawn (for materials that draw both sides themselves)
};

struct SoftBody {
    uint64_t paint = 0;            // AssetId of a .softbody: which points are held, how far others may move
    uint32_t form = 1;             // SoftBodyForm
    uint32_t simulate = 0;         // SoftBodySimulate
    // cloth
    float width = 2.0f, height = 1.5f;  // m
    uint32_t columns = 20, rows = 15;   // squares: more = finer folds, and more work
    // rope
    float length = 3.0f;           // m
    float radius = 0.02f;          // m
    uint32_t segments = 24;        // pieces along it
    uint32_t sides = 8;            // corners of its round section
    // what holds it
    uint32_t pins = kPinLeft | kPinStart;  // SoftBodyPins held by this entity
    uint32_t attachedPins = kPinEnd;       // SoftBodyPins held by `attached`, when it is set
    EntityId attached = kInvalidEntity;
    Vec3 attachedOffset;           // where on it: m along its axes (its scale does not count), like the anchors of a Joint
    // what it is made of
    float mass = 0.5f;             // kg
    float stretch = 0.0f;          // 0 = does not, 1 = like a rubber band (as SoftBodyTuning, me/physics/SoftBodies.h)
    float shear = 0.3f;
    float bend = 0.7f;
    float maxStretch = 1.05f;      // times the distance from what holds it, 0 = no limit
    float firmness = 0.5f;         // closed models: goes back to its shape
    float pressure = 0.0f;         // Pa in closed models
    float wobble = 0.3f;           // s until closed models stand still again, about; 0 = at once
    float damping = 0.1f;
    float friction = 0.4f;
    float restitution = 0.0f;
    float gravityScale = 1.0f;
    float thickness = 0.02f;       // m from what it touches
    float airDrag = 1.0f;          // how much the air and the wind move it, 0 = not at all
    uint32_t iterations = 5;       // solver iterations per step: more = stiffer, and more work
    uint32_t layer = 0;            // collision layer, like Collider.layer
    uint32_t flags = 0;            // SoftBodyFlags
    float teleportDistance = 3.0f; // m its holder has to jump at once for it to come along without being dragged, 0 = never
};

// Air that moves along the entity's forward axis (-Z): everywhere, or within `radius` of the entity. Every soft body
// feels the sum of the winds where it is.
struct Wind {
    float speed = 6.0f;        // m/s
    float turbulence = 0.4f;   // how much gusts change it, 0 = steady, 1 = between nothing and twice as much
    float gustSize = 6.0f;     // m from one gust to the next
    float radius = 0.0f;       // m, fading out towards it; 0 = the whole world
};

inline constexpr const char* kSoftBodyName = "MultiEngine.SoftBody";
inline constexpr const char* kWindName = "MultiEngine.Wind";

ME_EXPORT void registerSoftBodyComponents(ComponentRegistry& registry);

}  // namespace me
