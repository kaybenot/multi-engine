#pragma once
// The work of the components of me.splines without a world: where objects along a curve stand, a mesh bent along one,
// where a follower is. Everything is in the space of the curve (SplineCurve: the entity's, scaled).
#include <cstdint>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/physics/StaticColliders.h"
#include "me/splines/SplineToolComponents.h"
#include "me/world/Spline.h"

namespace me {

class World;

struct SplineObject {
    Vec3 position;
    Quat rotation;
    float scale = 1.0f;
};
// Where every object stands. The same numbers give the same objects everywhere.
std::vector<SplineObject> objectsAlong(const SplineCurve& curve, const SplineObjects& settings);

// The pieces of a SplineMesh: how many, and where they are.
struct SplinePieces {
    uint32_t count = 0;
    float start = 0.0f, length = 0.0f;  // m: of the first one; of each on the curve
};
// `modelLength`: how long the model is along its axis.
SplinePieces piecesAlong(const SplineCurve& curve, const SplineMesh& settings, float modelLength);

// A part of a bent mesh, small enough to be left out when it is not in view. Its vertices are relative to `origin`.
struct BentMesh {
    Vec3 origin;
    MeshData mesh;
};
// The model repeated along the curve, materials, simplified copies and all. Empty: nothing to bend.
std::vector<BentMesh> bendAlong(const SplineCurve& curve, const SplineMesh& settings, const MeshData& model);
// How long a model is along an axis (SplineMesh::axis).
float lengthAlong(const MeshData& model, uint32_t axis);

// What is bumped into, in the curve's space.
std::vector<StaticCapsule> collidersAlong(const SplineCurve& curve, const SplineObjects& settings);
std::vector<StaticCapsule> collidersAlong(const SplineCurve& curve, const SplineMesh& settings);

// Where a follower is after `settings.time` seconds: meters from the start of the curve.
float followedDistance(const SplineCurve& curve, const SplineFollow& settings);
// The same as a place in the world. `rotation`: its own, kept with SplineAlign::Keep.
void followedPlace(const PlacedSpline& spline, const SplineFollow& settings, WorldPosition& position, Quat& rotation);

// The entity whose curve a component goes along: the named one, or its own.
inline EntityId splineOf(EntityId named, EntityId own) { return named != kInvalidEntity ? named : own; }

}  // namespace me
