#pragma once
// The scene a map's light is baked in, from its world, and where the results are kept (docs/design/light-baking.md).
// Everything that bakes light uses it, so lightmaps, light probes and reflection probes see the same map.
//
//   BakeScene scene;
//   collectBakeScene(world, {.origin = center}, scene, &error);   // the thread that owns the world
//   buildRayScene(scene.desc, {.trees = tracer->needsTrees()}, data, &error);   // any thread
//
// The light a TraceJob finds in it is in the renderer's units: nits a white surface shows (irradiance / pi).
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "me/core/Export.h"
#include "me/raytracing/RaySceneData.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/World.h"

namespace me {
struct MapDefinition;
class AssetDatabase;
}  // namespace me

namespace me::lightbaking {

struct BakeSceneSettings {
    WorldPosition origin;      // positions in the scene count from here (they are floats): a point near what is baked
    float range = 0.0f;        // m around the origin, on the ground; objects farther away are left out (0: the whole world)
    float groundCell = 2.0f;   // m: the size of a terrain's triangles in the bake (never finer than the terrain itself)
    /// The light of the sky by direction, in nits. Empty: the world's AmbientLight (its three colors).
    std::optional<raytracing::RaySky> sky;
};

struct BakeScene {
    /// Meshes keep the vertices and triangles of their MeshData, in its order.
    raytracing::RaySceneDesc desc;
    WorldPosition origin;
    std::vector<EntityId> entities;      // per desc.instances: whose it is
    std::vector<LightBakingRole> roles;  // per desc.instances: what the bake does with it
    /// Per desc.instances: the model file or built-in mesh it shows (0: geometry of a package, a terrain).
    std::vector<uint64_t> meshes;
    std::vector<EntityId> lightEntities;  // per desc.lights: whose it is
    std::vector<std::string> notes;       // what could not be used, for the person who bakes
};

/// Everything a bake sees: static entities whose LightBaking does not exclude them (models, Foliage), terrains and what other
/// packages add (static without the marker), and the lights by their mode. Live: left out. Mixed: only what surfaces reflect
/// of it. Baked: all of it. Files that are not in memory are read before it returns. False: the world has no transforms at all.
bool collectBakeScene(const World& world, const BakeSceneSettings& settings, BakeScene& out, std::string* error = nullptr);

/// A probe's result as the light an object brings along (DrawItem::light).
render::SurfaceLight surfaceLight(const raytracing::TraceResult& probe);

/// Bakes lie next to the map, as its navigation meshes do: Assets/Maps/Overworld.light/ (a map without a .map file: next to
/// its first scene). Each kind has a folder of its own in it: probes/, lightmaps/, reflections/.
inline constexpr const char* kLightFolderExtension = ".light";
std::filesystem::path lightFolder(const MapDefinition& map, const AssetDatabase& assets);  // empty: neither is known
std::filesystem::path lightFolderOf(const std::filesystem::path& file);

}  // namespace me::lightbaking
