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

#include "me/assets/AssetManager.h"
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

// ---- shapes made in the background (Collider.background)

// The shapes made from a collision file (Library/Imported/<id>.col), and the box around its vertices: read much faster than
// a shape is made, so it is known earlier where the shape will be.
struct MeshShapeAsset {
    JoltShape shape;
};
struct HullShapeAsset {
    JoltShape shape;
};
struct MeshBoundsAsset {
    Vec3 low, high;
};

// The files a body's shapes are made from, while they load. It holds them, so that they are there when the body is made.
struct ShapesLoading {
    std::vector<AssetRef<MeshShapeAsset>> meshes;
    std::vector<AssetRef<HullShapeAsset>> hulls;
    std::vector<AssetRef<MeshBoundsAsset>> bounds;
    int syncs = 0;  // how often the body was looked at and not ready
    // Where its mesh was found to have no triangles (cutMeshShape), of the shape with this key: not looked at again.
    std::vector<JPH::AABox> nothingIn;
    uint64_t nothingOf = 0;
};

// True when compoundShape(parts, use) has nothing to wait for (also when no part is to be made in the background). False: what
// is missing is being loaded.
bool shapesReady(const std::vector<ColliderPart>& parts, ShapeUse use, ShapesLoading& loading);
// The box of a body's shapes in its own space. False: not known yet (`now`: read before this returns), or there is none.
bool shapesBounds(const std::vector<ColliderPart>& parts, ShapeUse use, bool now, Vec3& low, Vec3& high);
// Collision files of `parts` that compoundShape() would have to wait for: makes the shape of one of them, on this thread.
struct MissingShape {
    uint64_t mesh = 0;
    bool hull = false;
    void load() const;
    bool operator==(const MissingShape&) const = default;
};
void missingShapes(const std::vector<ColliderPart>& parts, ShapeUse use, std::vector<MissingShape>& out);

// The part of a mesh collider that lies in some boxes (in the body's space): its triangles there and nothing else, exactly as
// in the whole shape. Made in a fraction of the time, for something that needs the ground under it now while the whole
// shape is made in the background. Whole: the mesh is so small that a part saves nothing, or its file cannot be read.
enum class CutResult { Made, Nothing, Whole };
CutResult cutMeshShape(const ColliderPart& part, const std::vector<JPH::AABox>& boxes, JoltShape& out);

// What a shape is made from, as a number: another one means another shape. Not the fields that change in place (ignore, ...).
// A collider of a mesh that game code has not made yet, or has removed (me/assets/RuntimeMeshes.h): it collides with nothing.
bool isAbsent(const Collider& c);
uint64_t colliderKey(const Collider& c, Vec3 scale);
uint64_t placeKey(const ColliderPlace& place);

// Capsule standing on the entity origin (feet at y = 0).
JoltShape characterShape(float radius, float height);

}  // namespace me
