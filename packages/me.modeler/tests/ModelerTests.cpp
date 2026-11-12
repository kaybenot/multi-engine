// CPU tests of the modeler's geometry (package me.modeler): shapes are closed and face
// outwards, operations keep meshes closed, compiling gives the expected triangles, files
// round-trip, imported triangles become quads again, booleans give the right volumes.
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "PolyMesh.h"
#include "PolyOps.h"

using namespace me;
using namespace me::modeler;

namespace {
int g_failures = 0, g_checks = 0;
#define CHECK(cond)                                                         \
    do {                                                                    \
        ++g_checks;                                                         \
        if (!(cond)) {                                                      \
            ++g_failures;                                                   \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

bool near(float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; }

float volume(const PolyMesh& m) {
    double v = 0;
    for (const Face& f : m.faces) {
        const auto tris = triangulateFace(m, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            const Vec3 a = m.points[f.v[tris[t]]], b = m.points[f.v[tris[t + 1]]], c = m.points[f.v[tris[t + 2]]];
            v += dot(a, cross(b, c));
        }
    }
    return static_cast<float>(v / 6.0);
}

// Closed: every edge used twice, in opposite directions.
bool closed(const PolyMesh& m) {
    const Topology t = buildTopology(m);
    return t.boundaryEdges == 0 && t.nonManifoldEdges == 0;
}

uint32_t faceFacing(const PolyMesh& m, Vec3 dir) {
    uint32_t best = 0;
    float bestDot = -2;
    for (uint32_t i = 0; i < m.faces.size(); ++i) {
        const float d = dot(faceNormal(m, m.faces[i]), dir);
        if (d > bestDot) bestDot = d, best = i;
    }
    return best;
}

ShapeParams shape(ShapeKind kind, Vec3 size) {
    ShapeParams s;
    s.kind = kind;
    s.size = size;
    return s;
}
}  // namespace

int main() {
    std::printf("shapes\n");
    {
        const PolyMesh box = makeShape(shape(ShapeKind::Box, {2, 3, 4}));
        CHECK(box.points.size() == 8 && box.faces.size() == 6);
        CHECK(closed(box));
        CHECK(near(volume(box), 24.0f));
        Vec3 mn, mx;
        bounds(box, mn, mx);
        CHECK(near(mn.y, 0) && near(mx.y, 3) && near(mn.x, -1) && near(mx.z, 2));
        ShapeParams seg = shape(ShapeKind::Box, {1, 1, 1});
        seg.segments[0] = 2, seg.segments[1] = 3, seg.segments[2] = 4;
        const PolyMesh grid = makeShape(seg);
        CHECK(grid.faces.size() == 2u * (2 * 4 + 2 * 3 + 3 * 4));
        CHECK(closed(grid));
        CHECK(near(volume(grid), 1.0f));

        for (ShapeKind k : {ShapeKind::Cylinder, ShapeKind::Cone, ShapeKind::Sphere, ShapeKind::Stairs, ShapeKind::Ramp, ShapeKind::Arch,
                            ShapeKind::Door, ShapeKind::Pipe, ShapeKind::Torus}) {
            const PolyMesh m = makeShape(shape(k, {2, 2, 2}));
            const bool ok = closed(m) && volume(m) > 0.01f;
            std::printf("  %-8s %3zu faces, %3zu points, volume %.3f%s\n", shapeName(k), m.faces.size(), m.points.size(), volume(m),
                        ok ? "" : "  <- not closed / inside out");
            CHECK(ok);
        }
        // stairs: volume of n steps = w * sum(i * sh * sd)
        ShapeParams st = shape(ShapeKind::Stairs, {1, 2, 4});
        st.steps = 4;
        CHECK(near(volume(makeShape(st)), 1.0f * (0.5f * 1 + 0.5f * 2 + 0.5f * 3 + 0.5f * 4) * 1.0f));
        st.sideWalls = false;
        CHECK(near(volume(makeShape(st)), 4 * 1.0f * 0.5f * 1.0f));
        // door: the wall minus the hole
        ShapeParams door = shape(ShapeKind::Door, {3, 3, 0.2f});
        door.opening = {1, 2};
        CHECK(near(volume(makeShape(door)), (9.0f - 2.0f) * 0.2f));
        door.sill = 0.5f;  // a window
        CHECK(near(volume(makeShape(door)), (9.0f - 2.0f) * 0.2f));
        CHECK(closed(makeShape(door)));
        // ramp: half a box
        CHECK(near(volume(makeShape(shape(ShapeKind::Ramp, {2, 1, 3}))), 3.0f));
        // inward: a room
        ShapeParams room = shape(ShapeKind::Box, {4, 3, 4});
        room.inward = true;
        CHECK(volume(makeShape(room)) < 0);
        // pivots
        ShapeParams c = shape(ShapeKind::Box, {2, 2, 2});
        c.pivot = Pivot::Center;
        Vec3 a, b;
        bounds(makeShape(c), a, b);
        CHECK(near(a.y, -1) && near(b.y, 1));
        c.pivot = Pivot::Corner;
        bounds(makeShape(c), a, b);
        CHECK(near(a.x, 0) && near(a.y, 0) && near(a.z, 0) && near(b.x, 2));
        // a prism from a floor plan (an L)
        ShapeParams l = shape(ShapeKind::Prism, {1, 2, 1});
        l.outline = {{0, 0}, {2, 0}, {2, -1}, {1, -1}, {1, -2}, {0, -2}};
        const PolyMesh lm = makeShape(l);
        CHECK(closed(lm));
        CHECK(near(volume(lm), 3.0f * 2.0f));
    }

    std::printf("compile\n");
    {
        const PolyMesh box = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        const MeshData mesh = compile(box);
        CHECK(mesh.vertices.size() == 24 && mesh.indices.size() == 36);
        CHECK(mesh.submeshes.empty());
        // normals point out of their faces, UVs in meters
        bool normalsOk = true;
        for (const MeshVertex& v : mesh.vertices) normalsOk &= near(std::abs(v.normal[0]) + std::abs(v.normal[1]) + std::abs(v.normal[2]), 1.0f);
        CHECK(normalsOk);
        PolyMesh painted = box;
        painted.faces[0].material = 42;
        const MeshData two = compile(painted);
        CHECK(two.submeshes.size() == 2 && two.submeshes[0].material == 0 && two.submeshes[1].material == 42);
        CHECK(two.submeshes[1].indexCount == 6);
        // a concave n-gon triangulates into n - 2 triangles
        ShapeParams l = shape(ShapeKind::Prism, {1, 1, 1});
        l.outline = {{0, 0}, {2, 0}, {2, -1}, {1, -1}, {1, -2}, {0, -2}};
        const PolyMesh lm = makeShape(l);
        size_t cap = 0;
        for (const Face& f : lm.faces)
            if (f.v.size() == 6) cap = triangulateFace(lm, f).size() / 3;
        CHECK(cap == 4);
        std::vector<Vec3> pts;
        std::vector<uint32_t> tris;
        compileCollision(box, pts, tris);
        CHECK(pts.size() == 8 && tris.size() == 36);
    }

    std::printf("files\n");
    {
        PolyMesh m = makeShape(shape(ShapeKind::Stairs, {1, 2, 3}));
        m.faces[0].color = 0xFF3B82D9u;
        m.faces[1].material = 0x1234ABCDull;
        m.faces[2].uvMode = UvMode::Planar;
        m.faces[2].uvScale = 2.0f;
        const auto file = std::filesystem::temp_directory_path() / "me_modeler_test.polymesh";
        std::string error;
        CHECK(writePolyMesh(file, m, &error));
        PolyMesh back;
        CHECK(readPolyMesh(file, back, &error));
        CHECK(back.faces.size() == m.faces.size() && back.points.size() == m.points.size());
        CHECK(back.faces[0].color == 0xFF3B82D9u && back.faces[1].material == 0x1234ABCDull);
        CHECK(back.faces[2].uvMode == UvMode::Planar && near(back.faces[2].uvScale, 2.0f));
        CHECK(back.shape && back.shape->kind == ShapeKind::Stairs && back.shape->steps == m.shape->steps);
        CHECK(near(volume(back), volume(m)));
        std::filesystem::remove(file);
        PolyMesh bad;
        CHECK(!fromJson(nlohmann::json{{"format", "x"}}, bad));
    }

    std::printf("extrude / inset\n");
    {
        PolyMesh m = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        const uint32_t top = faceFacing(m, {0, 1, 0});
        Selection s = extrudeFaces(m, {top}, 1.0f, false);
        CHECK(closed(m));
        CHECK(m.faces.size() == 10);
        CHECK(near(volume(m), 8.0f + 4.0f));
        CHECK(s.faces.size() == 1 && near(faceCenter(m, m.faces[*s.faces.begin()]).y, 3.0f));
        // inset the new top, then push it down: a well
        s = insetFaces(m, s.faces, 0.5f, false);
        CHECK(closed(m));
        CHECK(m.faces.size() == 14);
        CHECK(near(faceArea(m, m.faces[*s.faces.begin()]), 1.0f));
        s = extrudeFaces(m, s.faces, -1.0f, false);
        CHECK(closed(m));
        CHECK(near(volume(m), 12.0f - 1.0f));
        // two neighbor faces as a region: one block; individually: two
        PolyMesh r = makeShape([] {
            ShapeParams p = shape(ShapeKind::Box, {2, 1, 1});
            p.segments[0] = 2;
            return p;
        }());
        std::set<uint32_t> tops;
        for (uint32_t i = 0; i < r.faces.size(); ++i)
            if (faceNormal(r, r.faces[i]).y > 0.9f) tops.insert(i);
        CHECK(tops.size() == 2);
        PolyMesh region = r, apart = r;
        extrudeFaces(region, tops, 1.0f, false);
        extrudeFaces(apart, tops, 1.0f, true);
        CHECK(closed(region) && near(volume(region), 4.0f));
        CHECK(region.faces.size() == 10 + 6);
        CHECK(apart.faces.size() == 10 + 8);
        // open edges of a plane grow outwards
        PolyMesh plane = makeShape(shape(ShapeKind::Plane, {1, 0, 1}));
        std::set<EdgeKey> border;
        for (EdgeKey e : allEdges(plane)) border.insert(e);
        const Selection grown = extrudeEdges(plane, {*border.begin()}, 0.5f);
        CHECK(plane.faces.size() == 2 && grown.edges.size() == 1);
        Vec3 a, b;
        bounds(plane, a, b);
        CHECK(near((b.x - a.x) * (b.z - a.z), 1.5f));
    }

    std::printf("bevel / subdivide / loop cut / connect / knife\n");
    {
        PolyMesh m = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        // the top front edge
        EdgeKey edge = 0;
        for (EdgeKey e : allEdges(m)) {
            const Vec3 a = m.points[edgeA(e)], b = m.points[edgeB(e)];
            if (near(a.y, 2) && near(b.y, 2) && near(a.z, 1) && near(b.z, 1)) edge = e;
        }
        CHECK(edge != 0);
        const Selection s = bevelEdges(m, {edge}, 0.25f);
        CHECK(s.faces.size() == 1);
        CHECK(m.faces.size() == 7);
        CHECK(closed(m));
        CHECK(near(volume(m), 8.0f - 0.5f * 0.25f * 0.25f * 2.0f));
        // two edges meeting in a corner
        PolyMesh m2 = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        std::set<EdgeKey> two;
        for (EdgeKey e : allEdges(m2)) {
            const Vec3 a = m2.points[edgeA(e)], b = m2.points[edgeB(e)];
            if (near(a.y, 2) && near(b.y, 2) && (near(a.z + b.z, 2) || near(a.x + b.x, 2))) two.insert(e);
        }
        CHECK(two.size() == 2);
        bevelEdges(m2, two, 0.2f);
        CHECK(closed(m2));
        CHECK(volume(m2) < 8.0f && volume(m2) > 7.8f);

        PolyMesh q = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        const Selection sub = subdivideFaces(q, {faceFacing(q, {0, 1, 0})});
        CHECK(sub.faces.size() == 4);
        CHECK(closed(q));
        CHECK(near(volume(q), 1.0f));

        PolyMesh cut = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        EdgeKey vertical = 0;
        for (EdgeKey e : allEdges(cut))
            if (std::abs(cut.points[edgeA(e)].y - cut.points[edgeB(e)].y) > 0.5f) vertical = e;
        const Selection loop = loopCut(cut, vertical, 0.5f);
        CHECK(loop.edges.size() == 4);
        CHECK(cut.faces.size() == 10);
        CHECK(closed(cut));
        CHECK(near(volume(cut), 1.0f));
        CHECK(edgeLoop(cut, *loop.edges.begin()).size() == 4);
        {
            const PolyMesh fresh = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
            EdgeKey v = 0;
            for (EdgeKey e : allEdges(fresh))
                if (std::abs(fresh.points[edgeA(e)].y - fresh.points[edgeB(e)].y) > 0.5f) v = e;
            CHECK(edgeRing(fresh, v).size() == 4);
            CHECK(edgeLoop(fresh, v).size() == 1);  // box corners join 3 faces: no loop
        }

        PolyMesh con = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        const uint32_t front = faceFacing(con, {0, 0, 1});
        Selection two2;
        const Face& f = con.faces[front];
        two2.edges.insert(edgeKey(f.v[0], f.v[1]));
        two2.edges.insert(edgeKey(f.v[2], f.v[3]));
        const Selection joined = connect(con, two2);
        CHECK(joined.edges.size() == 1);
        CHECK(con.faces.size() == 7 && closed(con));

        PolyMesh kn = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        const uint32_t kf = faceFacing(kn, {0, 0, 1});
        const Face& kface = kn.faces[kf];
        const Selection k = knife(kn, kf, edgeKey(kface.v[0], kface.v[1]), 0.3f, edgeKey(kface.v[1], kface.v[2]), 0.6f);
        CHECK(k.edges.size() == 1 && kn.faces.size() == 7 && closed(kn));
    }

    std::printf("merge / dissolve / delete / fill / bridge / weld / detach / mirror\n");
    {
        ShapeParams p = shape(ShapeKind::Box, {2, 1, 1});
        p.segments[0] = 2;
        PolyMesh m = makeShape(p);
        std::set<uint32_t> tops;
        for (uint32_t i = 0; i < m.faces.size(); ++i)
            if (faceNormal(m, m.faces[i]).y > 0.9f) tops.insert(i);
        const Selection merged = mergeFaces(m, tops);
        CHECK(merged.faces.size() == 1 && m.faces.size() == 9);
        CHECK(closed(m));

        PolyMesh d = makeShape(p);
        EdgeKey middle = 0;
        for (EdgeKey e : allEdges(d)) {
            const Vec3 a = d.points[edgeA(e)], b = d.points[edgeB(e)];
            if (near(a.x, 0) && near(b.x, 0) && near(a.y, 1) && near(b.y, 1)) middle = e;
        }
        dissolveEdges(d, {middle});
        CHECK(d.faces.size() == 9 && closed(d));

        PolyMesh h = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        deleteFaces(h, {faceFacing(h, {0, 1, 0})});
        CHECK(h.faces.size() == 5 && buildTopology(h).boundaryEdges == 4);
        const Selection filled = fillHoles(h, Selection{});
        CHECK(filled.faces.size() == 1 && closed(h) && near(volume(h), 1.0f));

        // bridge two open edges of two planes
        PolyMesh br = makeShape(shape(ShapeKind::Plane, {1, 0, 1}));
        PolyMesh other = br;
        translate(other, {0, 0, -2});
        append(br, other);
        EdgeKey e1 = 0, e2 = 0;
        for (EdgeKey e : allEdges(br)) {
            const Vec3 a = br.points[edgeA(e)], b = br.points[edgeB(e)];
            if (near(a.z, -0.5f) && near(b.z, -0.5f)) e1 = e;
            if (near(a.z, -1.5f) && near(b.z, -1.5f)) e2 = e;
        }
        const Selection bridged = bridgeEdges(br, e1, e2);
        CHECK(bridged.faces.size() == 1 && br.faces.size() == 3);
        CHECK(buildTopology(br).nonManifoldEdges == 0);
        CHECK(faceNormal(br, br.faces[*bridged.faces.begin()]).y > 0.9f);

        PolyMesh w = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        const Selection det = detachFaces(w, {0});
        CHECK(det.faces.size() == 1 && w.points.size() == 12);
        std::set<uint32_t> everything;
        for (uint32_t i = 0; i < w.points.size(); ++i) everything.insert(i);
        weldPoints(w, everything, 1e-4f);
        CHECK(w.points.size() == 8 && closed(w));

        PolyMesh half = makeShape([] {
            ShapeParams s = shape(ShapeKind::Box, {1, 1, 1});
            s.pivot = Pivot::Corner;
            return s;
        }());
        mirror(half, 0, 0.0f, true);
        CHECK(closed(half));
        CHECK(near(volume(half), 2.0f));
        CHECK(half.faces.size() == 10);
    }

    std::printf("booleans\n");
    {
        const PolyMesh a = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        PolyMesh b = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        translate(b, {1, 1, 1});
        const PolyMesh u = booleanOp(a, b, BooleanOp::Union);
        const PolyMesh s = booleanOp(a, b, BooleanOp::Subtract);
        const PolyMesh i = booleanOp(a, b, BooleanOp::Intersect);
        std::printf("  union %.3f (15), subtract %.3f (7), intersect %.3f (1); faces %zu / %zu / %zu\n", volume(u), volume(s), volume(i),
                    u.faces.size(), s.faces.size(), i.faces.size());
        CHECK(near(volume(u), 15.0f, 0.01f));
        CHECK(near(volume(s), 7.0f, 0.01f));
        CHECK(near(volume(i), 1.0f, 0.01f));
        // a hole through a wall
        const PolyMesh wall = makeShape(shape(ShapeKind::Box, {4, 3, 0.2f}));
        PolyMesh hole = makeShape(shape(ShapeKind::Box, {1, 2, 1}));
        const PolyMesh door = booleanOp(wall, hole, BooleanOp::Subtract);
        CHECK(near(volume(door), (12.0f - 2.0f) * 0.2f, 0.01f));
    }

    std::printf("imported triangles\n");
    {
        // a box as an importer writes it: 24 vertices (split per face), 12 triangles
        const MeshData tri = compile(makeShape(shape(ShapeKind::Box, {1, 1, 1})));
        ConvertReport r;
        const PolyMesh m = fromMeshData(tri, ConvertOptions{}, &r);
        CHECK(r.triangles == 12);
        CHECK(m.points.size() == 8);
        CHECK(m.faces.size() == 6);
        CHECK(r.boundaryEdges == 0 && r.nonManifoldEdges == 0);
        CHECK(near(volume(m), 1.0f));
        ConvertOptions keep;
        keep.mergeCoplanar = false;
        CHECK(fromMeshData(tri, keep).faces.size() == 12);
    }

    std::printf("picking\n");
    {
        const PolyMesh box = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        const RayHit hit = raycast(box, {0, 5, 0}, {0, -1, 0});
        CHECK(hit.hit() && near(hit.distance, 3.0f) && near(hit.normal.y, 1.0f));
        CHECK(!raycast(box, {5, 5, 5}, {0, 1, 0}).hit());
        CHECK(!raycast(box, {0, 1, 0}, {0, -1, 0}).hit());       // from inside: back faces
        CHECK(raycast(box, {0, 1, 0}, {0, -1, 0}, true).hit());  // unless two-sided
    }

    std::printf("round shapes\n");
    {
        PolyMesh c = makeShape(shape(ShapeKind::Cylinder, {2, 2, 2}));
        EdgeKey side = 0;
        for (EdgeKey e : allEdges(c))
            if (std::abs(c.points[edgeA(e)].y - c.points[edgeB(e)].y) > 1.0f) side = e;
        const Selection loop = loopCut(c, side, 0.25f);
        CHECK(loop.edges.size() == 16);  // around the whole cylinder
        CHECK(closed(c));
        std::set<uint32_t> all;
        for (uint32_t i = 0; i < c.faces.size(); ++i) all.insert(i);
        PolyMesh ext = c;
        extrudeFaces(ext, all, 0.1f, true);
        CHECK(closed(ext));
        PolyMesh ins = c;
        insetFaces(ins, all, 0.05f, true);
        CHECK(closed(ins));
        PolyMesh sub = c;
        subdivideFaces(sub, all);
        CHECK(closed(sub));
        PolyMesh tri = c;
        triangulateFaces(tri, all);
        CHECK(closed(tri) && near(volume(tri), volume(c)));
        PolyMesh notch = makeShape(shape(ShapeKind::Box, {1, 1, 1}));
        translate(notch, {1, 1.5f, 0});
        const PolyMesh carved = booleanOp(c, notch, BooleanOp::Subtract);
        CHECK(volume(carved) < volume(c) && volume(carved) > volume(c) - 0.6f);
        // every face of a box bevelled one edge loop at a time
        PolyMesh bx = makeShape(shape(ShapeKind::Box, {2, 2, 2}));
        std::set<EdgeKey> topEdges;
        for (EdgeKey e : allEdges(bx))
            if (near(bx.points[edgeA(e)].y, 2) && near(bx.points[edgeB(e)].y, 2)) topEdges.insert(e);
        bevelEdges(bx, topEdges, 0.2f);
        std::printf("  top edges bevelled: %zu faces, closed %d, volume %.3f\n", bx.faces.size(), closed(bx) ? 1 : 0, volume(bx));
        CHECK(closed(bx));
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
