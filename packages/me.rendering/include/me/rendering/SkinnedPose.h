#pragma once
// How a skinned mesh is posed this frame. The renderer (me.render.universal) knows nothing about
// animation: it asks the pose source for a palette of bone matrices per entity and deforms the
// mesh with them on the GPU. Package me.animation installs the source; without one (or for an
// entity it does not pose) a skinned mesh is drawn in its bind pose, like a static mesh.
#include <cstdint>
#include <vector>

#include "me/core/Types.h"
#include "me/world/World.h"

namespace me {

struct SkinPose {
    // boneCount matrices, 12 floats each: the rows of a 3x4 matrix (model space x inverse bind),
    // the order of the mesh's skeleton. Valid until the world changes or the next frame.
    const float* matrices = nullptr;
    uint32_t boneCount = 0;
    // Model-space bounds of the posed mesh (before the entity's Transform).
    Vec3 boundsMin, boundsMax;
};

struct PosedCapsule {
    WorldPosition a, b;
    float radius = 0.0f;
};

class SkinPoseSource {
public:
    virtual ~SkinPoseSource() = default;
    // The pose of an entity's skinned Model in this world, false = none (bind pose).
    virtual bool pose(const World& world, EntityId entity, SkinPose& out) const = 0;
    // The body of a posed entity as capsules along its bones, in the world: what cloth it wears lies on. False = none.
    virtual bool capsules(const World& /*world*/, EntityId /*entity*/, std::vector<PosedCapsule>& /*out*/) const { return false; }
};

// The process-wide pose source (nullptr = none). Set by me.animation while it is loaded.
SkinPoseSource* skinPoseSource();
void setSkinPoseSource(SkinPoseSource* source);

}  // namespace me
