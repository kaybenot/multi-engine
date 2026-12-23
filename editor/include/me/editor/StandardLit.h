#pragma once
// Standard Lit: the engine's lit shader as a shader graph with properties (_BaseMap, _BaseColor, _NormalMap,
// _Metallic, _Smoothness, _EmissionColor). Materials of imported models use it, and materials made without a
// shader of their own. It is a file of the project (Assets/Shaders/Standard Lit.shadergraph) with a fixed id, so
// materials of every project point at it the same way; editing it changes all of them.
#include <cstdint>
#include <string>

namespace me {
class AssetDatabase;
}

namespace me::editor {

inline constexpr uint64_t kStandardLitId = 0x5a17d1a700000001ull;

// Writes the graph into the project when it is missing. `created` (may be null) is set to true when it did: the
// assets need a refresh.
bool ensureStandardLit(AssetDatabase& assets, std::string* error, bool* created = nullptr);

}  // namespace me::editor
