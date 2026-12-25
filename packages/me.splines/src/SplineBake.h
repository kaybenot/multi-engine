#pragma once
// What stands and is bent along curves in a bake of the scene's light (me/rendering/BakeGeometry.h).
#include "me/rendering/BakeGeometry.h"

namespace me {
void splineBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out);
}
