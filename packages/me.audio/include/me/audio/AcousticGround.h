#pragma once
// Acoustic probes along the navigation mesh (AcousticProbes with kAcousticProbesNavigation): where a character can walk is
// where a listener can be, and every way it can take is one sound can take.
#include <functional>
#include <memory>
#include <vector>

#include "me/audio/Spatializer.h"
#include "me/world/WalkableGround.h"

namespace me::audio {

// Probes over the ground inside the volume, `volume.spacing` apart on open ground, `volume.height` above it (lower where
// only smaller characters fit), so that
//   - from every place on the ground some probe is reached in a straight line, nearer than it is used (its radius),
//   - probes that reach each other in a straight line lead everywhere one can walk to: around corners, through doors.
// Empty: there is no ground in the volume, or `cancelled` said so. Any thread.
std::vector<AcousticProbePoint> acousticProbesOnGround(const std::vector<std::shared_ptr<const WalkableGround>>& grounds, const AcousticProbeVolume& volume,
                                                       const std::function<bool()>& cancelled = {});

}  // namespace me::audio
