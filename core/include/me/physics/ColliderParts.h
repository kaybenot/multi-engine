#pragma once
// Bodies made of several shapes. An entity has one Collider; more shapes of one body sit on entities of their own
// whose Collider.body names it (like Joint.body). Physics, the navigation bake and the editor all read them here.
//
// Which body: Collider.body, followed to the end (a part of a part belongs to the same body). A body needs no Collider
// of its own: a RigidBody, or only a Transform for something static, is enough. Its layer, `trigger`, `ignore` and mass
// count for every shape; those of a part do not (a body without a Collider takes the layer of its first part). So does its
// friction, except where a part has a PhysicsSurface of its own.
// A part that is a zone itself (`trigger`) stays a zone of its own, unless its body is a zone: then it adds to that one.
//
// Where a part sits: when its entity is attached (Attachment, also through others) to the entity it names, where that puts
// it. Else in the space of that entity: Collider.center and rotation, and its own Transform does not matter. Sizes are
// multiplied by the part's own Transform.scale (scale is not inherited, as for attached entities).
//
// Header only: the packages that read colliders do not link the physics package.
#include "me/core/Math.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {

struct ColliderComponents {
    ColliderComponents() = default;
    explicit ColliderComponents(const ComponentRegistry& r)
        : transform(r, kTransformName), attachment(r, kAttachmentName), collider(r, kColliderName) {}
    ComponentHandle<Transform> transform;
    ComponentHandle<Attachment> attachment;
    ComponentHandle<Collider> collider;
};

// Where a shape sits in its body's space.
struct ColliderPlace {
    Vec3 position;
    Quat rotation;
};

// The entity whose body the shape of `e` belongs to: `e` itself without Collider.body. The entity may be gone (check
// World::alive). kInvalidEntity: the references go in a circle.
inline EntityId colliderBody(const World& world, const ColliderComponents& ids, EntityId e) {
    for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
        const Collider* c = world.get(ids.collider, e);
        if (!c || c->body == kInvalidEntity || c->body == e) return e;
        e = c->body;
    }
    return kInvalidEntity;
}

// Where `e` is in the space of `ancestor` by its attachments; false when it is not attached to it.
inline bool attachedPlace(const World& world, const ColliderComponents& ids, EntityId e, EntityId ancestor, ColliderPlace& place) {
    place = {};
    for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
        const Attachment* a = world.get(ids.attachment, e);
        if (!a || a->parent == kInvalidEntity || a->parent == e) return false;
        const Quat r = normalize(a->localRotation);
        place.position = a->localPosition + rotate(r, place.position);
        place.rotation = normalize(r * place.rotation);
        e = a->parent;
        if (e == ancestor) return true;
    }
    return false;
}

// Where the entity of a part sits in the space of the body it belongs to (colliderBody); center and rotation of its
// Collider come on top.
inline ColliderPlace colliderPlace(const World& world, const ColliderComponents& ids, EntityId e) {
    ColliderPlace place;
    for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
        const Collider* c = world.get(ids.collider, e);
        if (!c || c->body == kInvalidEntity || c->body == e) break;
        ColliderPlace up;
        if (attachedPlace(world, ids, e, c->body, up)) {
            place.position = up.position + rotate(up.rotation, place.position);
            place.rotation = normalize(up.rotation * place.rotation);
        }
        e = c->body;
    }
    return place;
}

// A shape's own measures at a scale: what physics, the navigation bake and the editor make of a Collider. Radii and
// heights are at least `kMinColliderSize`; a capsule is at least as tall as its round ends.
inline constexpr float kMinColliderSize = 0.01f;
struct ColliderMeasures {
    Vec3 center;     // scaled, in the entity's space
    Quat rotation;
    Vec3 half;       // Box; Plane: x and z, a square
    float radius = 0.0f, topRadius = 0.0f;
    float height = 0.0f;
    Vec3 stretch{1.0f, 1.0f, 1.0f};  // how much the scale stretches it along its own axes; `round`: its radii
    float round = 1.0f;
};
inline ColliderMeasures measureCollider(const Collider& c, Vec3 scale) {
    ColliderMeasures m;
    m.rotation = normalize(c.rotation);  // (all zeros, from code that never set it: no rotation)
    m.center = {c.center.x * scale.x, c.center.y * scale.y, c.center.z * scale.z};
    // how much the entity's scale stretches the shape along its own axes (exact for quarter turns)
    const auto along = [&](Vec3 axis) {
        const Vec3 a = rotate(m.rotation, axis);
        return std::sqrt(lengthSq(Vec3{a.x * scale.x, a.y * scale.y, a.z * scale.z}));
    };
    const Vec3 s{along({1, 0, 0}), along({0, 1, 0}), along({0, 0, 1})};
    const auto atLeast = [](float v) { return std::fmax(kMinColliderSize, std::fabs(v)); };  // (NaN: the minimum)
    m.half = {atLeast(0.5f * c.size.x * s.x), atLeast(0.5f * c.size.y * s.y), atLeast(0.5f * c.size.z * s.z)};
    const auto shape = static_cast<ColliderShape>(c.shape);
    if (shape == ColliderShape::Plane) m.half.x = m.half.z = std::fmax(m.half.x, m.half.z);  // (as Jolt's: as far both ways)
    m.stretch = s;
    const float round = m.round = shape == ColliderShape::Sphere ? std::fmax(s.x, std::fmax(s.y, s.z)) : std::fmax(s.x, s.z);
    m.radius = atLeast(c.radius * round);
    m.topRadius = std::fmax(0.0f, std::fabs(c.topRadius * round));
    m.height = atLeast(c.height * s.y);
    if (shape == ColliderShape::Capsule) m.height = std::fmax(m.height, 2.0f * m.radius);
    if (shape == ColliderShape::TaperedCapsule) {
        m.topRadius = atLeast(m.topRadius);
        m.height = std::fmax(m.height, 2.0f * std::fmax(m.radius, m.topRadius));
    }
    return m;
}
inline bool usesModel(const Collider& c) {
    return c.shape == static_cast<uint32_t>(ColliderShape::Mesh) || c.shape == static_cast<uint32_t>(ColliderShape::ConvexHull);
}

}  // namespace me
