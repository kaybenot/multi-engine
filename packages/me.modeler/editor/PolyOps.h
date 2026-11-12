#pragma once
// Editing operations on a PolyMesh: what the modeler's buttons and shortcuts do. Each works on
// the mesh in place and returns what should be selected afterwards (empty selection = failed
// or nothing to do). Indices of points and faces may change: never keep them across an
// operation, take the returned selection.
#include <set>
#include <string>
#include <vector>

#include "PolyMesh.h"

namespace me::modeler {

enum class ElementMode : uint8_t { Object, Vertex, Edge, Face };

struct Selection {
    std::set<uint32_t> points;
    std::set<EdgeKey> edges;
    std::set<uint32_t> faces;
    bool empty() const { return points.empty() && edges.empty() && faces.empty(); }
    void clear() { points.clear(), edges.clear(), faces.clear(); }
    // Every point the selection touches (of the selected faces / edges too).
    std::set<uint32_t> touchedPoints(const PolyMesh& m) const;
    // Drops what no longer exists (after undo or an operation elsewhere).
    void validate(const PolyMesh& m);
};

// Extrude: faces move out along their normal by `distance`, new side faces join them to where
// they were. `individual`: every face on its own; otherwise connected faces move as one region.
Selection extrudeFaces(PolyMesh& m, const std::set<uint32_t>& faces, float distance, bool individual);
// Boundary edges (of a plane, a hole) grow new faces outwards in their face's plane.
Selection extrudeEdges(PolyMesh& m, const std::set<EdgeKey>& edges, float distance);
// Inset: a smaller copy of the faces inside them, `amount` meters from their edges.
Selection insetFaces(PolyMesh& m, const std::set<uint32_t>& faces, float amount, bool individual);
// Bevel: edges become a strip of `width` (a chamfer), `segments` > 1 rounds it.
Selection bevelEdges(PolyMesh& m, const std::set<EdgeKey>& edges, float width, int segments = 1);
// Every face into four (quads) or into quads around its center (n-gons).
Selection subdivideFaces(PolyMesh& m, const std::set<uint32_t>& faces);
Selection triangulateFaces(PolyMesh& m, const std::set<uint32_t>& faces);
Selection flipFaces(PolyMesh& m, const std::set<uint32_t>& faces);
// Faces joined into one where they share edges (one plane or not).
Selection mergeFaces(PolyMesh& m, const std::set<uint32_t>& faces);
// Faces get their own points: they no longer share them with the rest of the mesh.
Selection detachFaces(PolyMesh& m, const std::set<uint32_t>& faces);
// Copies the faces out of the mesh (for a new object) and removes them from it.
PolyMesh extractFaces(PolyMesh& m, const std::set<uint32_t>& faces);
Selection deleteFaces(PolyMesh& m, const std::set<uint32_t>& faces);
Selection deleteEdges(PolyMesh& m, const std::set<EdgeKey>& edges);      // faces using them go
Selection deletePoints(PolyMesh& m, const std::set<uint32_t>& points);    // faces using them go
// Removes the edges, joining the two faces of each.
Selection dissolveEdges(PolyMesh& m, const std::set<EdgeKey>& edges);
// Points closer than `distance` become one (welding seams).
Selection weldPoints(PolyMesh& m, const std::set<uint32_t>& points, float distance);
// All the points become one, at their center.
Selection collapsePoints(PolyMesh& m, const std::set<uint32_t>& points);
// A new face between two boundary edges.
Selection bridgeEdges(PolyMesh& m, EdgeKey a, EdgeKey b);
// Holes (loops of boundary edges) get a face; the edges / points tell which holes.
Selection fillHoles(PolyMesh& m, const Selection& at);
// A new point on an edge (t = 0..1 from its first point) in every face using the edge.
uint32_t splitEdge(PolyMesh& m, EdgeKey edge, float t);
// Splits a face between two of its points (a new edge). False if they are neighbors or not in one face.
bool connectPoints(PolyMesh& m, uint32_t a, uint32_t b);
// Connect: points of one face get an edge between them; edges get a point in their middle,
// connected across the faces they share.
Selection connect(PolyMesh& m, const Selection& sel);
// Loop cut: a new edge loop across the ring of quads that `edge` belongs to, at t (0..1).
Selection loopCut(PolyMesh& m, EdgeKey edge, float t, int cuts = 1);
// Knife: a cut across one face from a point on one of its edges to a point on another.
Selection knife(PolyMesh& m, uint32_t face, EdgeKey from, float tFrom, EdgeKey to, float tTo);
// The edge loop / ring through an edge (quads only).
std::set<EdgeKey> edgeLoop(const PolyMesh& m, EdgeKey edge);
std::set<EdgeKey> edgeRing(const PolyMesh& m, EdgeKey edge);
// Faces around a face loop (quads): the strip through `face` across `edge`.
std::set<uint32_t> faceLoop(const PolyMesh& m, uint32_t face, EdgeKey edge);
// Selection grown by one ring of neighbors / shrunk by its border.
Selection growSelection(const PolyMesh& m, const Selection& s, ElementMode mode);
Selection shrinkSelection(const PolyMesh& m, const Selection& s, ElementMode mode);
// Faces of the same color and material / with about the same normal.
std::set<uint32_t> similarFaces(const PolyMesh& m, const std::set<uint32_t>& faces);
// Everything of one connected piece.
std::set<uint32_t> connectedFaces(const PolyMesh& m, const std::set<uint32_t>& faces);

// Mirror along an axis (0 x, 1 y, 2 z) through `plane` (a coordinate): the mirrored copy is
// added (`keepOriginal`) or replaces the mesh; points on the plane are welded.
void mirror(PolyMesh& m, int axis, float plane, bool keepOriginal);
// Appends another mesh (already in this mesh's space).
void append(PolyMesh& m, const PolyMesh& other);

// Boolean operations of two closed meshes (`b` already in a's space).
enum class BooleanOp : uint8_t { Union, Subtract, Intersect };
PolyMesh booleanOp(const PolyMesh& a, const PolyMesh& b, BooleanOp op);

}  // namespace me::modeler
