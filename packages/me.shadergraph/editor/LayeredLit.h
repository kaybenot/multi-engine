#pragma once
// Layered Lit: the engine's lit shader for surfaces blended from up to five sets of textures, a base and four layers
// with a weight per vertex (MeshData.Layers in C#, or painted vertex colors). A shader graph like Standard Lit: a file
// of the project (Assets/Shaders/Layered Lit.shadergraph) with a fixed id, which a game may change or copy.
// docs/design/layered-surfaces.md
#include <cstdint>
#include <string>

#include "Graph.h"

namespace me {
class AssetDatabase;
}

namespace me::shadergraph {

// Its id in projects that got it from 0.11.1 on. Earlier ones keep the id they have (editor::layeredLitHasSkinId): layeredLitId().
inline constexpr uint64_t kLayeredLitId = 0x5a17d1a700000100ull;
inline constexpr const char* kLayeredLitName = "Layered Lit";

// The base has the names of Standard Lit's properties (_BaseMap, _OrmMap, ...); layers 1 to 4 have their number after them
// (_BaseMap1, ...).
Graph makeLayeredLitGraph();

uint64_t layeredLitId(const AssetDatabase& assets);  // the one materials of this project point at

// Writes the graph into the project when it is missing. `created` (may be null) is set to true when it wrote something: the
// assets need a refresh.
bool ensureLayeredLit(AssetDatabase& assets, std::string* error, bool* created = nullptr);

}  // namespace me::shadergraph
