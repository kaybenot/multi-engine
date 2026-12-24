#pragma once
// Where characters can walk in the edited scene, for packages that place something there (acoustic probes). The package
// that knows it (me.navigation: its editor part, from the baked navigation meshes) sets the source; whoever needs it asks.
// Neither knows the other.
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

// The ground of one kind of character. Must not change once handed out; one thread at a time may use it.
class WalkableGround {
public:
    struct Portal {
        uint64_t to = 0;  // the polygon on its other side
        Vec3 middle;      // of the edge (or the part of it) both share
    };
    struct Polygon {  // convex seen from above
        uint64_t id = 0;
        std::vector<Vec3> corners;
        std::vector<Portal> portals;
    };
    virtual ~WalkableGround() = default;
    // How tall that character is: so much room there is above the ground (m).
    virtual float height() const = 0;
    // Every polygon that may reach into the box (world space).
    virtual void polygons(Vec3 min, Vec3 max, std::vector<Polygon>& out) const = 0;
    // The ground at (at.x, at.z) of a polygon. False: that is outside of it.
    virtual bool heightAt(uint64_t polygon, Vec3 at, float& y) const = 0;
    // One can walk from a point of the polygon straight to another point on the ground: no wall and no edge in between.
    virtual bool straight(uint64_t polygon, Vec3 from, Vec3 to) const = 0;
};

struct WalkableGrounds {
    std::vector<std::shared_ptr<const WalkableGround>> grounds;  // empty: nothing is baked yet
    bool outOfDate = false;                                      // the scene changed since
};

// Of the scene open in the editor. Main thread, quick (what is handed out may be read on another one).
using WalkableGroundSource = std::function<WalkableGrounds()>;
ME_EXPORT void setWalkableGroundSource(WalkableGroundSource source);  // {}: there is none (any more)
ME_EXPORT const WalkableGroundSource& walkableGroundSource();         // empty: nobody knows the ground

}  // namespace me
