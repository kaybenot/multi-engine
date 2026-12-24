#pragma once
// From a SoftBody component to what is simulated (SoftBodyShape: particles) and back to what is drawn (the vertices of
// a mesh). Pure: no world, no physics; the systems, the editor's preview and the tests call it.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Types.h"
#include "me/physics/SoftBodies.h"
#include "me/softbody/SoftBodyComponents.h"
#include "me/world/Builtins.h"

namespace me {

// A .softbody file: how far points of a model may move from where the model (its bones, when it is skinned) has them.
// Points and not vertex numbers: it still fits after an export that orders the vertices differently. JSON:
//   {"version": 1, "points": [[x, y, z, reach], ...]}   in the mesh's space; reach: 0 = held, < 0 = free
struct SoftBodyPaint {
    struct Point {
        Vec3 position;
        float reach = -1.0f;  // m
    };
    std::vector<Point> points;
};
bool parseSoftBodyPaint(std::string_view text, SoftBodyPaint& out, std::string* error = nullptr);
std::string softBodyPaintJson(const SoftBodyPaint& paint);
bool readSoftBodyPaint(const std::filesystem::path& file, SoftBodyPaint& out, std::string* error = nullptr);
bool writeSoftBodyPaint(const std::filesystem::path& file, const SoftBodyPaint& paint, std::string* error = nullptr);

// The assets, read at first use and again when their files change. Null: none, or not readable.
std::shared_ptr<const SoftBodyPaint> softBodyPaint(uint64_t id);
void registerSoftBodyAssetLoaders();
void unregisterSoftBodyAssetLoaders();

// Which vertices of a mesh are in one place (seams of UVs and normals make several of one point).
struct WeldedMesh {
    std::vector<Vec3> points;
    std::vector<uint32_t> pointOf;  // per vertex
};
WeldedMesh weld(const std::vector<Vec3>& vertices);
// The reach of each point: of the painted point nearest to it.
std::vector<float> softBodyReach(const SoftBodyPaint& paint, const std::vector<Vec3>& points);
// Every point that is not held gets `perMeter` x its distance from the nearest held one.
void gradeSoftBodyReach(const std::vector<Vec3>& points, float perMeter, std::vector<float>& reach);

struct SoftBodyModel {
    std::shared_ptr<const SoftBodyShape> shape;  // null: nothing to simulate (no mesh, everything held)
    std::vector<uint8_t> held;                   // per particle: by the entity (1) or by `attached` (2); empty: none
    bool closed = false;                         // the surface encloses something
    bool followsEntity = false;                  // something holds it to the entity (its bones): it does not go where it wants
    bool attached = false;                       // something holds it to `attached`

    // ---- drawing (clients)
    uint64_t mesh = 0;                       // generated mesh to draw in place of Model.mesh (0: that one)
    std::shared_ptr<const MeshData> source;  // vertices at rest, null on a dedicated server
    std::vector<uint32_t> particleOf;        // per vertex; kNone: not simulated, it moves with the entity or its bones
    std::vector<uint32_t> normalOf;          // per vertex: vertices with the same number share a smooth normal
    uint32_t normals = 0;
    static constexpr uint32_t kNone = ~0u;
};

// Whether pins (SoftBodyPins) of a cloth of this size hold its point at rest `point` (in the entity's space).
bool softBodyPinned(uint32_t pins, Vec3 point, float width, float height);

// What changes the shape (particles, triangles, pins): the model is made again when it differs.
uint64_t softBodyShapeKey(const SoftBody& body, uint64_t mesh, uint64_t meshVersion, uint64_t paintVersion);

// `mesh`: Model.mesh (Form Model only). `collision`: its vertices and triangles when there is no MeshData (a dedicated
// server). `useSkin`: particles follow the bones of a skinned mesh.
SoftBodyModel makeSoftBodyModel(const SoftBody& body, std::shared_ptr<const MeshData> mesh, const std::vector<Vec3>* collisionVertices,
                                const std::vector<uint32_t>* collisionTriangles, const SoftBodyPaint* paint, bool useSkin);

SoftBodyTuning softBodyTuning(const SoftBody& body, bool closed);

// Where the particles start, in the world: the shape at rest, moved to its holders. `attached`: the placement of
// SoftBody.attached (null: none).
std::vector<WorldPosition> softBodyStart(const SoftBody& body, const SoftBodyModel& model, const Transform& at, const Transform* attached);
// Where the held particles belong now (others: untouched).
void softBodyTargets(const SoftBody& body, const SoftBodyModel& model, const Transform& at, const Transform* attached, std::vector<WorldPosition>& out);

// This frame's vertices: `particles` in the entity's space (before its Transform). `palette`: bone matrices of a skinned
// mesh for the vertices that are not simulated (12 floats each; null: at rest).
void softBodyVertices(const SoftBody& body, const SoftBodyModel& model, const std::vector<Vec3>& particles, const float* palette, uint32_t boneCount,
                      std::vector<MeshVertex>& out, Vec3& boundsMin, Vec3& boundsMax);

// Between the world and an entity's space.
Vec3 toEntitySpace(const Transform& t, const WorldPosition& world);
WorldPosition fromEntitySpace(const Transform& t, Vec3 local);

}  // namespace me
