#pragma once
// Grounds that change while the game runs. A package that keeps changed copies of height fields (me.terrain) registers
// itself here; the physics package makes the collision of such a ground from the file of the original and then takes over
// what changed. Neither knows the other.
#include <cstdint>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Types.h"

namespace me {

struct LiveHeightField {
    uint64_t original = 0;   // whose collision file it started from
    uint64_t version = 0;   // another number: something changed
    float minHeight = 0.0f, maxHeight = 0.0f;  // at least the range of its heights now
};

// Samples of a height field, row major; kHeightFieldHole where there is no ground.
struct HeightFieldPatch {
    uint32_t x = 0, z = 0, width = 0, height = 0;  // nothing changed: width 0
    std::vector<float> heights;
};

// Called at a sync of a physics world, by queries that load a ground and by work in the background: any thread.
class LiveHeightFields {
public:
    virtual ~LiveHeightFields() = default;
    // False: the asset is no changed ground (the usual case: has to be quick).
    virtual bool find(uint64_t asset, LiveHeightField& out) const = 0;
    // What changed after `since` (0: everything that differs from the original), in a rectangle whose corner and size are
    // multiples of `align` (samples beyond the ground: holes).
    virtual void changes(uint64_t asset, uint64_t since, uint32_t align, HeightFieldPatch& out) const = 0;
    // The heights now in the rectangle out.x, z, width, height (filled in by the caller; samples beyond the ground: holes).
    // False: the asset is no changed ground (any more).
    virtual bool read(uint64_t asset, HeightFieldPatch& out) const = 0;
    // Whether anything in the rectangle was ever changed. Quick, and may say yes for samples right next to it.
    virtual bool touched(uint64_t asset, uint32_t x, uint32_t z, uint32_t width, uint32_t height) const = 0;
};

ME_EXPORT void setLiveHeightFields(const LiveHeightFields* fields);  // nullptr: there are none (any more)
ME_EXPORT const LiveHeightFields* liveHeightFields();

}  // namespace me
