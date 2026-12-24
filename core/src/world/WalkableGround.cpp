#include "me/world/WalkableGround.h"

#include <utility>

namespace me {

namespace {
WalkableGroundSource g_source;  // main thread
}

void setWalkableGroundSource(WalkableGroundSource source) { g_source = std::move(source); }
const WalkableGroundSource& walkableGroundSource() { return g_source; }

}  // namespace me
