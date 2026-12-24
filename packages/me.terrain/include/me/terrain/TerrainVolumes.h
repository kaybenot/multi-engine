#pragma once
// Terrain Volumes at work (TerrainComponents.h): what a volume does to the heights and the paint
// of the terrains under it. composeTerrain() rebuilds the final data of a rectangle from the base
// data and every volume over it (in priority order); the editor calls it whenever the base data
// or a volume changes, only for the part that changed. stampVolume() bakes one shape into the
// base data (the Stamp brush). With a material whose rules read masks, composing also bakes those
// rules into the final paint (bakeMaskRules).
//
// Shapes with embankments (plateau, ramp, road, river) never make the ground steeper than the
// volume's `slope` between their top and the terrain around: what is outside them is clamped to
// a cone of that angle around their edge (Set: cut and fill, Raise: fill only, Lower: cut only),
// with a soft toe `falloff` meters wide. Keep `slope` under the characters' maxSlope and every
// embankment is walkable.
#include <cstdint>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/world/Spline.h"
#include "me/world/World.h"

namespace me {

// A volume where it is in the world.
struct PlacedVolume {
    TerrainVolume volume;
    Vec3 position;     // world (the Transform's)
    float yaw = 0.0f;  // radians
    uint64_t id = 0;   // the entity (same priority: lower id first)
    SplineShape path;  // road / river: the curve it follows, in world space. No points: the volume's own (old scenes)
};
// The volume of an entity with the curve it follows. False: the entity has no volume or no Transform.
ME_EXPORT bool placeVolume(const World& world, EntityId entity, PlacedVolume& out);
// The curve a road or river follows, in world space.
ME_EXPORT SplineShape volumePath(const PlacedVolume& volume);
// The entity whose Spline it is; kInvalidEntity: the volume has its points itself (old scenes).
ME_EXPORT EntityId volumeSplineEntity(const World& world, EntityId entity);

// World x / z the volume can change, embankments included: they may have to reach from the
// shape's own heights down / up to anywhere between groundMin and groundMax (world y).
struct VolumeBounds {
    float minX = 0, minZ = 0, maxX = 0, maxZ = 0;
    bool overlaps(const VolumeBounds& o) const { return minX <= o.maxX && maxX >= o.minX && minZ <= o.maxZ && maxZ >= o.minZ; }
};
ME_EXPORT VolumeBounds volumeBounds(const PlacedVolume& v, float groundMin, float groundMax);
// The samples of a terrain at `origin` inside world bounds (empty when they miss it).
ME_EXPORT TerrainRect samplesIn(const TerrainData& data, Vec3 origin, const VolumeBounds& bounds);

// Priority, then id.
ME_EXPORT void sortVolumes(std::vector<PlacedVolume>& volumes);

// Final = base + volumes in `samples` (and the paint over it), then the material's mask rules
// baked in (material: nullptr or one without mask rules: none); calls data.finalChanged().
// `volumes` sorted (sortVolumes). Without base data (a terrain loaded for the game) nothing happens.
ME_EXPORT void composeTerrain(TerrainData& data, Vec3 origin, const std::vector<PlacedVolume>& volumes, TerrainRect samples,
                              const TerrainMaterial* material = nullptr);

// Where a layer whose rule reads a mask shows, the whole layer stack (rules with the terrain's
// masks, the final paint over them) is written into the final paint texels: the renderer and the
// game then see it as painted. Elsewhere the final paint stays as it is. `texels`: paint texels.
ME_EXPORT void bakeMaskRules(TerrainData& data, Vec3 origin, const TerrainMaterial& material, const TerrainRect& texels);

// Bakes a volume's shape into the base heights and paint (`opacity` 0..1). Returns the samples changed.
ME_EXPORT TerrainRect stampVolume(TerrainData& data, Vec3 origin, const PlacedVolume& volume, float opacity);

// Road / river: the spline through the points in world space, a point every `spacing` meters.
ME_EXPORT std::vector<Vec3> volumeSpline(const PlacedVolume& volume, float spacing);
// The outline of the footprint in world x / z (y = the volume's height), for drawing.
ME_EXPORT std::vector<Vec3> volumeOutline(const PlacedVolume& volume, int segments = 48);
// Ramp: its steepest grade in degrees; road / river: the steepest part of the spline.
ME_EXPORT float volumeGrade(const PlacedVolume& volume);

}  // namespace me
