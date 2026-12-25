#include "me/rendering/BakeGeometry.h"

#include <algorithm>

namespace me {
namespace {
std::vector<BakeGeometrySource>& sources() {
    static std::vector<BakeGeometrySource> all;
    return all;
}
}  // namespace

void addBakeGeometrySource(BakeGeometrySource source) {
    if (source && std::find(sources().begin(), sources().end(), source) == sources().end()) sources().push_back(source);
}
void removeBakeGeometrySource(BakeGeometrySource source) { std::erase(sources(), source); }
void collectBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    for (const BakeGeometrySource s : sources()) s(world, region, out);
}

}  // namespace me
