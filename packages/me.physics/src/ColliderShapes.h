#pragma once
// Jolt shapes made from colliders: one shape of a Collider, several of them as one body's compound (Collider.body), the
// loaders of collision files behind Mesh, ConvexHull and terrains. Internal to the package.
// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <cstdint>
#include <vector>

#include "me/physics/ColliderParts.h"

namespace me {

// Sets up Jolt once per process (allocator, factory, types); every function here calls it. Defined in JoltPhysicsWorld.cpp.
void ensureJolt();

using JoltShape = JPH::RefConst<JPH::Shape>;

// What the body that gets a shape does: Jolt simulates no concave meshes (a dynamic body gets their convex hull) and moves
// no planes (a moving body gets a thin box).
enum class ShapeUse { Fixed, Kinematic, Dynamic };

// One shape of a body.
struct ColliderPart {
    EntityId entity = kInvalidEntity;
    Collider collider;  // `mesh` filled in (the entity's Model)
    Vec3 scale{1.0f, 1.0f, 1.0f};
    ColliderPlace place;  // in the body's space
};

// How much memory the shapes made from models may take before those that no body uses are dropped (0: no limit;
// PhysicsSettings::shapeMemory). For the whole process, like the shapes: the last call counts.
void setShapeMemory(uint32_t megabytes);
// What they take now, in bytes.
size_t shapeMemoryUsed();

// The shape of a collider; its origin is the entity's origin. Shared: equal colliders get the same shape, in every world.
JoltShape colliderShape(const Collider& c, Vec3 scale, ShapeUse use);

// All shapes of one body, in the order given. Each remembers its entity (partAt). A single part is not made a compound.
JoltShape compoundShape(const std::vector<ColliderPart>& parts, ShapeUse use);
// The same as a compound whose parts can be moved in place (movePartsTo), for bodies whose parts move: a turret, an arm.
// Null for a single part.
JPH::Ref<JPH::MutableCompoundShape> movableCompoundShape(const std::vector<ColliderPart>& parts, ShapeUse use);
void movePartsTo(JPH::MutableCompoundShape& shape, const std::vector<ColliderPart>& parts);
// The entity whose shape a hit's sub-shape belongs to; `single` when the shape is no compound.
EntityId partAt(const JPH::Shape* shape, JPH::SubShapeID id, EntityId single);

// What a shape is made from, as a number: another one means another shape. Not the fields that change in place (ignore, ...).
uint64_t colliderKey(const Collider& c, Vec3 scale);
uint64_t placeKey(const ColliderPlace& place);

// Capsule standing on the entity origin (feet at y = 0).
JoltShape characterShape(float radius, float height);

}  // namespace me
