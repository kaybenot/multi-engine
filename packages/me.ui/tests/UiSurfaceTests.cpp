// The pointer on UI drawn into a texture that meshes in the world show (me/ui/UiSurface.h): flat and curved meshes, their
// UVs, back faces, several meshes and cameras, skinned meshes; and when such a document draws (uiDocumentRenderDue).
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/testing/Check.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiSurface.h"
#include "UiTestSupport.h"

using namespace me::ui;
using namespace me::ui::testing;

namespace {

constexpr float kPi = 3.14159265f;

// A camera at (0, 0, 5) looking down -Z over a view of 1600 x 900.
me::Mat4 frontCamera() {
    return me::perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f) * me::lookAt({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
}
bool pixelOf(const me::Mat4& viewProj, me::Vec3 p, float& x, float& y) {
    float depth = 0;
    if (!me::projectToScreen(viewProj, p, x, y, depth)) return false;
    x *= 1600.0f;
    y *= 900.0f;
    return true;
}
UiSurface surfaceOf(std::shared_ptr<const UiSurfaceMesh> mesh) {
    UiSurface s;
    s.valid = true;
    s.documentSize = {1920, 1080};
    s.views.push_back(surfaceView(frontCamera(), 0, 0, 1600, 900));
    UiSurface::Part part;
    part.mesh = std::move(mesh);
    s.parts.push_back(part);
    return s;
}
me::MeshVertex vertex(float x, float y, float z, float u, float v) {
    me::MeshVertex out{};
    out.position[0] = x;
    out.position[1] = y;
    out.position[2] = z;
    out.uv[0] = u;
    out.uv[1] = v;
    return out;
}
// An upright w x h quad at z, facing +Z, with the UVs u0..u1 and 0..1 (v down).
void addQuad(me::MeshData& mesh, float w, float h, float z, float u0 = 0.0f, float u1 = 1.0f) {
    const auto first = static_cast<uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back(vertex(-w / 2, -h / 2, z, u0, 1));
    mesh.vertices.push_back(vertex(w / 2, -h / 2, z, u1, 1));
    mesh.vertices.push_back(vertex(w / 2, h / 2, z, u1, 0));
    mesh.vertices.push_back(vertex(-w / 2, h / 2, z, u0, 0));
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(first + i);
}
std::shared_ptr<UiSurfaceMesh> surfaceMesh(const me::MeshData& mesh, uint32_t first = 0, uint32_t count = 0) {
    auto out = std::make_shared<UiSurfaceMesh>();
    addSurfaceTriangles(*out, mesh, first, count);
    return out;
}

void testPlane() {
    // a 2 x 1 m screen at the origin: the built-in Plane turned upright (its local +Y towards the camera, v = 0 at the top)
    UiSurface s = surfaceOf(planeSurfaceMesh());
    s.parts[0].rotation = me::axisAngle({1, 0, 0}, kPi / 2);
    s.parts[0].scale = {2, 1, 1};
    Vec2 p;
    CHECK(surfacePoint(s, 800, 450, p));  // the middle of the view: the middle of the screen
    CHECK(near(p.x, 960, 1.0f) && near(p.y, 540, 1.0f));
    float x = 0, y = 0;
    CHECK(pixelOf(frontCamera(), {-0.9f, 0.4f, 0}, x, y));  // near the screen's top-left corner
    CHECK(surfacePoint(s, x, y, p));
    CHECK(near(p.x, 96, 1.0f) && near(p.y, 108, 1.0f));
    CHECK(!surfacePoint(s, 5, 5, p));  // the view's corner misses it
    float vx = 0, vy = 0;  // and a document point maps back to where it shows
    CHECK(surfaceToView(s, {96, 108}, vx, vy));
    CHECK(near(vx, x, 0.5f) && near(vy, y, 0.5f));
    // from behind: only when the material draws both sides
    UiSurface back = s;
    back.views[0] = surfaceView(me::perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f) * me::lookAt({0, 0, -5}, {0, 0, 0}, {0, 1, 0}), 0, 0, 1600, 900);
    CHECK(!surfacePoint(back, 800, 450, p));
    CHECK(!surfaceToView(back, {960, 540}, vx, vy));
    back.parts[0].twoSided = true;
    CHECK(surfacePoint(back, 800, 450, p) && near(p.x, 960, 1.0f));
    CHECK(surfaceToView(back, {960, 540}, vx, vy) && near(vx, 800, 0.5f));
    UiSurface none;
    CHECK(!surfacePoint(none, 800, 450, p));
    none.valid = true;  // no mesh shows it yet
    CHECK(!surfacePoint(none, 800, 450, p) && !surfaceToView(none, {0, 0}, vx, vy));
}

void testCurvedMesh() {
    // a monitor bent around the camera's side: a quarter of a cylinder of radius 2 around (0, 0, 2), 16 strips
    me::MeshData mesh;
    constexpr int kStrips = 16;
    auto at = [](float u, float v) {
        const float a = (u - 0.5f) * kPi / 2;
        return me::Vec3{2.0f * std::sin(a), 0.5f - v, 2.0f - 2.0f * std::cos(a)};
    };
    for (int i = 0; i <= kStrips; ++i)
        for (int k = 0; k < 2; ++k) {
            const float u = static_cast<float>(i) / kStrips, v = static_cast<float>(k);
            const me::Vec3 p = at(u, v);
            mesh.vertices.push_back(vertex(p.x, p.y, p.z, u, v));
        }
    for (uint32_t i = 0; i < kStrips; ++i)
        for (uint32_t k : {0u, 1u, 3u, 0u, 3u, 2u}) mesh.indices.push_back(i * 2 + k);
    const UiSurface s = surfaceOf(surfaceMesh(mesh));
    for (float u : {0.03125f, 0.25f, 0.5f, 0.8125f})
        for (float v : {0.1f, 0.5f, 0.9f}) {
            // (a strip's middle lies on its chord, not on the cylinder: strip borders are exact)
            const float border = std::round(u * kStrips) / kStrips;
            float x = 0, y = 0;
            CHECK(pixelOf(frontCamera(), at(border, v), x, y));
            Vec2 p;
            CHECK(surfacePoint(s, x, y, p));
            CHECK(near(p.x, border * 1920, 2.0f) && near(p.y, v * 1080, 2.0f));
            float vx = 0, vy = 0;
            CHECK(surfaceToView(s, {border * 1920, v * 1080}, vx, vy));
            CHECK(near(vx, x, 1.0f) && near(vy, y, 1.0f));
        }
}

void testUvs() {
    // the texture twice across the mesh: both copies are the document
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0, 0.0f, 2.0f);
    UiSurface s = surfaceOf(surfaceMesh(mesh));
    float x = 0, y = 0;
    Vec2 p;
    CHECK(pixelOf(frontCamera(), {-0.75f, 0, 0}, x, y) && surfacePoint(s, x, y, p) && near(p.x, 480, 1.0f));
    CHECK(pixelOf(frontCamera(), {0.25f, 0, 0}, x, y) && surfacePoint(s, x, y, p) && near(p.x, 480, 1.0f));
    // a part of a mesh: the triangles of one submesh
    me::MeshData parts;
    addQuad(parts, 2, 1, 1);   // a frame in front, another material
    addQuad(parts, 2, 1, 0);
    s = surfaceOf(surfaceMesh(parts, 6, 6));
    CHECK(s.parts[0].mesh->corners.size() == 6 && near(s.parts[0].mesh->boundsMax.z, 0));
    CHECK(surfacePoint(s, 800, 450, p) && near(p.x, 960, 1.0f));
    CHECK(surfaceMesh(parts, 100, 6)->corners.empty());  // past the end: nothing
    parts.indices[0] = 99;  // a broken index: that triangle is left out
    CHECK(surfaceMesh(parts)->corners.size() == 9);
}

void testSeveral() {
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0);
    UiSurface s = surfaceOf(surfaceMesh(mesh));
    // the same texture on a second, smaller screen in front: the nearest one takes the pointer
    UiSurface::Part front = s.parts[0];
    front.position = {0.25f, 0, 2};
    front.scale = {0.25f, 0.25f, 0.25f};
    s.parts.push_back(front);
    float x = 0, y = 0, far = 0, close = 0;
    Vec2 p;
    CHECK(pixelOf(frontCamera(), {0.25f, 0, 2}, x, y));
    CHECK(surfacePoint(s, x, y, p, &close) && near(p.x, 960, 1.0f));
    s.parts.pop_back();
    CHECK(surfacePoint(s, x, y, p, &far) && !near(p.x, 960, 50.0f));
    CHECK(close < far);  // what tells two documents apart
    // a mirrored entity shows its triangles from the other side, as the renderer draws them
    s.parts[0].scale = {-1, 1, 1};
    CHECK(!surfacePoint(s, 800, 450, p));

    // split screen: each half has its own camera
    UiSurface split = surfaceOf(surfaceMesh(mesh));
    split.views.clear();
    const me::Mat4 proj = me::perspective(1.0f, 8.0f / 9.0f, 0.1f, 100.0f);
    split.views.push_back(surfaceView(proj * me::lookAt({0, 0, 5}, {0, 0, 0}, {0, 1, 0}), 0, 0, 800, 900));
    split.views.push_back(surfaceView(proj * me::lookAt({0.5f, 0, 5}, {0.5f, 0, 0}, {0, 1, 0}), 800, 0, 800, 900));
    CHECK(surfacePoint(split, 400, 450, p) && near(p.x, 960, 1.0f));
    CHECK(surfacePoint(split, 1200, 450, p) && near(p.x, 1440, 1.0f));
    CHECK(!surfacePoint(split, 1700, 450, p));  // outside every part
}

void testSkinned() {
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0);
    mesh.boneCount = 2;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) mesh.skin.push_back({{1, 0, 0, 0}, {65535, 0, 0, 0}});
    UiSurface s = surfaceOf(surfaceMesh(mesh));
    CHECK(s.parts[0].mesh->skin.size() == 6);
    const float bones[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0,    // the root stays
                             1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0};  // the bone that carries it moved 0.5 m to the right
    poseSurface(s.parts[0], bones, 2);
    Vec2 p;
    CHECK(surfacePoint(s, 800, 450, p) && near(p.x, 480, 1.0f));
    float x = 0, y = 0;
    CHECK(pixelOf(frontCamera(), {1.4f, 0, 0}, x, y) && surfacePoint(s, x, y, p));  // (outside the bind pose's box)
    poseSurface(s.parts[0], nullptr, 0);  // no pose: as modeled
    CHECK(surfacePoint(s, 800, 450, p) && near(p.x, 960, 1.0f));
}

// A press that began on a screen: past its edge, repeated textures, a moving camera, a moved mesh.
void testHold() {
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0);
    UiSurface s = surfaceOf(surfaceMesh(mesh));
    s.parts[0].entity = 7;
    UiSurfaceHit hit;
    CHECK(surfaceHit(s, 800, 450, hit) && near(hit.point.x, 960, 1.0f) && near(hit.position.z, 0, 0.001f));
    UiSurfaceHold hold = holdSurface(s, hit);
    CHECK(hold.held && hold.entity == 7);
    float x = 0, y = 0;
    Vec2 p;
    CHECK(pixelOf(frontCamera(), {0.5f, 0.25f, 0}, x, y) && heldPoint(s, x, y, hold, p) && near(p.x, 1440, 1.0f) && near(p.y, 270, 1.0f));
    // the finger runs off the right edge: the document goes on there, as far as the finger is
    CHECK(pixelOf(frontCamera(), {1.5f, 0.25f, 0}, x, y) && !surfaceHit(s, x, y, hit));
    CHECK(!heldPoint(s, x, y, hold, p) && near(p.x, 2400, 2.0f) && near(p.y, 270, 2.0f));
    CHECK(pixelOf(frontCamera(), {0, 0, 0}, x, y) && heldPoint(s, x, y, hold, p) && near(p.x, 960, 1.0f));  // and back on it
    // outside the view it began in (the other half of a split screen, the window's edge)
    CHECK(!heldPoint(s, 2000, 450, hold, p) && p.x > 1920.0f);
    // the camera turned: the same finger is somewhere else on the screen
    s.views[0] = surfaceView(me::perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f) * me::lookAt({0.5f, 0, 5}, {0.5f, 0, 0}, {0, 1, 0}), 0, 0, 1600, 900);
    CHECK(heldPoint(s, 800, 450, hold, p) && near(p.x, 1440, 1.0f));
    // looking along the screen, away from it: no place on its plane, the point stays
    s.views[0] = surfaceView(me::perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f) * me::lookAt({0, 0, 5}, {0, 0, 9}, {0, 1, 0}), 0, 0, 1600, 900);
    const Vec2 last = p;
    CHECK(!heldPoint(s, 800, 450, hold, p) && p == last);
    s.parts.clear();  // the screen is gone
    CHECK(!heldPoint(s, 800, 450, hold, p) && p == last);

    // a texture twice across the mesh: a press stays on its copy
    me::MeshData twice;
    addQuad(twice, 2, 1, 0, 0.0f, 2.0f);
    s = surfaceOf(surfaceMesh(twice));
    CHECK(pixelOf(frontCamera(), {0.25f, 0, 0}, x, y) && surfaceHit(s, x, y, hit) && near(hit.point.x, 480, 1.0f));
    hold = holdSurface(s, hit);
    CHECK(heldPoint(s, x, y, hold, p) && near(p.x, 480, 1.0f));
    CHECK(pixelOf(frontCamera(), {-0.25f, 0, 0}, x, y) && !heldPoint(s, x, y, hold, p) && near(p.x, -480, 1.0f));
}

// Materials that show the texture elsewhere than the mesh's UVs say (UiSurface::Part::shown).
void testMappedUvs() {
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0);
    UiSurface s = surfaceOf(surfaceMesh(mesh));
    s.parts[0].entity = 7;
    Vec2 scale{2.0f, 1.0f}, offset{0.3f, 0.0f};
    me::SamplerWrap wrap = me::SamplerWrap::Repeat;
    s.parts[0].shown = [&](const UiSurface::Place& place, UiSurface::Shown& out) {
        CHECK(place.view == 0 && place.front && near(place.position.x, place.local.x, 1e-3f) && near(place.normal.z, 1.0f, 1e-3f));
        CHECK(near(place.uv.x, place.bind.x * 0.5f + 0.5f, 1e-3f) && near(place.uv.y, 0.5f - place.bind.y, 1e-3f));
        out = {{place.uv.x * scale.x + offset.x, place.uv.y * scale.y + offset.y}, wrap};
        return true;
    };
    float x = 0, y = 0, vx = 0, vy = 0;
    UiSurfaceHit hit;
    Vec2 p;
    // tiled twice and scrolled: the mesh's 0.25 shows 0.8, its 0.75 the next copy's 0.8
    CHECK(pixelOf(frontCamera(), {-0.5f, 0, 0}, x, y) && surfacePoint(s, x, y, p) && near(p.x, 0.8f * 1920, 1.0f) && near(p.y, 540, 1.0f));
    CHECK(pixelOf(frontCamera(), {0.5f, 0, 0}, x, y) && surfaceHit(s, x, y, hit) && near(hit.point.x, 0.8f * 1920, 1.0f) && near(hit.uv.x, 1.8f, 0.01f));
    // and back: the place shows the point it was asked for
    for (const Vec2 at : {Vec2{200, 100}, Vec2{960, 540}, Vec2{1800, 900}})
        CHECK(surfaceToView(s, at, vx, vy) && surfacePoint(s, vx, vy, p) && near(p.x, at.x, 2.0f) && near(p.y, at.y, 2.0f));
    // held while the texture scrolls: the finger is on what is under it now, also past the copy's end
    UiSurfaceHold hold = holdSurface(s, hit);
    offset.x = 0.4f;
    CHECK(heldPoint(s, x, y, hold, p) && near(p.x, 0.9f * 1920, 1.0f));
    offset.x = 0.6f;
    CHECK(!heldPoint(s, x, y, hold, p) && near(p.x, 1.1f * 1920, 1.0f));

    // mirrored: every other copy is turned around
    wrap = me::SamplerWrap::Mirror;
    offset.x = 0.3f;
    CHECK(surfaceHit(s, x, y, hit) && near(hit.point.x, 0.2f * 1920, 1.0f));
    hold = holdSurface(s, hit);
    offset.x = 0.4f;  // (it runs the other way there)
    CHECK(heldPoint(s, x, y, hold, p) && near(p.x, 0.1f * 1920, 1.0f));
    CHECK(pixelOf(frontCamera(), {-0.5f, 0, 0}, x, y) && surfacePoint(s, x, y, p) && near(p.x, 0.9f * 1920, 1.0f));

    // a texture that ends at 0..1: past that is no part of the document
    wrap = me::SamplerWrap::Clamp;
    CHECK(surfaceHit(s, x, y, hit) && near(hit.point.x, 0.9f * 1920, 1.0f));
    CHECK(pixelOf(frontCamera(), {0.5f, 0, 0}, x, y) && surfaceHit(s, x, y, hit) && near(hit.point.x, 1.9f * 1920, 2.0f));
    CHECK(surfaceToView(s, {1800, 540}, vx, vy) && surfacePoint(s, vx, vy, p) && near(p.x, 1800, 2.0f));
    CHECK(!surfaceToView(s, {100, 540}, vx, vy));  // (0.05 of it is left of the mesh)

    // a bent screen (a barrel distortion): no formula leads back, it is searched for
    s.parts[0].shown = [](const UiSurface::Place& place, UiSurface::Shown& out) {
        const float cx = place.uv.x - 0.5f, cy = place.uv.y - 0.5f, bend = 1.0f + 0.4f * (cx * cx + cy * cy);
        out = {{cx * bend + 0.5f, cy * bend + 0.5f}, me::SamplerWrap::Clamp};
        return true;
    };
    for (const Vec2 at : {Vec2{100, 100}, Vec2{960, 540}, Vec2{1700, 200}, Vec2{400, 1000}})
        CHECK(surfaceToView(s, at, vx, vy) && surfacePoint(s, vx, vy, p) && near(p.x, at.x, 2.0f) && near(p.y, at.y, 2.0f));

    // not known, or nonsense: the mesh's UVs
    s.parts[0].shown = [](const UiSurface::Place&, UiSurface::Shown& out) {
        out.uv = {5, 5};
        return false;
    };
    CHECK(surfacePoint(s, 800, 450, p) && near(p.x, 960, 1.0f));
    s.parts[0].shown = [](const UiSurface::Place&, UiSurface::Shown& out) {
        out.uv = {std::nanf(""), 0};
        return true;
    };
    CHECK(surfacePoint(s, 800, 450, p) && near(p.x, 960, 1.0f) && near(p.y, 540, 1.0f));

    // one screen of two materials: a press moves from one part to the other
    me::MeshData halves;
    addQuad(halves, 1, 1, 0, 0.0f, 0.5f);
    addQuad(halves, 1, 1, 0, 0.5f, 1.0f);
    for (int i = 0; i < 4; ++i) halves.vertices[static_cast<size_t>(i)].position[0] -= 0.5f;
    for (int i = 4; i < 8; ++i) halves.vertices[static_cast<size_t>(i)].position[0] += 0.5f;
    s = surfaceOf(surfaceMesh(halves, 0, 6));
    s.parts[0].entity = 7;
    s.parts.push_back(s.parts[0]);
    s.parts[1].mesh = surfaceMesh(halves, 6, 6);
    CHECK(pixelOf(frontCamera(), {-0.5f, 0, 0}, x, y) && surfaceHit(s, x, y, hit) && hit.part == 0 && near(hit.point.x, 480, 1.0f));
    hold = holdSurface(s, hit);
    CHECK(pixelOf(frontCamera(), {0.5f, 0, 0}, x, y) && heldPoint(s, x, y, hold, p) && near(p.x, 1440, 1.0f) && hold.part == 1);
    CHECK(pixelOf(frontCamera(), {1.5f, 0, 0}, x, y) && !heldPoint(s, x, y, hold, p) && near(p.x, 2400, 2.0f));  // (past the part it was on last)
}

void testBlocking() {
    // a wall between a camera at (0, 0, 5) and a screen at z = 0
    me::MeshData mesh;
    addQuad(mesh, 2, 1, 0);
    UiSurface::Part wall;
    wall.mesh = surfaceMesh(mesh);
    wall.position = {0, 0, 2};
    CHECK(partBlocks(wall, {0, 0, 5}, {0, 0, 0.01f}));
    CHECK(!partBlocks(wall, {0, 0, 5}, {0, 0, 2.01f}));   // it is behind the screen
    CHECK(!partBlocks(wall, {0, 0, 1}, {0, 0, 0.01f}));   // behind the camera
    CHECK(!partBlocks(wall, {0, 0, 5}, {2.5f, 0, 0}));    // past its edge
    CHECK(!partBlocks(wall, {0, 0, -5}, {0, 0, 5}));      // its back does not show...
    wall.twoSided = true;
    CHECK(partBlocks(wall, {0, 0, -5}, {0, 0, 5}));       // ...unless the material draws it
    // moved by a simulation: where its vertices are now, not where the mesh has them
    std::vector<me::MeshVertex> moved = mesh.vertices;
    for (me::MeshVertex& v : moved) v.position[0] += 3.0f;
    deformSurface(wall, moved.data(), static_cast<uint32_t>(moved.size()));
    CHECK(!partBlocks(wall, {0, 0, 5}, {0, 0, 0}) && partBlocks(wall, {3, 0, 5}, {3, 0, 0}));
    deformSurface(wall, moved.data(), 2);  // not this mesh's vertices: as stored
    CHECK(partBlocks(wall, {0, 0, 5}, {0, 0, 0}));

    // a large mesh: every triangle is found through the boxes of its runs, and only there
    me::MeshData grid;
    constexpr int kSide = 40;
    for (int i = 0; i < kSide * kSide; ++i) {
        const float cx = static_cast<float>(i % kSide), cy = static_cast<float>(i / kSide);
        const auto first = static_cast<uint32_t>(grid.vertices.size());
        for (const auto& [dx, dy] : {std::pair{0.0f, 0.0f}, {0.5f, 0.0f}, {0.0f, 0.5f}}) grid.vertices.push_back(vertex(cx + dx, cy + dy, 0, 0, 0));
        for (uint32_t k : {0u, 1u, 2u}) grid.indices.push_back(first + k);
    }
    UiSurface::Part large;
    large.mesh = surfaceMesh(grid);
    large.rotation = me::axisAngle({0, 1, 0}, 0.4f);
    large.scale = {2, 0.5f, 1};
    CHECK(large.mesh->runs.size() == 50);
    int found = 0, holes = 0;
    for (int i = 0; i < kSide * kSide; ++i) {
        auto place = [&](float dx, float dy) { return me::rotate(large.rotation, me::Vec3{(static_cast<float>(i % kSide) + dx) * 2.0f, (static_cast<float>(i / kSide) + dy) * 0.5f, 0}); };
        const me::Vec3 front = me::rotate(large.rotation, me::Vec3{0, 0, 1});
        found += partBlocks(large, place(0.1f, 0.1f) + front, place(0.1f, 0.1f) - front);
        holes += partBlocks(large, place(0.7f, 0.7f) + front, place(0.7f, 0.7f) - front);
    }
    CHECK(found == kSide * kSide && holes == 0);
}

void testRenderInterval() {
    me::UiDocument d;
    CHECK(d.renderInterval == 1 && uiDocumentRenderDue(d, 7, 3, 0, false));  // the default: every frame
    d.renderInterval = 4;
    int drawn = 0, together = 0;
    for (uint64_t frame = 0; frame < 40; ++frame) {
        const bool a = uiDocumentRenderDue(d, 7, frame, 0, false), b = uiDocumentRenderDue(d, 8, frame, 0, false);
        drawn += a;
        together += a && b;
    }
    CHECK(drawn == 10 && together == 0);  // every fourth, taking turns with another document
    d.renderInterval = 0;
    CHECK(!uiDocumentRenderDue(d, 7, 0, 0, false));
    CHECK(uiDocumentRenderDue(d, 7, 0, 0, true));  // the texture has nothing yet
    d.renderRequest = 1;
    CHECK(uiDocumentRenderDue(d, 7, 1, 0, false) && !uiDocumentRenderDue(d, 7, 2, 1, false));  // once per request
}

}  // namespace

void runSurfaceTests() {
    testPlane();
    testCurvedMesh();
    testUvs();
    testSeveral();
    testSkinned();
    testHold();
    testMappedUvs();
    testBlocking();
    testRenderInterval();
}
