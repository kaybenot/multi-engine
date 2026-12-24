#pragma once
// The pointer on a UI document drawn into a render texture in the world (UiDocument::targetTexture): an in-game
// screen, a terminal, a curved control panel. The document is on every mesh whose material samples the texture: a ray
// from the camera through the pointer meets the mesh's triangles, and the UV at the nearest hit is the document's point
// (collectSurfaces in UiRender.cpp finds the meshes). A material that moves the UVs (tiling, scrolling, a curved screen)
// says where it reads the texture there (UiSurface::Part::shown), so the point is the one the player sees. A texture that no mesh shows (a decal, a material that is not
// loaded) falls back to a rectangle, the one the built-in Plane covers on the document's entity.
//
// A press that began on a document stays with it until it is lifted (UiSurfaceHold): past the mesh's edge the plane of
// the triangle it left goes on, so a slider reaches its end when the finger runs off a small screen.
//
// No renderer and no world here (ui_tests check it): UiRender.cpp fills a UiSurface when it draws the document,
// UiWorld::processInput maps the next frame's pointer with it.
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/ui/UiModel.h"

namespace me::ui {

// The triangles of a mesh that show the texture, three corners each.
struct UiSurfaceMesh {
    struct Corner {
        me::Vec3 position;
        Vec2 uv;
    };
    // The box of every kRunTriangles triangles in the mesh's order: neighbours there are mostly neighbours in space, so
    // a ray skips most of a large mesh.
    struct Run {
        me::Vec3 boundsMin, boundsMax;
    };
    static constexpr size_t kRunTriangles = 32;
    std::vector<Corner> corners;
    std::vector<uint32_t> vertices;    // per corner: its vertex in the mesh
    std::vector<Run> runs;
    std::vector<me::SkinVertex> skin;  // skinned meshes: per corner (empty otherwise)
    me::Vec3 boundsMin, boundsMax;
};
// Indices [firstIndex, firstIndex + indexCount) of a mesh (indexCount 0: all of them), added to `out`.
void addSurfaceTriangles(UiSurfaceMesh& out, const me::MeshData& mesh, uint32_t firstIndex = 0, uint32_t indexCount = 0);
// The built-in Plane: 1 x 1 m in local X / Z, u along X, v along Z.
std::shared_ptr<const UiSurfaceMesh> planeSurfaceMesh();

struct UiSurface {
    // A camera that sees it: its part of the view in the pointer's units (split screen: several, later ones on top).
    struct View {
        float x = 0, y = 0, width = 0, height = 0;
        me::Mat4 viewProj;
        me::Mat4 inverseViewProj;
    };
    // A place on a part, for its material.
    struct Place {
        size_t view = 0;        // the camera that sees it (index in `views`)
        me::Vec3 position;      // world
        me::Vec3 local, bind;   // in the entity's space, as drawn and before the pose
        me::Vec3 normal;        // the triangle's, in the entity's space
        Vec2 uv;                // the mesh's
        bool front = true;      // the triangle's front faces the camera
    };
    // The UV a material reads the texture at, and how the texture goes on past 0..1.
    struct Shown {
        Vec2 uv;
        me::SamplerWrap wrap = me::SamplerWrap::Repeat;
    };
    // An entity whose mesh shows the texture (several with parts of different materials).
    struct Part {
        std::shared_ptr<const UiSurfaceMesh> mesh;
        me::Vec3 position;
        me::Quat rotation;
        me::Vec3 scale{1.0f, 1.0f, 1.0f};
        bool twoSided = false;           // its material shows the back of triangles too
        std::vector<me::Vec3> posed;     // the corners in a skinned mesh's pose, or moved by a simulation (empty: as in `mesh`)
        uint32_t entity = 0;
        // Where the material shows the texture at a place; false: not known, the mesh's UV counts. Empty: always the mesh's.
        std::function<bool(const Place& place, Shown& out)> shown;
    };
    bool valid = false;
    std::vector<View> views;
    std::vector<Part> parts;
    Vec2 documentSize;  // document units the texture shows
    bool guessed = false;  // no mesh shows the texture: `parts` is the rectangle it falls back to
};

// Where a pointer's ray meets a surface.
struct UiSurfaceHit {
    size_t view = 0, part = 0, corner = 0;  // of the surface; the first corner of the triangle in the part's mesh
    Vec2 uv;                                // as the material reads the texture (repeated: past 0..1)
    Vec2 point;                             // the document's (a texture that ends at 0..1: outside it past that)
    me::SamplerWrap wrap = me::SamplerWrap::Repeat;
    float depth = 0;                        // along the ray: 0 near plane .. 1 far plane
    me::Vec3 from, position;                // the ray's start at the near plane, the place it hits
};

// A press that holds on to a surface.
struct UiSurfaceHold {
    bool held = false;
    size_t view = 0;
    uint32_t entity = 0;
    size_t part = 0, corner = 0;  // the triangle it was on last (the part: counted among the entity's)
    Vec2 tile;          // the copy of a repeated texture it began on (mirrored: every other one is turned around)
    Vec2 point;         // the document's, where it was last
};

// A view of a camera over a part of the pointer's space.
UiSurface::View surfaceView(const me::Mat4& viewProj, float x, float y, float width, float height);
// The corners of a skinned mesh in a pose: `matrices` has 12 floats per bone (the rows of a 3 x 4 matrix, SkinPose).
void poseSurface(UiSurface::Part& part, const float* matrices, uint32_t boneCount);
// The corners of a mesh whose vertices a simulation moved (cloth): all of its vertices, in the mesh's order.
void deformSurface(UiSurface::Part& part, const me::MeshVertex* vertices, uint32_t vertexCount);

// The document point under the pointer (px, py): the UV shown on the nearest triangle that faces the camera, wrapped into
// 0..1 when the texture repeats. `distance`: how far along the view ray (0 near plane .. 1 far plane), to tell which of
// several surfaces is in front. False when the ray meets none.
bool surfacePoint(const UiSurface& s, float px, float py, Vec2& out, float* distance = nullptr);
bool surfaceHit(const UiSurface& s, float px, float py, UiSurfaceHit& out);

// A press that began at `hit`, and where it is now. False when the pointer left the mesh (or the texture's copy it
// began on): `out` is then on the plane of the triangle it was on last, outside the document as far as the pointer is.
UiSurfaceHold holdSurface(const UiSurface& s, const UiSurfaceHit& hit);
bool heldPoint(const UiSurface& s, float px, float py, UiSurfaceHold& hold, Vec2& out);

// Whether a mesh is in the way between two points of the world (triangles that show there: not their backs, unless it is
// two-sided). For things in front of a surface.
bool partBlocks(const UiSurface::Part& part, me::Vec3 from, me::Vec3 to);

// The other way: where a document point shows in the view (px, py in the pointer's units), for tools that click an
// element (ui_interact): the nearest place that faces a camera and is in its view. False when there is none.
bool surfaceToView(const UiSurface& s, Vec2 point, float& px, float& py);

}  // namespace me::ui
