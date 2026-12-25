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
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/core/Export.h"
#include "me/raytracing/RaySceneData.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/BakeGeometry.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/World.h"

namespace me {
struct MapDefinition;
class AssetDatabase;
}  // namespace me

namespace me::lightbaking {

class BakeSceneCache;

/// A box in the world, placed and turned.
struct BakeBox {
    WorldPosition center;
    Quat rotation;
    Vec3 half;
    /// All of these eight corners (from `origin`) are in it.
    bool holds(const WorldPosition& origin, const Vec3 (&corners)[8]) const;
};

struct BakeSceneSettings {
    WorldPosition origin;      // positions in the scene count from here (they are floats): a point near what is baked
    float range = 0.0f;        // m around the origin, on the ground; objects farther away are left out (0: the whole world)
    float groundCell = 2.0f;   // m: the size of a terrain's triangles in the bake (never finer than the terrain itself)
    /// The light of the sky by direction, in nits. Empty: the world's AmbientLight (its three colors).
    std::optional<raytracing::RaySky> sky;
    /// Models that lie entirely in one of these boxes are left out: a prefab whose light was baked apart.
    std::vector<BakeBox> without;
    /// Only what lies entirely in this box, and nothing of the landscape (terrains, what grows on them): a prefab on its own.
    std::optional<BakeBox> only;

    /// For a running game (LiveScene.h). Nothing is waited for: what is not in memory is loaded in the background and left out
    /// meanwhile (BakeScene::missing). The slow part is put off to finishBakeScene(), which any thread may call, and meshes stay in
    /// the cache for the next scene. Lamps that are not Live give what surfaces reflect of them, Baked ones too (they are drawn);
    /// the sun is left out.
    BakeSceneCache* cache = nullptr;
    /// m a mesh may be off: simplified copies of models are used up to that (with a cache only).
    float detail = 0.0f;
};

struct BakeScene {
    /// Meshes keep the vertices and triangles of their MeshData, in its order.
    raytracing::RaySceneDesc desc;
    WorldPosition origin;
    std::vector<EntityId> entities;      // per desc.instances: whose it is
    std::vector<LightBakingRole> roles;  // per desc.instances: what the bake does with it
    /// Per desc.instances: the model file or built-in mesh its Model shows (0: geometry of a package: terrains, plants, things along curves).
    std::vector<uint64_t> meshes;
    std::vector<EntityId> lightEntities;  // per desc.lights: whose it is
    std::vector<std::string> notes;       // what could not be used, for the person who bakes
    /// Per desc.instances: grows out of everything but the place that decides what it looks like to light. The same number: the same.
    std::vector<uint64_t> stamps;
    bool missing = false;                 // something was not in memory yet: worth another try

    /// What finishBakeScene() has still to do.
    struct Pending {
        uint32_t mesh = 0;        // of desc.meshes
        uint64_t key = 0;         // of the cache
        float detail = 0.0f;      // m, in the mesh's own size
        std::shared_ptr<const MeshData> data;
        std::function<void(BakeGeometry&)> make;
        uint32_t texture = raytracing::kNoTexture, material = 0;  // for its picture (geometry of a package)
    };
    std::vector<Pending> pending;
    struct PendingColor {  // a material that takes the average color of a mesh's part
        uint32_t material = 0, mesh = 0, part = 0;
    };
    std::vector<PendingColor> colors;
};

/// The meshes of a game's scenes, prepared for tracing. For one LiveScene: used by one thread at a time.
class BakeSceneCache {
public:
    explicit BakeSceneCache(bool trees) : trees_(trees) {}
    struct Entry {
        std::shared_ptr<const raytracing::PreparedMesh> mesh;  // none: it cannot be used
        std::vector<Vec3> partColor;                           // linear
        std::shared_ptr<const raytracing::RayTexture> picture;
        uint64_t lastUsed = 0;
    };
    bool has(uint64_t key) const { return entries_.contains(key); }
    const Entry* find(uint64_t key) const;
    uint64_t bytes() const;
    size_t size() const { return entries_.size(); }
    /// What the thread that collects remembers of a model, so that it need not be in memory for every scene.
    struct Known {
        uint64_t revision = 0;              // of a mesh made in code (RuntimeMeshes)
        uint64_t version = 0, content = 0;  // of a file: the last load that was looked at, and a number made of what was in it
        Vec3 min, max;
        float radius = 0.0f;                // m from its origin
        std::vector<uint64_t> materials;    // per part; none: it has no parts
    };
    std::unordered_map<uint64_t, Known> known;  // by mesh id
    std::unordered_map<uint64_t, std::pair<uint64_t, raytracing::RayTexture>> pictures;  // small copies of textures by id, with the version they are of

private:
    friend void finishBakeScene(BakeScene& scene, BakeSceneCache& cache);
    bool trees_;
    uint64_t scene_ = 0;
    std::unordered_map<uint64_t, Entry> entries_;
};
/// Prepares the meshes a scene collected with a cache still lacks, and drops from the cache what its last two scenes did not use.
/// Nothing may collect with the same cache meanwhile.
void finishBakeScene(BakeScene& scene, BakeSceneCache& cache);

/// Everything a bake sees: static entities whose LightBaking does not exclude them (models, Foliage, plants placed on them, what
/// stands or is bent along their curves), terrains with their plants (static without the marker), and the lights by their mode. Live: left out. Mixed: only what surfaces reflect
/// of it. Baked: all of it. Files that are not in memory are read before it returns. False: the world has no transforms at all.
bool collectBakeScene(const World& world, const BakeSceneSettings& settings, BakeScene& out, std::string* error = nullptr);

/// What a bake does with geometry of a package: by its entity's Static marker and LightBaking.
LightBakingRole geometryRole(const World& world, const BakeGeometry& geometry);

/// Only its lights and sky (desc.lights, lightEntities, desc.sky), added to `out`.
void collectBakeLights(const World& world, const BakeSceneSettings& settings, BakeScene& out);

/// A probe's result as the light an object brings along (DrawItem::light).
render::SurfaceLight surfaceLight(const raytracing::TraceResult& probe);

/// Bakes lie next to the map, as its navigation meshes do: Assets/Maps/Overworld.light/ (a map without a .map file: next to
/// its first scene). Each kind has a folder of its own in it: probes/, lightmaps/, reflections/.
inline constexpr const char* kLightFolderExtension = ".light";
std::filesystem::path lightFolder(const MapDefinition& map, const AssetDatabase& assets);  // empty: neither is known
std::filesystem::path lightFolderOf(const std::filesystem::path& file);

}  // namespace me::lightbaking
