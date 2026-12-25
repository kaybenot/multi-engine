#pragma once
// Ground made of several pieces: meshes whose Collider says that the ground goes on past their border (Collider.seamless) and
// the terrains of a map. Jolt smooths the edges between triangles of one shape; the border of a shape is a real edge to it,
// so a fast wheel hits the seam of two level pieces like a curb. docs/design/ground-seams.md
// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <unordered_set>

#include "me/core/Types.h"
#include "me/physics/CollisionMesh.h"

namespace me::physics {

// The triangles of a collision file for Jolt. Vertices at the same place are made one (importers split them where the
// normal or the UV changes, which made real edges of flat ones), and every triangle knows which of its edges and corners
// are on the border of the mesh (in its material index, which nothing else uses).
JPH::MeshShapeSettings meshSettings(const CollisionMesh& mesh);

// The user data of a terrain's shape: its samples a side (Jolt rounds them up to whole blocks).
inline constexpr uint64_t kTerrainShape = uint64_t{1} << 32;

// Lets what touches the border of a piece of ground collide with it as if the surface went on. Asked from the simulation's
// threads; the set is changed only between steps.
class GroundSeams {
public:
    explicit GroundSeams(JPH::PhysicsSystem& system);
    GroundSeams(const GroundSeams&) = delete;
    GroundSeams& operator=(const GroundSeams&) = delete;

    void clear() { meshes_.clear(); }
    void add(EntityId collider) { meshes_.insert(collider); }  // the entity with the Collider (a body of its own or a part)

    // Whether a contact is only the border of the piece of ground that a walking character comes to: it walks on over it.
    // (Characters look for the ground on their own, not in the simulation's step.)
    bool walksOver(const JPH::CharacterVirtual& character, const JPH::CharacterContact& contact) const;

private:
    JPH::PhysicsSystem& system_;
    std::unordered_set<EntityId> meshes_;
};

}  // namespace me::physics
