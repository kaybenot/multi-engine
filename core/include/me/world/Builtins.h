#pragma once
#include <cstdint>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// Core components (always present). C# mirrors them in Engine.Managed/Builtins
// (MultiEngine.Transform, MultiEngine.Name) with the same names and memory layout.
// Packages add their own: me.rendering (Model, lights: me/rendering/RenderComponents.h),
// me.netcode (ServerOnly, AlwaysRelevant: me/netcode/NetComponents.h), me.physics, ...

// Placement in the world. Interest management uses `position`; clients interpolate position and
// rotation (slerp) between snapshots. Both go over the unreliable channel (the rotation as
// "smallest three", 32 bits); scale changes rarely, so it goes reliably.
// Yaw / pitch / roll helpers: me/core/Math.h (quatFromYawPitchRoll, toYawPitchRoll, yawOf).
struct Transform {
    WorldPosition position;  // exact at any distance (me/core/Types.h); reads and assigns like a Vec3
    Quat rotation;  // unit quaternion; forward is -Z
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// Editor/debug name. Never sent to clients.
struct Name {
    char text[48] = {};
};

// Keeps an entity at a fixed place relative to another one (a weapon in a hand, the wheels of a
// vehicle, the parts of a building) without a transform hierarchy: after the simulation the server
// writes the entity's Transform from its parent's (updateAttachments), and clients draw it from the
// parent's interpolated transform, so the two never drift apart (what a client made itself also gets
// its Transform from there, every frame). Scale is not inherited. `bone`:
// a bone of the parent's skeleton to follow instead of the parent itself - clients only (package
// me.animation poses skeletons; the server uses the parent's Transform).
struct Attachment {
    EntityId parent = kInvalidEntity;
    Vec3 localPosition;  // in the parent's (or the bone's) space
    Quat localRotation;
    char bone[64] = {};
};

inline constexpr const char* kTransformName = "MultiEngine.Transform";
inline constexpr const char* kNameName = "MultiEngine.Name";
inline constexpr const char* kAttachmentName = "MultiEngine.Attachment";
// Loops (broken data: a parent attached to its own child) are cut here; a guard of the stack, far beyond any real chain.
inline constexpr int kMaxAttachmentDepth = 1024;

// Where an attachment puts its entity, given where the parent (or its bone) is.
inline Transform attachedTransform(const Transform& parent, const Attachment& a, const Transform& own) {
    Transform t = own;
    t.position = parent.position + rotate(parent.rotation, a.localPosition);
    t.rotation = normalize(parent.rotation * a.localRotation);
    return t;
}
// The attachment that keeps `child` where it is now relative to `parent`.
inline void attachKeepingPlace(Attachment& a, const Transform& parent, const Transform& child) {
    const Quat inv = conjugate(normalize(parent.rotation));
    a.localPosition = rotate(inv, child.position - parent.position);
    a.localRotation = normalize(inv * child.rotation);
}

// The default half size of the world for positions on the wire: +/- 16 km, 24 bits per axis (~2 mm).
inline constexpr float kWorldExtent = 16384.0f;
// How Transform::position is sent: within +/- range m of the origin, in steps of at most `precision` m (Project Settings
// > Network > World size, Position precision). A smaller world or coarser steps cost fewer bits. Everyone who talks
// to each other must use the same (it is part of the schema hash).
struct PositionEncoding {
    float range = kWorldExtent;
    float precision = 0.002f;
    int bits() const;  // per axis: 24 by default, at most 48
};

// Registers the core components (Transform, Name, Attachment). Packages add theirs.
void registerBuiltins(ComponentRegistry& registry, const PositionEncoding& positions = {});

class World;
// Writes the Transform of every attached entity from its parent's (parents first; bones are not
// used here). Servers run it after the simulation, the editor every frame.
void updateAttachments(World& world);
// The entities attached directly to `parent` (by entity id).
std::vector<EntityId> attachedTo(const World& world, EntityId parent);

// Where a bone of an entity's skeleton is posed now, in the entity's model space (before its
// Transform): Attachment::bone on clients. Package me.animation installs it while it is loaded.
using AttachmentBoneLocator = bool (*)(const World& world, EntityId entity, const char* bone, Vec3& position, Quat& rotation);
void setAttachmentBoneLocator(AttachmentBoneLocator locator);
AttachmentBoneLocator attachmentBoneLocator();

}  // namespace me
