// The registry of terrain generators (TerrainGenerator.h).
#include <algorithm>

#include "me/terrain/TerrainGenerator.h"

namespace me {

TerrainGenerators& TerrainGenerators::instance() {
    static TerrainGenerators generators;
    return generators;
}

void TerrainGenerators::add(TerrainGenerator* generator) {
    if (generator && std::find(generators_.begin(), generators_.end(), generator) == generators_.end()) generators_.push_back(generator);
}

void TerrainGenerators::remove(TerrainGenerator* generator) { generators_.erase(std::remove(generators_.begin(), generators_.end(), generator), generators_.end()); }

TerrainGenerator* TerrainGenerators::find(std::string_view type) const {
    // the one added last: a generator's editor adds its own, which knows what is open and not saved yet
    for (auto g = generators_.rbegin(); g != generators_.rend(); ++g)
        if (type == (*g)->type()) return *g;
    return nullptr;
}

}  // namespace me
