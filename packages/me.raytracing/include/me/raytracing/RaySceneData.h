#pragma once
// What rays are traced through, on the CPU: meshes, their instances, materials, lights and the sky (RaySceneDesc), and what
// the GPU reads of it (RaySceneData). Making the second from the first takes time in a big scene (trees over every triangle),
// needs no GPU and may run on any thread; RayScene (RayTracer.h) then uploads it a part at a time.
//
//   RaySceneDesc desc;
//   desc.materials.push_back({.baseColor = {0.8f, 0.1f, 0.1f}});
//   desc.meshes.push_back({.positions = ..., .indices = ...});
//   desc.instances.push_back({.mesh = 0, .objectToWorld = Mat4::identity(), .materials = {0}});
//   desc.lights.push_back(...);
//   RaySceneData data;
//   if (!buildRayScene(desc, {}, data, &error)) ...
//
// Positions are floats: in a big world the caller counts them from a point near what it bakes.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/raytracing/WideBvh.h"

namespace me::raytracing {

struct PreparedMesh;

struct RayMesh {
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;            // for shading; empty: the triangles' own
    std::vector<float> uvs;               // two per vertex; empty: 0, 0
    std::vector<uint32_t> indices;        // three per triangle, counter-clockwise from its front
    std::vector<uint32_t> materialSlots;  // per triangle: which of the instance's materials; empty: the first
    /// Prepared before (prepareMesh): everything above is not read. A scene that is made again and again, as in a running
    /// game, prepares only the meshes that are new.
    std::shared_ptr<const PreparedMesh> prepared;
};

/// An image materials take their colors from: RGBA8, colors in sRGB, repeated outside 0..1.
struct RayTexture {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
};
inline constexpr uint32_t kNoTexture = UINT32_MAX;

/// What light does at a surface. Diffuse light only: a metal's color counts like a painted one's, so that no light is lost.
struct RayMaterial {
    Vec3 baseColor{1, 1, 1};                // linear; times the texture
    uint32_t baseTexture = kNoTexture;      // RaySceneDesc::textures
    Vec3 emission{};                        // linear radiance, in the units of the lights' intensity; times the texture
    uint32_t emissionTexture = kNoTexture;
    enum class Alpha : uint8_t {
        Opaque,
        Clip,      ///< rays pass where the texture's alpha is below alphaCutoff (leaves, fences)
        Coverage,  ///< alpha is the share of the light that is stopped (glass, thin cloth)
    };
    Alpha alpha = Alpha::Opaque;
    float alphaCutoff = 0.5f;
    float opacity = 1.0f;   // times the texture's alpha
    bool twoSided = false;  // else light that meets its back is lost: the inside of a wall is dark
};

struct RayInstance {
    uint32_t mesh = 0;
    Mat4 objectToWorld = Mat4::identity();
    std::vector<uint32_t> materials;  // per slot of the mesh; a slot without one takes the last (none at all: white)
    /// False: it lets the light of lamps, the sun and glowing surfaces through (a lantern's glass around its lamp). It still
    /// reflects light and is seen.
    bool castsShadows = true;
};

/// A lamp or the sun, with the falloff the renderer gives it (shaders/lib/me_lighting.slang).
struct RayLight {
    enum class Type : uint8_t { Point, Spot, Rect, Disc, Directional };
    Type type = Type::Point;
    Vec3 position{};
    Vec3 direction{0, -1, 0};  // where it shines
    Vec3 color{1, 1, 1};       // linear, times the intensity
    float range = 10.0f;
    float innerAngle = 0.0f, outerAngle = 0.5f;  // spot: half angles, radians
    Vec3 right{1, 0, 0};                         // rect and disc: the axis of their width
    float halfWidth = 0.5f, halfHeight = 0.5f;   // rect; disc: halfWidth is its radius
    bool twoSided = false;                       // rect and disc
    /// How soft its shadows are: a point or spot light's radius (m), a directional light's half angle (radians).
    float size = 0.0f;
    /// Its light on a receiver itself is part of the result. False: only what surfaces reflect of it (a light the game
    /// adds live).
    bool direct = true;
    /// TraceSettings::visibility: the number (0-3) its visibility is kept in. Lights that share one must not reach the same places.
    static constexpr uint32_t kNoChannel = UINT32_MAX;
    uint32_t channel = kNoChannel;
};

/// Light from where no surface is, by direction (as the renderer's gradient AmbientLight).
struct RaySky {
    Vec3 up{}, horizon{}, down{};
};

struct RaySceneDesc {
    std::vector<RayMesh> meshes;
    std::vector<RayInstance> instances;
    std::vector<RayMaterial> materials;
    std::vector<RayTexture> textures;
    std::vector<RayLight> lights;
    RaySky sky;
};

struct RayBuildSettings {
    /// Trees for GPUs without ray tracing hardware. Building them is most of the work: leave them out for a device
    /// with rhi::Caps::rayQuery.
    bool trees = true;
    /// The size every texture gets (pixels a side). Reflected light needs little detail; cut-out leaves want more.
    uint32_t textureSize = 256;
};

// ------------------------------------------------------------------------------ what the GPU reads (shaders/lib/me_rays.slang)
struct GpuVertex {
    float position[3];
    uint32_t normal;  // octahedral, two 16-bit numbers
    float uv[2];
};
static_assert(sizeof(GpuVertex) == 24);
struct GpuTriangle {
    uint32_t vertices[3];  // of the whole scene
    uint32_t slot;
};
static_assert(sizeof(GpuTriangle) == 16);
struct GpuInstance {
    float objectToWorld[12];  // three rows
    float worldToObject[12];
    uint32_t firstTriangle;   // of its mesh
    uint32_t rootNode;        // of its mesh's tree
    uint32_t firstMaterial;   // slot 0
    uint32_t flags;           // 1: some of its triangles let rays through, 2: it casts no shadow
};
static_assert(sizeof(GpuInstance) == 112);
struct GpuMaterial {
    float baseColor[3];
    float cutoff;
    float emission[3];
    uint32_t flags;  // 1 two-sided, 2 clip, 4 coverage
    uint32_t baseLayer, emissionLayer;  // of the texture array; UINT32_MAX: none
    float opacity;
    float glowDensity;  // how often a point of it is picked as a light, per square meter (0: never)
};
static_assert(sizeof(GpuMaterial) == 48);
struct GpuLight {
    float positionRange[4];
    float colorType[4];
    float directionCos[4];
    float params[4];  // spot: cos(inner); area: half width, half height; z: size, w: 1 two-sided, 2 direct, 4 x (channel + 1)
    float right[4];
    float up[4];
};
static_assert(sizeof(GpuLight) == 96);
GpuLight packLight(const RayLight& light);
/// A triangle that glows, picked as often as the light it gives off (an alias table, Vose 1991): a random entry, or its
/// `other` when a second random number is above `keep`.
struct GpuEmitter {
    uint32_t instance, triangle;  // in RaySceneData's arrays
    float keep;
    uint32_t other;
};
static_assert(sizeof(GpuEmitter) == 16);

/// What a mesh is in every scene: its vertices, its triangles and the tree over them. Building the tree is most of the work.
struct PreparedMesh {
    std::vector<GpuVertex> vertices;
    std::vector<GpuTriangle> triangles;  // vertices counted from the mesh's first
    WideBvh tree;
    bool trees = false;
    Bounds bounds;
    uint64_t bytes() const { return vertices.size() * sizeof(GpuVertex) + triangles.size() * sizeof(GpuTriangle) + tree.nodes.size() * sizeof(WideNode) + tree.order.size() * sizeof(tree.order[0]); }
};
/// None (and `error`) for a mesh that cannot be used. `trees`: as RayBuildSettings::trees of the scenes it is for. Any thread.
std::shared_ptr<const PreparedMesh> prepareMesh(const RayMesh& mesh, bool trees, std::string* error = nullptr);

struct RaySceneData {
    struct Mesh {
        uint32_t firstVertex = 0, vertexCount = 0;
        uint32_t firstTriangle = 0, triangleCount = 0;
        uint32_t rootNode = 0, depth = 0;
    };
    std::vector<Mesh> meshes;
    std::vector<GpuVertex> vertices;
    std::vector<GpuTriangle> triangles;   // each mesh's in the order of its tree's leaves
    std::vector<GpuInstance> instances;   // in the order of the scene's tree's leaves
    std::vector<uint32_t> instanceMesh;   // per instance
    std::vector<uint32_t> instanceSource; // per instance: its place in RaySceneDesc::instances
    std::vector<GpuMaterial> materials;
    std::vector<GpuLight> lights;
    std::vector<GpuEmitter> emitters;
    std::vector<WideNode> nodes;          // empty without trees; the scene's tree starts at 0
    uint32_t textureSize = 0, textureLayers = 0;
    std::vector<uint8_t> texels;          // textureLayers images of textureSize x textureSize, RGBA8
    RaySky sky;
    bool trees = false;

    uint64_t bytes() const;  // what it takes on the GPU, without what the driver adds for ray tracing hardware
};

/// False: something of the description cannot be used (`error` says what: an index out of range, a position that is no number).
/// Meshes without triangles, and instances of them or squashed flat, are left out.
bool buildRayScene(const RaySceneDesc& desc, const RayBuildSettings& settings, RaySceneData& out, std::string* error = nullptr);

/// The nearest triangle a ray meets, walking the trees on the CPU: for tests and tools (no materials: every surface counts).
struct RayHit {
    float t = -1.0f;  // < 0: none
    uint32_t instance = 0, triangle = 0;  // in RaySceneData's arrays
    float u = 0, v = 0;                   // weights of the triangle's second and third vertex
};
RayHit traceNearest(const RaySceneData& scene, Vec3 origin, Vec3 direction, float tMin = 0.0f, float tMax = 1e30f);

}  // namespace me::raytracing
