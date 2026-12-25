#pragma once
// The light of a prefab that was baked on its own, where it stands (docs/design/generated-light.md): its bake says what each of
// its probes gets of light from far away, and the probes around it say how much light comes from far away at that place. A house
// in a cave gets the light of the cave through its windows, the same house on a hill that of the sky. No GPU, any thread.
#include <memory>
#include <vector>

#include "me/render/ProbeGrid.h"

namespace me::lightprobes {

/// The light at places in the world, as light from far away: made from probes (which know a share of the sky and all lamps).
class PlaceLight {
public:
    /// `around`: the volumes to ask, without the prefab's own. `center`, `radius`: only what is near this place is worked out.
    /// `axes`: of the prefab. Up is their y, and toSun counts along them.
    PlaceLight(const std::vector<render::ProbeVolume>& around, const render::DistantLight& day, const WorldPosition& center, float radius, const Quat& axes);
    /// Some of the volumes know something there.
    bool any() const { return any_; }
    /// `way`: where the light from the sides reaches the place from, along `axes` (0: from all sides alike), at most of length 1.
    render::DistantLight at(const WorldPosition& place, Vec3 way = {}) const;

private:
    Vec3 open(Vec3 normal) const;  // what a surface gets under the bare sky
    bool ask(const WorldPosition& place, Vec3 way, render::DistantLight& out) const;
    render::DistantLight day_, usual_;  // usual_: where the probes know nothing (a cellar)
    Vec3 axes_[6], bare_[6];            // the ways light comes from (up, down, four sides), and what faces them under the bare sky
    Quat turned_;
    std::vector<render::ProbeVolume> lit_, white_, lamps_;  // in the light of the day; under a white sky; without any
    bool any_ = false;
};

/// The same grid in the light of its place: tiles that follow the day get light of their own and need no other any more.
/// Null: some of its tiles are not in memory yet.
std::shared_ptr<const render::ProbeGrid> lightPrefab(const render::ProbeVolume& prefab, const PlaceLight& place);

}  // namespace me::lightprobes
