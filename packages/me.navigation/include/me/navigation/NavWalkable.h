#pragma once
// Baked navigation meshes as the core's WalkableGround (me/world/WalkableGround.h), for packages that place something where
// characters can walk.
#include <memory>
#include <vector>

#include "me/navigation/NavMesh.h"
#include "me/world/WalkableGround.h"

namespace me::nav {

// One for every agent type of the set that has a mesh, the tallest first. They keep the set.
std::vector<std::shared_ptr<const WalkableGround>> walkableGrounds(std::shared_ptr<const NavMeshSet> set);

}  // namespace me::nav
