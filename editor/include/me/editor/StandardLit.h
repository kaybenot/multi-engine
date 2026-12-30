#pragma once
// Standard Lit: the engine's lit shader as a shader graph with properties (_BaseMap, _BaseColor, _NormalMap,
// _NormalStrength, _OrmMap, _Metallic, _Smoothness, _OcclusionStrength, _EmissionMap, _EmissionColor). Materials of
// imported models use it, and materials made without a shader of their own. It is a file of the project
// (Assets/Shaders/Standard Lit.shadergraph) with a fixed id, so materials of every project point at it the same way;
// editing it changes all of them. Maps and how they are packed: docs/design/material-maps.md.
#include <cstdint>
#include <optional>
#include <string>

namespace me {
class AssetDatabase;
struct MaterialFile;
enum class SurfaceType : uint8_t;
}  // namespace me

namespace me::editor {

inline constexpr uint64_t kStandardLitId = 0x5a17d1a700000001ull;

// Writes the graph into the project when it is missing, and replaces one written by an earlier engine that nobody edited.
// `created` (may be null) is set to true when it wrote something: the assets need a refresh.
bool ensureStandardLit(AssetDatabase& assets, std::string* error, bool* created = nullptr);

// Its siblings for the material types (docs/design/material-types.md): the same properties and those of the type, so a
// material keeps its maps when its type changes. In a project from the first material of the type on
// (Assets/Shaders/Standard Skin.shadergraph, ...). Standard = Standard Lit itself.
// `assets`: the project, because Standard Skin has another id where a Layered Lit of an engine up to 0.11.0 has its own.
uint64_t surfaceGraphId(const AssetDatabase& assets, SurfaceType type);
std::optional<SurfaceType> surfaceTypeOfGraph(const AssetDatabase& assets, uint64_t graph);  // none: not one of them
bool ensureSurfaceGraph(AssetDatabase& assets, SurfaceType type, std::string* error, bool* created = nullptr);
// Standard Relief: Standard Lit with a relief from a height map (_HeightMap, _ReliefDepth in m, _Silhouettes, _CutEdges, _Edges,
// _ReliefShadows; docs/design/parallax-relief.md), Assets/Shaders/Standard Relief.shadergraph from its first material on.
inline constexpr uint64_t kStandardReliefId = 0x5a17d1a700000080ull;
inline constexpr const char* kStandardReliefName = "Standard Relief";
bool ensureReliefGraph(AssetDatabase& assets, std::string* error, bool* created = nullptr);
const char* surfaceTypeName(SurfaceType type);  // translated
const char* surfaceTypeHint(SurfaceType type);
const char* surfaceTypeId(SurfaceType type);    // "standard", "skin", "leaves", "clearCoat", "cloth", "glass": in files and tools

// Engines up to 0.11.0 gave Standard Skin and Layered Lit (package me.shadergraph) the same id, so the one that came second
// into a project was never written and its materials got the other's shader. Whichever graph has the id in a project keeps it,
// because that project's materials point at it; the other one gets an id of its own.
inline constexpr uint64_t kStandardSkinId = kStandardLitId + 1;
bool layeredLitHasSkinId(const AssetDatabase& assets);

// A Standard Lit material whose maps were just set: the values that would hide them (no metal, an emission of black) become
// the ones that show a map as it is, unless the material already has values of its own.
void setValuesForMaps(MaterialFile& material);
// The other way round, when a map was taken off: what setValuesForMaps() set is the graph's default again.
void resetValuesForMap(MaterialFile& material, const std::string& map);

}  // namespace me::editor
