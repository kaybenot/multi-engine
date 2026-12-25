#pragma once
// Plants in a bake of the scene's light (me/rendering/BakeGeometry.h).
#include "me/rendering/BakeGeometry.h"

namespace me {
void vegetationBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out);
}
