// The modeler's editing operations (see PolyOps.h).
#include "PolyOps.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace me::modeler {

namespace {

float len(Vec3 v) { return std::sqrt(dot(v, v)); }

uint32_t addPoint(PolyMesh& m, Vec3 p) {
    m.points.push_back(p);
    return static_cast<uint32_t>(m.points.size() - 1);
}

// A new face with the look (color, material, UV settings) of another one.
Face like(const Face& f, std::vector<uint32_t> corners) {
    Face g;
    g.v = std::move(corners);
    g.color = f.color;
    g.material = f.material;
    g.uvMode = f.uvMode == UvMode::Manual ? UvMode::World : f.uvMode;
    g.uvScale = f.uvScale;
    g.uvRotation = f.uvRotation;
    g.uvOffset = f.uvOffset;
    g.smooth = f.smooth;
    return g;
}

// Manual UVs follow corner edits: drop them when a face changes shape in ways we cannot follow.
void dropManualUv(Face& f) {
    if (f.uv.size() != f.v.size()) {
        f.uv.clear();
        if (f.uvMode == UvMode::Manual) f.uvMode = UvMode::World;
    }
}

int cornerOf(const Face& f, uint32_t point) {
    for (size_t i = 0; i < f.v.size(); ++i)
        if (f.v[i] == point) return static_cast<int>(i);
    return -1;
}

// Directed edges a->b of the given faces that no other face of the set uses (their region's border).
std::vector<std::pair<uint32_t, uint32_t>> borderEdges(const PolyMesh& m, const std::vector<uint32_t>& faces,
                                                       std::vector<uint32_t>* ownerFace = nullptr) {
    std::unordered_map<EdgeKey, int> count;
    for (uint32_t fi : faces) {
        const Face& f = m.faces[fi];
        for (size_t c = 0; c < f.v.size(); ++c) ++count[edgeKey(f.v[c], f.v[(c + 1) % f.v.size()])];
    }
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (uint32_t fi : faces) {
        const Face& f = m.faces[fi];
        for (size_t c = 0; c < f.v.size(); ++c) {
            const uint32_t a = f.v[c], b = f.v[(c + 1) % f.v.size()];
            if (count[edgeKey(a, b)] == 1) {
                out.push_back({a, b});
                if (ownerFace) ownerFace->push_back(fi);
            }
        }
    }
    return out;
}

// Groups of faces connected through shared edges.
std::vector<std::vector<uint32_t>> regions(const PolyMesh& m, const std::set<uint32_t>& faces) {
    std::unordered_map<EdgeKey, std::vector<uint32_t>> byEdge;
    for (uint32_t fi : faces) {
        const Face& f = m.faces[fi];
        for (size_t c = 0; c < f.v.size(); ++c) byEdge[edgeKey(f.v[c], f.v[(c + 1) % f.v.size()])].push_back(fi);
    }
    std::vector<std::vector<uint32_t>> out;
    std::set<uint32_t> seen;
    for (uint32_t start : faces) {
        if (seen.count(start)) continue;
        std::vector<uint32_t> group, stack{start};
        seen.insert(start);
        while (!stack.empty()) {
            const uint32_t fi = stack.back();
            stack.pop_back();
            group.push_back(fi);
            const Face& f = m.faces[fi];
            for (size_t c = 0; c < f.v.size(); ++c)
                for (uint32_t other : byEdge[edgeKey(f.v[c], f.v[(c + 1) % f.v.size()])])
                    if (seen.insert(other).second) stack.push_back(other);
        }
        std::sort(group.begin(), group.end());
        out.push_back(std::move(group));
    }
    return out;
}

// Removes unused points and broken faces, keeping a selection pointing at the same things.
void finish(PolyMesh& m, Selection& sel) {
    // faces: drop the broken ones
    std::vector<uint32_t> faceMap(m.faces.size(), UINT32_MAX);
    std::vector<Face> faces;
    for (uint32_t i = 0; i < m.faces.size(); ++i) {
        Face& f = m.faces[i];
        // repeated neighbors
        std::vector<uint32_t> v;
        std::vector<Vec2f> uv;
        for (size_t c = 0; c < f.v.size(); ++c) {
            if (!v.empty() && v.back() == f.v[c]) continue;
            v.push_back(f.v[c]);
            if (f.uv.size() == f.v.size()) uv.push_back(f.uv[c]);
        }
        while (v.size() > 1 && v.front() == v.back()) {
            v.pop_back();
            if (!uv.empty()) uv.pop_back();
        }
        f.v = std::move(v);
        f.uv = uv.size() == f.v.size() ? std::move(uv) : std::vector<Vec2f>{};
        dropManualUv(f);
        if (f.v.size() < 3) continue;
        faceMap[i] = static_cast<uint32_t>(faces.size());
        faces.push_back(std::move(f));
    }
    m.faces = std::move(faces);
    // points: drop unused
    std::vector<uint32_t> pointMap(m.points.size(), UINT32_MAX);
    std::vector<Vec3> points;
    for (Face& f : m.faces)
        for (uint32_t& i : f.v) {
            if (pointMap[i] == UINT32_MAX) {
                pointMap[i] = static_cast<uint32_t>(points.size());
                points.push_back(m.points[i]);
            }
            i = pointMap[i];
        }
    m.points = std::move(points);
    Selection out;
    for (uint32_t f : sel.faces)
        if (f < faceMap.size() && faceMap[f] != UINT32_MAX) out.faces.insert(faceMap[f]);
    for (uint32_t p : sel.points)
        if (p < pointMap.size() && pointMap[p] != UINT32_MAX) out.points.insert(pointMap[p]);
    for (EdgeKey e : sel.edges) {
        const uint32_t a = edgeA(e), b = edgeB(e);
        if (a < pointMap.size() && b < pointMap.size() && pointMap[a] != UINT32_MAX && pointMap[b] != UINT32_MAX)
            out.edges.insert(edgeKey(pointMap[a], pointMap[b]));
    }
    sel = std::move(out);
    sel.validate(m);
}

// The faces using an edge, with the corner each starts it at.
std::vector<EdgeUse> usesOf(const PolyMesh& m, EdgeKey e) {
    std::vector<EdgeUse> out;
    const uint32_t a = edgeA(e), b = edgeB(e);
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        const size_t k = f.v.size();
        for (uint32_t c = 0; c < k; ++c) {
            const uint32_t x = f.v[c], y = f.v[(c + 1) % k];
            if ((x == a && y == b) || (x == b && y == a)) out.push_back({fi, c});
        }
    }
    return out;
}

// Inserts points (in order from `from` to `to`) into every face that has the edge from-to.
void insertOnEdge(PolyMesh& m, uint32_t from, uint32_t to, const std::vector<uint32_t>& pts) {
    for (Face& f : m.faces) {
        const size_t k = f.v.size();
        for (size_t c = 0; c < k; ++c) {
            const uint32_t x = f.v[c], y = f.v[(c + 1) % k];
            if (!((x == from && y == to) || (x == to && y == from))) continue;
            std::vector<uint32_t> add = pts;
            if (x == to) std::reverse(add.begin(), add.end());
            std::vector<Vec2f> uvAdd;
            if (f.uv.size() == k) {
                const Vec2f u0 = f.uv[c], u1 = f.uv[(c + 1) % k];
                const Vec3 p0 = m.points[x], p1 = m.points[y];
                const float l = std::max(len(p1 - p0), 1e-9f);
                for (uint32_t p : add) {
                    const float t = len(m.points[p] - p0) / l;
                    uvAdd.push_back({u0.x + (u1.x - u0.x) * t, u0.y + (u1.y - u0.y) * t});
                }
                f.uv.insert(f.uv.begin() + static_cast<std::ptrdiff_t>(c + 1), uvAdd.begin(), uvAdd.end());
            }
            f.v.insert(f.v.begin() + static_cast<std::ptrdiff_t>(c + 1), add.begin(), add.end());
            break;
        }
    }
}

bool isConvex(const PolyMesh& m, const Face& f) {
    const Vec3 n = faceNormal(m, f);
    const size_t k = f.v.size();
    for (size_t i = 0; i < k; ++i) {
        const Vec3 p0 = m.points[f.v[(i + k - 1) % k]], p1 = m.points[f.v[i]], p2 = m.points[f.v[(i + 1) % k]];
        if (dot(cross(p1 - p0, p2 - p1), n) < -1e-7f) return false;
    }
    return true;
}

}  // namespace

// ============================================================================ selection

std::set<uint32_t> Selection::touchedPoints(const PolyMesh& m) const {
    std::set<uint32_t> out = points;
    for (EdgeKey e : edges) {
        out.insert(edgeA(e));
        out.insert(edgeB(e));
    }
    for (uint32_t f : faces)
        if (f < m.faces.size()) out.insert(m.faces[f].v.begin(), m.faces[f].v.end());
    return out;
}

void Selection::validate(const PolyMesh& m) {
    std::erase_if(points, [&](uint32_t p) { return p >= m.points.size(); });
    std::erase_if(faces, [&](uint32_t f) { return f >= m.faces.size(); });
    if (!edges.empty()) {
        const std::vector<EdgeKey> all = allEdges(m);
        std::erase_if(edges, [&](EdgeKey e) { return !std::binary_search(all.begin(), all.end(), e); });
    }
}

// ============================================================================ extrude / inset

Selection extrudeFaces(PolyMesh& m, const std::set<uint32_t>& faces, float distance, bool individual) {
    Selection sel;
    std::vector<std::vector<uint32_t>> groups;
    if (individual)
        for (uint32_t f : faces) groups.push_back({f});
    else
        groups = regions(m, faces);
    for (const auto& group : groups) {
        Vec3 n{};
        for (uint32_t fi : group) n = n + faceNormal(m, m.faces[fi]) * std::max(faceArea(m, m.faces[fi]), 1e-6f);
        n = normalize(n);
        std::vector<uint32_t> owners;
        const auto border = borderEdges(m, group, &owners);
        std::unordered_map<uint32_t, uint32_t> moved;
        for (uint32_t fi : group)
            for (uint32_t p : m.faces[fi].v)
                if (!moved.count(p)) moved[p] = addPoint(m, m.points[p] + n * distance);
        for (size_t i = 0; i < border.size(); ++i) {
            const auto [a, b] = border[i];
            m.faces.push_back(like(m.faces[owners[i]], {a, b, moved[b], moved[a]}));
            m.faces.back().smooth = 0;
        }
        for (uint32_t fi : group) {
            for (uint32_t& p : m.faces[fi].v) p = moved[p];
            sel.faces.insert(fi);
        }
    }
    finish(m, sel);
    return sel;
}

Selection extrudeEdges(PolyMesh& m, const std::set<EdgeKey>& edges, float distance) {
    Selection sel;
    struct Item {
        uint32_t a, b, face;
    };
    std::vector<Item> items;
    for (EdgeKey e : edges) {
        const auto uses = usesOf(m, e);
        if (uses.size() != 1) continue;  // only open edges grow
        const Face& f = m.faces[uses[0].face];
        items.push_back({f.v[uses[0].corner], f.v[(uses[0].corner + 1) % f.v.size()], uses[0].face});
    }
    if (items.empty()) return sel;
    std::unordered_map<uint32_t, Vec3> dir;
    for (const Item& it : items) {
        const Vec3 out = normalize(cross(m.points[it.b] - m.points[it.a], faceNormal(m, m.faces[it.face])));
        dir[it.a] = dir[it.a] + out;
        dir[it.b] = dir[it.b] + out;
    }
    std::unordered_map<uint32_t, uint32_t> moved;
    for (auto& [p, d] : dir) moved[p] = addPoint(m, m.points[p] + normalize(d) * distance);
    for (const Item& it : items) {
        m.faces.push_back(like(m.faces[it.face], {it.b, it.a, moved[it.a], moved[it.b]}));
        sel.edges.insert(edgeKey(moved[it.a], moved[it.b]));
    }
    finish(m, sel);
    return sel;
}

Selection insetFaces(PolyMesh& m, const std::set<uint32_t>& faces, float amount, bool individual) {
    Selection sel;
    std::vector<std::vector<uint32_t>> groups;
    if (individual)
        for (uint32_t f : faces) groups.push_back({f});
    else
        groups = regions(m, faces);
    for (const auto& group : groups) {
        std::vector<uint32_t> owners;
        const auto border = borderEdges(m, group, &owners);
        // per border point: the inward direction of its incoming and outgoing border edges
        std::unordered_map<uint32_t, Vec3> inDir, outDir;
        for (size_t i = 0; i < border.size(); ++i) {
            const auto [a, b] = border[i];
            const Vec3 n = faceNormal(m, m.faces[owners[i]]);
            const Vec3 inward = normalize(cross(n, m.points[b] - m.points[a]));
            outDir[a] = inward;  // a->b leaves a
            inDir[b] = inward;   // a->b arrives at b
        }
        std::unordered_map<uint32_t, uint32_t> inner;
        for (const auto& [p, d1] : inDir) {
            const Vec3 d2 = outDir.count(p) ? outDir[p] : d1;
            Vec3 d = d1 + d2;
            if (lengthSq(d) < 1e-8f) d = d1;
            d = normalize(d);
            const float c = std::max(dot(d, d1), 0.2f);  // longer at sharp corners, so edges stay `amount` apart
            inner[p] = addPoint(m, m.points[p] + d * (amount / c));
        }
        for (size_t i = 0; i < border.size(); ++i) {
            const auto [a, b] = border[i];
            m.faces.push_back(like(m.faces[owners[i]], {a, b, inner[b], inner[a]}));
        }
        for (uint32_t fi : group) {
            for (uint32_t& p : m.faces[fi].v)
                if (inner.count(p)) p = inner[p];
            sel.faces.insert(fi);
        }
    }
    finish(m, sel);
    return sel;
}

// ============================================================================ bevel

namespace {

// Chamfers one edge used by two faces. Returns the new face's index or UINT32_MAX.
uint32_t bevelOne(PolyMesh& m, EdgeKey e, float width) {
    const auto uses = usesOf(m, e);
    if (uses.size() != 2 || uses[0].face == uses[1].face) return UINT32_MAX;
    // F1 runs a->b, F2 runs b->a
    const uint32_t f1 = uses[0].face, f2 = uses[1].face;
    const Face& F1 = m.faces[f1];
    const Face& F2 = m.faces[f2];
    const size_t k1 = F1.v.size(), k2 = F2.v.size();
    const uint32_t c1 = uses[0].corner, c2 = uses[1].corner;
    const uint32_t a = F1.v[c1], b = F1.v[(c1 + 1) % k1];
    if (F2.v[c2] != b || F2.v[(c2 + 1) % k2] != a) return UINT32_MAX;  // flipped neighbor
    const uint32_t pa = F1.v[(c1 + k1 - 1) % k1], nb = F1.v[(c1 + 2) % k1];
    const uint32_t qa = F2.v[(c2 + 2) % k2], qb = F2.v[(c2 + k2 - 1) % k2];
    // slide along the face's other edge at the corner, far enough to be `width` from the edge line
    auto slide = [&](uint32_t from, uint32_t other, uint32_t toward) {
        const Vec3 p = m.points[from];
        const Vec3 along = m.points[toward] - p;
        const float l = len(along);
        const Vec3 edgeDir = normalize(m.points[other] - p);
        const Vec3 dirN = l > 1e-9f ? along * (1.0f / l) : Vec3{};
        const float s = std::sqrt(std::max(1e-6f, 1.0f - dot(edgeDir, dirN) * dot(edgeDir, dirN)));
        const float d = std::min(width / s, l * 0.45f);
        return p + dirN * d;
    };
    const uint32_t a1 = addPoint(m, slide(a, b, pa)), b1 = addPoint(m, slide(b, a, nb));
    const uint32_t a2 = addPoint(m, slide(a, b, qa)), b2 = addPoint(m, slide(b, a, qb));
    m.faces[f1].v[c1] = a1;
    m.faces[f1].v[(c1 + 1) % k1] = b1;
    m.faces[f2].v[c2] = b2;
    m.faces[f2].v[(c2 + 1) % k2] = a2;
    dropManualUv(m.faces[f1]);
    dropManualUv(m.faces[f2]);
    const Face look = m.faces[f1];
    // find the faces (other than F1 / F2) with a directed edge x->y
    auto faceWith = [&](uint32_t x, uint32_t y) -> int {
        for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
            if (fi == f1 || fi == f2) continue;
            const Face& f = m.faces[fi];
            for (size_t c = 0; c < f.v.size(); ++c)
                if (f.v[c] == x && f.v[(c + 1) % f.v.size()] == y) return static_cast<int>(fi);
        }
        return -1;
    };
    std::vector<Face> added;
    // corner a: G1 had a->pa, G2 had qa->a
    {
        const int g1 = faceWith(a, pa), g2 = faceWith(qa, a);
        if (g1 >= 0 && g1 == g2) {
            Face& g = m.faces[static_cast<size_t>(g1)];
            const int c = cornerOf(g, a);
            g.v[static_cast<size_t>(c)] = a2;
            g.v.insert(g.v.begin() + c + 1, a1);
            dropManualUv(g);
        } else {
            uint32_t y = UINT32_MAX, z = UINT32_MAX;
            if (g1 >= 0) {
                Face& g = m.faces[static_cast<size_t>(g1)];
                const int c = cornerOf(g, a);
                y = g.v[(static_cast<size_t>(c) + g.v.size() - 1) % g.v.size()];
                g.v[static_cast<size_t>(c)] = a1;
                dropManualUv(g);
            }
            if (g2 >= 0) {
                Face& g = m.faces[static_cast<size_t>(g2)];
                const int c = cornerOf(g, a);
                z = g.v[(static_cast<size_t>(c) + 1) % g.v.size()];
                g.v[static_cast<size_t>(c)] = a2;
                dropManualUv(g);
            }
            if (y != UINT32_MAX && z != UINT32_MAX) {
                if (y == z) added.push_back(like(look, {a1, y, a2}));
                else added.push_back(like(look, {a1, y, a, z, a2}));
            }
        }
    }
    // corner b: G1 had nb->b, G2 had b->qb
    {
        const int g1 = faceWith(nb, b), g2 = faceWith(b, qb);
        if (g1 >= 0 && g1 == g2) {
            Face& g = m.faces[static_cast<size_t>(g1)];
            const int c = cornerOf(g, b);
            g.v[static_cast<size_t>(c)] = b1;
            g.v.insert(g.v.begin() + c + 1, b2);
            dropManualUv(g);
        } else {
            uint32_t y = UINT32_MAX, z = UINT32_MAX;
            if (g1 >= 0) {
                Face& g = m.faces[static_cast<size_t>(g1)];
                const int c = cornerOf(g, b);
                y = g.v[(static_cast<size_t>(c) + 1) % g.v.size()];
                g.v[static_cast<size_t>(c)] = b1;
                dropManualUv(g);
            }
            if (g2 >= 0) {
                Face& g = m.faces[static_cast<size_t>(g2)];
                const int c = cornerOf(g, b);
                z = g.v[(static_cast<size_t>(c) + g.v.size() - 1) % g.v.size()];
                g.v[static_cast<size_t>(c)] = b2;
                dropManualUv(g);
            }
            if (y != UINT32_MAX && z != UINT32_MAX) {
                if (y == z) added.push_back(like(look, {b2, y, b1}));
                else added.push_back(like(look, {b2, z, b, y, b1}));
            }
        }
    }
    m.faces.push_back(like(look, {b1, a1, a2, b2}));
    const auto chamfer = static_cast<uint32_t>(m.faces.size() - 1);
    for (Face& f : added) m.faces.push_back(std::move(f));
    return chamfer;
}

}  // namespace

Selection bevelEdges(PolyMesh& m, const std::set<EdgeKey>& edges, float width, int /*segments*/) {
    Selection sel;
    // positions of the edges: corners shared with an edge done before have moved, so the later
    // edges are found again by where they were
    std::vector<std::pair<Vec3, Vec3>> wanted;
    for (EdgeKey e : edges) wanted.push_back({m.points[edgeA(e)], m.points[edgeB(e)]});
    for (const auto& [pa, pb] : wanted) {
        EdgeKey best = 0;
        float bestScore = 1e30f;
        const Vec3 dir = normalize(pb - pa);
        for (EdgeKey e : allEdges(m)) {
            Vec3 a = m.points[edgeA(e)], b = m.points[edgeB(e)];
            if (dot(normalize(b - a), dir) < 0) std::swap(a, b);
            if (std::abs(dot(normalize(b - a), dir)) < 0.98f) continue;
            const float score = len(a - pa) + len(b - pb);
            if (score < bestScore) bestScore = score, best = e;
        }
        if (bestScore > width * 4.0f + 1e-4f) continue;
        const uint32_t f = bevelOne(m, best, width);
        if (f != UINT32_MAX) sel.faces.insert(f);
    }
    finish(m, sel);
    return sel;
}

// ============================================================================ face operations

Selection subdivideFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    std::map<EdgeKey, uint32_t> mid;
    for (uint32_t fi : faces) {
        const Face& f = m.faces[fi];
        for (size_t c = 0; c < f.v.size(); ++c) {
            const EdgeKey e = edgeKey(f.v[c], f.v[(c + 1) % f.v.size()]);
            if (!mid.count(e)) mid[e] = addPoint(m, (m.points[edgeA(e)] + m.points[edgeB(e)]) * 0.5f);
        }
    }
    // every face (selected or not) gets the midpoints of its split edges
    for (const auto& [e, p] : mid) insertOnEdge(m, edgeA(e), edgeB(e), {p});
    std::vector<Face> next;
    std::vector<bool> chosen(m.faces.size(), false);
    for (uint32_t fi : faces) chosen[fi] = true;
    std::vector<uint32_t> newFaces;
    std::set<uint32_t> mids;
    for (const auto& [e, p] : mid) mids.insert(p);
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        if (!chosen[fi]) {
            next.push_back(std::move(f));
            continue;
        }
        // corners alternate original / midpoint now (an original corner first or second)
        const size_t k = f.v.size();
        std::vector<bool> isMid(k);
        for (size_t i = 0; i < k; ++i) isMid[i] = mids.count(f.v[i]) != 0;
        const uint32_t center = addPoint(m, faceCenter(m, f));
        for (size_t i = 0; i < k; ++i) {
            if (isMid[i]) continue;
            const uint32_t prev = f.v[(i + k - 1) % k], nextp = f.v[(i + 1) % k];
            newFaces.push_back(static_cast<uint32_t>(next.size()));
            next.push_back(like(f, {f.v[i], nextp, center, prev}));
        }
    }
    m.faces = std::move(next);
    for (uint32_t f : newFaces) sel.faces.insert(f);
    finish(m, sel);
    return sel;
}

Selection triangulateFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    std::vector<Face> next;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        if (!faces.count(fi) || f.v.size() <= 3) {
            if (faces.count(fi)) sel.faces.insert(static_cast<uint32_t>(next.size()));
            next.push_back(std::move(f));
            continue;
        }
        const std::vector<uint32_t> tris = triangulateFace(m, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            Face g = like(f, {f.v[tris[t]], f.v[tris[t + 1]], f.v[tris[t + 2]]});
            if (f.uv.size() == f.v.size()) {
                g.uv = {f.uv[tris[t]], f.uv[tris[t + 1]], f.uv[tris[t + 2]]};
                g.uvMode = UvMode::Manual;
            }
            sel.faces.insert(static_cast<uint32_t>(next.size()));
            next.push_back(std::move(g));
        }
    }
    m.faces = std::move(next);
    finish(m, sel);
    return sel;
}

Selection flipFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    for (uint32_t fi : faces) {
        if (fi >= m.faces.size()) continue;
        Face& f = m.faces[fi];
        std::reverse(f.v.begin(), f.v.end());
        std::reverse(f.uv.begin(), f.uv.end());
        sel.faces.insert(fi);
    }
    return sel;
}

namespace {

// The border of a region as closed loops (directed like its faces).
std::vector<std::vector<uint32_t>> borderLoops(const std::vector<std::pair<uint32_t, uint32_t>>& border) {
    std::unordered_map<uint32_t, std::vector<uint32_t>> next;
    for (const auto& [a, b] : border) next[a].push_back(b);
    std::vector<std::vector<uint32_t>> loops;
    std::set<std::pair<uint32_t, uint32_t>> used;
    for (const auto& [a, b] : border) {
        if (used.count({a, b})) continue;
        std::vector<uint32_t> loop{a};
        uint32_t cur = a, to = b;
        used.insert({a, b});
        size_t guard = 0;
        while (to != a && guard++ < border.size() + 2) {
            loop.push_back(to);
            uint32_t nxt = UINT32_MAX;
            for (uint32_t c : next[to])
                if (!used.count({to, c})) {
                    nxt = c;
                    break;
                }
            if (nxt == UINT32_MAX) break;
            used.insert({to, nxt});
            cur = to;
            to = nxt;
        }
        (void)cur;
        if (to == a && loop.size() >= 3) loops.push_back(std::move(loop));
    }
    return loops;
}

}  // namespace

Selection mergeFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    std::vector<bool> drop(m.faces.size(), false);
    std::vector<Face> merged;
    for (const auto& group : regions(m, faces)) {
        if (group.size() < 2) continue;
        const auto loops = borderLoops(borderEdges(m, group));
        if (loops.size() != 1) continue;  // a ring of faces (a hole inside) stays
        for (uint32_t fi : group) drop[fi] = true;
        merged.push_back(like(m.faces[group[0]], loops[0]));
    }
    std::vector<Face> next;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
        if (!drop[fi]) next.push_back(std::move(m.faces[fi]));
    for (Face& f : merged) {
        sel.faces.insert(static_cast<uint32_t>(next.size()));
        next.push_back(std::move(f));
    }
    m.faces = std::move(next);
    finish(m, sel);
    return sel;
}

Selection detachFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    std::set<uint32_t> inside, outside;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
        for (uint32_t p : m.faces[fi].v) (faces.count(fi) ? inside : outside).insert(p);
    std::unordered_map<uint32_t, uint32_t> copy;
    for (uint32_t p : inside)
        if (outside.count(p)) copy[p] = addPoint(m, m.points[p]);
    for (uint32_t fi : faces) {
        for (uint32_t& p : m.faces[fi].v)
            if (copy.count(p)) p = copy[p];
        sel.faces.insert(fi);
    }
    finish(m, sel);
    return sel;
}

PolyMesh extractFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    PolyMesh out;
    out.points = m.points;
    for (uint32_t fi : faces)
        if (fi < m.faces.size()) out.faces.push_back(m.faces[fi]);
    cleanup(out);
    deleteFaces(m, faces);
    return out;
}

Selection deleteFaces(PolyMesh& m, const std::set<uint32_t>& faces) {
    Selection sel;
    std::vector<Face> next;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
        if (!faces.count(fi)) next.push_back(std::move(m.faces[fi]));
    m.faces = std::move(next);
    finish(m, sel);
    return sel;
}

Selection deleteEdges(PolyMesh& m, const std::set<EdgeKey>& edges) {
    std::set<uint32_t> faces;
    for (EdgeKey e : edges)
        for (const EdgeUse& u : usesOf(m, e)) faces.insert(u.face);
    return deleteFaces(m, faces);
}

Selection deletePoints(PolyMesh& m, const std::set<uint32_t>& points) {
    std::set<uint32_t> faces;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
        for (uint32_t p : m.faces[fi].v)
            if (points.count(p)) faces.insert(fi);
    return deleteFaces(m, faces);
}

Selection dissolveEdges(PolyMesh& m, const std::set<EdgeKey>& edges) {
    Selection sel;
    // faces joined through the dissolved edges become one group each
    std::set<uint32_t> involved;
    for (EdgeKey e : edges) {
        const auto uses = usesOf(m, e);
        if (uses.size() == 2 && uses[0].face != uses[1].face)
            for (const EdgeUse& u : uses) involved.insert(u.face);
    }
    // regions only through the chosen edges
    std::unordered_map<uint32_t, uint32_t> parent;
    std::function<uint32_t(uint32_t)> root = [&](uint32_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    for (uint32_t f : involved) parent[f] = f;
    for (EdgeKey e : edges) {
        const auto uses = usesOf(m, e);
        if (uses.size() == 2 && uses[0].face != uses[1].face) parent[root(uses[0].face)] = root(uses[1].face);
    }
    std::map<uint32_t, std::vector<uint32_t>> groups;
    for (uint32_t f : involved) groups[root(f)].push_back(f);
    std::vector<bool> drop(m.faces.size(), false);
    std::vector<Face> merged;
    for (auto& [r, group] : groups) {
        const auto loops = borderLoops(borderEdges(m, group));
        if (loops.size() != 1) continue;
        for (uint32_t fi : group) drop[fi] = true;
        merged.push_back(like(m.faces[group[0]], loops[0]));
    }
    std::vector<Face> next;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
        if (!drop[fi]) next.push_back(std::move(m.faces[fi]));
    for (Face& f : merged) {
        sel.faces.insert(static_cast<uint32_t>(next.size()));
        next.push_back(std::move(f));
    }
    m.faces = std::move(next);
    finish(m, sel);
    return sel;
}

Selection weldPoints(PolyMesh& m, const std::set<uint32_t>& points, float distance) {
    Selection sel;
    std::vector<Vec3> where;
    for (uint32_t p : points)
        if (p < m.points.size()) where.push_back(m.points[p]);
    weld(m, distance, &points);
    for (uint32_t i = 0; i < m.points.size(); ++i)
        for (const Vec3& w : where)
            if (distanceSq(m.points[i], w) <= distance * distance + 1e-12f) {
                sel.points.insert(i);
                break;
            }
    return sel;
}

Selection collapsePoints(PolyMesh& m, const std::set<uint32_t>& points) {
    Selection sel;
    if (points.size() < 2) return sel;
    Vec3 c{};
    for (uint32_t p : points) c = c + m.points[p];
    c = c * (1.0f / static_cast<float>(points.size()));
    const uint32_t target = *points.begin();
    m.points[target] = c;
    for (Face& f : m.faces)
        for (uint32_t& p : f.v)
            if (points.count(p)) p = target;
    sel.points.insert(target);
    finish(m, sel);
    return sel;
}

Selection bridgeEdges(PolyMesh& m, EdgeKey ea, EdgeKey eb) {
    Selection sel;
    const auto ua = usesOf(m, ea), ub = usesOf(m, eb);
    if (ua.size() != 1 || ub.size() != 1 || ea == eb) return sel;
    const Face& fa = m.faces[ua[0].face];
    const Face& fb = m.faces[ub[0].face];
    const uint32_t p = fa.v[ua[0].corner], q = fa.v[(ua[0].corner + 1) % fa.v.size()];
    const uint32_t r = fb.v[ub[0].corner], s = fb.v[(ub[0].corner + 1) % fb.v.size()];
    std::vector<uint32_t> corners{q, p, s, r};
    if (p == s) corners = {q, p, r};
    else if (q == r) corners = {q, p, s};
    m.faces.push_back(like(fa, corners));
    sel.faces.insert(static_cast<uint32_t>(m.faces.size() - 1));
    finish(m, sel);
    return sel;
}

Selection fillHoles(PolyMesh& m, const Selection& at) {
    Selection sel;
    std::vector<uint32_t> all(m.faces.size());
    for (uint32_t i = 0; i < all.size(); ++i) all[i] = i;
    std::vector<uint32_t> owners;
    const auto border = borderEdges(m, all, &owners);
    std::vector<std::pair<uint32_t, uint32_t>> reversed;
    for (const auto& [a, b] : border) reversed.push_back({b, a});
    const std::set<uint32_t> touched = at.touchedPoints(m);
    for (const auto& loop : borderLoops(reversed)) {
        bool wanted = touched.empty();
        for (uint32_t p : loop) wanted |= touched.count(p) != 0;
        if (!wanted) continue;
        // look of a face around the hole
        const Face* look = nullptr;
        for (size_t i = 0; i < border.size() && !look; ++i)
            if (border[i].first == loop[0] || border[i].second == loop[0]) look = &m.faces[owners[i]];
        Face f = look ? like(*look, loop) : Face{};
        if (!look) f.v = loop;
        m.faces.push_back(std::move(f));
        sel.faces.insert(static_cast<uint32_t>(m.faces.size() - 1));
    }
    finish(m, sel);
    return sel;
}

uint32_t splitEdge(PolyMesh& m, EdgeKey e, float t) {
    const uint32_t a = edgeA(e), b = edgeB(e);
    if (a >= m.points.size() || b >= m.points.size()) return UINT32_MAX;
    const uint32_t p = addPoint(m, lerp(m.points[a], m.points[b], std::clamp(t, 0.0f, 1.0f)));
    insertOnEdge(m, a, b, {p});
    return p;
}

bool connectPoints(PolyMesh& m, uint32_t a, uint32_t b) {
    if (a == b) return false;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        const int ca = cornerOf(f, a), cb = cornerOf(f, b);
        if (ca < 0 || cb < 0) continue;
        const size_t k = f.v.size();
        const size_t ia = static_cast<size_t>(ca), ib = static_cast<size_t>(cb);
        if ((ia + 1) % k == ib || (ib + 1) % k == ia) continue;  // neighbors: already an edge
        Face f1 = like(f, {}), f2 = like(f, {});
        const bool uv = f.uv.size() == k;
        for (size_t i = ia;; i = (i + 1) % k) {
            f1.v.push_back(f.v[i]);
            if (uv) f1.uv.push_back(f.uv[i]);
            if (i == ib) break;
        }
        for (size_t i = ib;; i = (i + 1) % k) {
            f2.v.push_back(f.v[i]);
            if (uv) f2.uv.push_back(f.uv[i]);
            if (i == ia) break;
        }
        if (uv) f1.uvMode = f2.uvMode = UvMode::Manual;
        m.faces[fi] = std::move(f1);
        m.faces.push_back(std::move(f2));
        return true;
    }
    return false;
}

Selection connect(PolyMesh& m, const Selection& s) {
    Selection sel;
    std::set<uint32_t> pts = s.points;
    for (EdgeKey e : s.edges) {
        const uint32_t p = splitEdge(m, e, 0.5f);
        if (p != UINT32_MAX) pts.insert(p);
    }
    // per face: the chosen points in it, connected in pairs around the face
    const size_t faceCount = m.faces.size();
    for (uint32_t fi = 0; fi < faceCount; ++fi) {
        std::vector<uint32_t> in;
        for (uint32_t p : m.faces[fi].v)
            if (pts.count(p)) in.push_back(p);
        if (in.size() == 2 && connectPoints(m, in[0], in[1])) sel.edges.insert(edgeKey(in[0], in[1]));
        else if (in.size() > 2) {
            // around a new point in the middle
            const Face f = m.faces[fi];
            const uint32_t c = addPoint(m, faceCenter(m, f));
            const size_t k = f.v.size();
            std::vector<size_t> at;
            for (size_t i = 0; i < k; ++i)
                if (pts.count(f.v[i])) at.push_back(i);
            bool first = true;
            for (size_t j = 0; j < at.size(); ++j) {
                const size_t from = at[j], to = at[(j + 1) % at.size()];
                std::vector<uint32_t> corners;
                for (size_t i = from;; i = (i + 1) % k) {
                    corners.push_back(f.v[i]);
                    if (i == to) break;
                }
                corners.push_back(c);
                Face g = like(f, corners);
                if (first) m.faces[fi] = std::move(g), first = false;
                else m.faces.push_back(std::move(g));
                sel.edges.insert(edgeKey(f.v[from], c));
            }
        }
    }
    finish(m, sel);
    return sel;
}

// ============================================================================ loops and rings

namespace {

// Ring of edges through quads, each directed so that `t` means the same side everywhere.
// closed: the ring came back to its start.
std::vector<std::pair<uint32_t, uint32_t>> ringOf(const PolyMesh& m, EdgeKey start, bool* closed = nullptr) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    const auto uses = usesOf(m, start);
    if (uses.empty()) return out;
    const Face& f0 = m.faces[uses[0].face];
    const uint32_t u = f0.v[uses[0].corner], v = f0.v[(uses[0].corner + 1) % f0.v.size()];
    std::set<EdgeKey> seen{start};
    bool isClosed = false;
    // walk through quads: from directed edge x->y in quad q, the opposite edge goes (y+1)->(y+2)
    // reversed to keep `t` on the same side: from q.v[c+3] to q.v[c+2]
    auto walk = [&](uint32_t x, uint32_t y, uint32_t face, std::vector<std::pair<uint32_t, uint32_t>>& list) {
        uint32_t cx = x, cy = y, cf = face;
        for (size_t guard = 0; guard < m.faces.size() + 1; ++guard) {
            const Face& q = m.faces[cf];
            if (q.v.size() != 4) return;
            const int c = cornerOf(q, cx);
            if (c < 0 || q.v[(static_cast<size_t>(c) + 1) % 4] != cy) return;
            const uint32_t w = q.v[(static_cast<size_t>(c) + 2) % 4], z = q.v[(static_cast<size_t>(c) + 3) % 4];
            // opposite edge w->z in q; aligned with x->y it runs z->w
            const EdgeKey k = edgeKey(z, w);
            if (seen.count(k)) {
                if (k == start) isClosed = true;
                return;
            }
            seen.insert(k);
            list.push_back({z, w});
            // the next quad uses w->z
            int nextFace = -1;
            for (const EdgeUse& eu : usesOf(m, k))
                if (eu.face != cf) nextFace = static_cast<int>(eu.face);
            if (nextFace < 0) return;
            // the neighbor runs z->w (the reverse of q's w->z), which is aligned with x->y
            cx = z;
            cy = w;
            cf = static_cast<uint32_t>(nextFace);
        }
    };
    std::vector<std::pair<uint32_t, uint32_t>> forward, backward;
    walk(u, v, uses[0].face, forward);
    if (!isClosed && uses.size() > 1) walk(v, u, uses[1].face, backward);
    // forward pairs are aligned with (u, v); backward ones with (v, u): flip them
    for (auto it = backward.rbegin(); it != backward.rend(); ++it) out.push_back({it->second, it->first});
    out.push_back({u, v});
    for (const auto& p : forward) out.push_back(p);
    if (closed) *closed = isClosed;
    return out;
}

}  // namespace

std::set<EdgeKey> edgeRing(const PolyMesh& m, EdgeKey edge) {
    std::set<EdgeKey> out;
    for (const auto& [a, b] : ringOf(m, edge)) out.insert(edgeKey(a, b));
    return out;
}

std::set<EdgeKey> edgeLoop(const PolyMesh& m, EdgeKey edge) {
    std::set<EdgeKey> out{edge};
    const Topology topo = buildTopology(m);
    // at point p coming along edge e: the edge continuing straight on, if p joins exactly 4 quads
    auto continueAt = [&](uint32_t p, EdgeKey e) -> EdgeKey {
        if (p >= topo.facesOfPoint.size() || topo.facesOfPoint[p].size() != 4) return 0;
        std::set<EdgeKey> around;
        for (uint32_t fi : topo.facesOfPoint[p]) {
            const Face& f = m.faces[fi];
            if (f.v.size() != 4) return 0;
            const int c = cornerOf(f, p);
            around.insert(edgeKey(p, f.v[(static_cast<size_t>(c) + 1) % 4]));
            around.insert(edgeKey(p, f.v[(static_cast<size_t>(c) + 3) % 4]));
        }
        if (around.size() != 4) return 0;
        // the one sharing no face with e
        const auto* eu = topo.find(e);
        if (!eu) return 0;
        for (EdgeKey cand : around) {
            if (cand == e) continue;
            bool shares = false;
            const auto* cu = topo.find(cand);
            if (!cu) continue;
            for (const EdgeUse& x : *cu)
                for (const EdgeUse& y : *eu) shares |= x.face == y.face;
            if (!shares) return cand;
        }
        return 0;
    };
    for (int dir = 0; dir < 2; ++dir) {
        EdgeKey e = edge;
        uint32_t p = dir == 0 ? edgeB(edge) : edgeA(edge);
        for (size_t guard = 0; guard < m.faces.size() * 4 + 4; ++guard) {
            const EdgeKey next = continueAt(p, e);
            if (!next || out.count(next)) break;
            out.insert(next);
            p = edgeA(next) == p ? edgeB(next) : edgeA(next);
            e = next;
        }
    }
    return out;
}

std::set<uint32_t> faceLoop(const PolyMesh& m, uint32_t face, EdgeKey edge) {
    std::set<uint32_t> out;
    if (face >= m.faces.size()) return out;
    const auto ring = ringOf(m, edge);
    for (size_t i = 0; i + 1 < ring.size(); ++i) {
        const EdgeKey a = edgeKey(ring[i].first, ring[i].second), b = edgeKey(ring[i + 1].first, ring[i + 1].second);
        for (const EdgeUse& ua : usesOf(m, a))
            for (const EdgeUse& ub : usesOf(m, b))
                if (ua.face == ub.face) out.insert(ua.face);
    }
    out.insert(face);
    return out;
}

Selection loopCut(PolyMesh& m, EdgeKey edge, float t, int cuts) {
    Selection sel;
    cuts = std::clamp(cuts, 1, 32);
    bool closed = false;
    const auto ring = ringOf(m, edge, &closed);
    if (ring.empty()) return sel;
    // the ring's edges alternate direction relative to the walk; align each with its neighbor
    // so that the new points line up across every quad
    std::vector<std::pair<uint32_t, uint32_t>> aligned = ring;
    // new points on every ring edge, ordered from aligned.first
    std::vector<std::vector<uint32_t>> pts(aligned.size());
    for (size_t i = 0; i < aligned.size(); ++i) {
        const auto [a, b] = aligned[i];
        for (int c = 0; c < cuts; ++c) {
            const float s = cuts == 1 ? std::clamp(t, 0.02f, 0.98f) : static_cast<float>(c + 1) / (cuts + 1);
            pts[i].push_back(addPoint(m, lerp(m.points[a], m.points[b], s)));
        }
        insertOnEdge(m, a, b, pts[i]);
    }
    // connect the matching points across each quad between neighbors in the ring
    const size_t n = aligned.size();
    for (size_t i = 0; i + 1 < n + (closed ? 1 : 0); ++i) {
        const size_t j = (i + 1) % n;
        for (int c = 0; c < cuts; ++c) {
            const uint32_t p = pts[i][static_cast<size_t>(c)], q = pts[j][static_cast<size_t>(c)];
            if (connectPoints(m, p, q)) sel.edges.insert(edgeKey(p, q));
            else if (connectPoints(m, p, pts[j][static_cast<size_t>(cuts - 1 - c)]))
                sel.edges.insert(edgeKey(p, pts[j][static_cast<size_t>(cuts - 1 - c)]));
        }
    }
    finish(m, sel);
    return sel;
}

Selection knife(PolyMesh& m, uint32_t face, EdgeKey from, float tFrom, EdgeKey to, float tTo) {
    Selection sel;
    if (face >= m.faces.size() || from == to) return sel;
    const uint32_t p = splitEdge(m, from, tFrom);
    const uint32_t q = splitEdge(m, to, tTo);
    if (p == UINT32_MAX || q == UINT32_MAX) return sel;
    if (connectPoints(m, p, q)) sel.edges.insert(edgeKey(p, q));
    finish(m, sel);
    return sel;
}

// ============================================================================ selection helpers

Selection growSelection(const PolyMesh& m, const Selection& s, ElementMode mode) {
    Selection out = s;
    const std::set<uint32_t> touched = s.touchedPoints(m);
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        bool near = false;
        for (uint32_t p : f.v) near |= touched.count(p) != 0;
        if (!near) continue;
        if (mode == ElementMode::Face) out.faces.insert(fi);
        else if (mode == ElementMode::Vertex) out.points.insert(f.v.begin(), f.v.end());
        else
            for (size_t c = 0; c < f.v.size(); ++c) out.edges.insert(edgeKey(f.v[c], f.v[(c + 1) % f.v.size()]));
    }
    return out;
}

Selection shrinkSelection(const PolyMesh& m, const Selection& s, ElementMode mode) {
    Selection out = s;
    if (mode == ElementMode::Face) {
        std::vector<uint32_t> faces(s.faces.begin(), s.faces.end());
        std::set<uint32_t> borderPts;
        for (const auto& [a, b] : borderEdges(m, faces)) borderPts.insert(a), borderPts.insert(b);
        // also points shared with unselected faces
        for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
            if (!s.faces.count(fi))
                for (uint32_t p : m.faces[fi].v) borderPts.insert(p);
        std::erase_if(out.faces, [&](uint32_t fi) {
            for (uint32_t p : m.faces[fi].v)
                if (borderPts.count(p)) return true;
            return false;
        });
    } else if (mode == ElementMode::Vertex) {
        // points with a neighbor outside the selection go
        std::set<uint32_t> drop;
        for (const Face& f : m.faces)
            for (size_t c = 0; c < f.v.size(); ++c) {
                const uint32_t a = f.v[c], b = f.v[(c + 1) % f.v.size()];
                if (s.points.count(a) && !s.points.count(b)) drop.insert(a);
                if (s.points.count(b) && !s.points.count(a)) drop.insert(b);
            }
        for (uint32_t p : drop) out.points.erase(p);
    } else {
        std::map<uint32_t, int> count;
        for (EdgeKey e : s.edges) ++count[edgeA(e)], ++count[edgeB(e)];
        std::erase_if(out.edges, [&](EdgeKey e) { return count[edgeA(e)] < 2 || count[edgeB(e)] < 2; });
    }
    return out;
}

std::set<uint32_t> similarFaces(const PolyMesh& m, const std::set<uint32_t>& faces) {
    std::set<uint32_t> out;
    for (uint32_t s : faces) {
        if (s >= m.faces.size()) continue;
        const Face& ref = m.faces[s];
        const Vec3 n = faceNormal(m, ref);
        for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
            const Face& f = m.faces[fi];
            if (f.color == ref.color && f.material == ref.material && dot(faceNormal(m, f), n) > 0.985f) out.insert(fi);
        }
    }
    return out;
}

std::set<uint32_t> connectedFaces(const PolyMesh& m, const std::set<uint32_t>& faces) {
    std::set<uint32_t> out;
    const Topology topo = buildTopology(m);
    std::vector<uint32_t> stack(faces.begin(), faces.end());
    while (!stack.empty()) {
        const uint32_t fi = stack.back();
        stack.pop_back();
        if (fi >= m.faces.size() || !out.insert(fi).second) continue;
        for (uint32_t p : m.faces[fi].v)
            for (uint32_t other : topo.facesOfPoint[p])
                if (!out.count(other)) stack.push_back(other);
    }
    return out;
}

// ============================================================================ whole mesh

void append(PolyMesh& m, const PolyMesh& other) {
    const auto base = static_cast<uint32_t>(m.points.size());
    m.points.insert(m.points.end(), other.points.begin(), other.points.end());
    for (Face f : other.faces) {
        for (uint32_t& p : f.v) p += base;
        m.faces.push_back(std::move(f));
    }
    m.shape.reset();
}

void mirror(PolyMesh& m, int axis, float plane, bool keepOriginal) {
    axis = std::clamp(axis, 0, 2);
    auto coord = [&](Vec3& p) -> float& { return axis == 0 ? p.x : axis == 1 ? p.y : p.z; };
    PolyMesh copy = m;
    if (keepOriginal) {
        // faces lying on the mirror plane would end up inside: remove them from both halves
        std::set<uint32_t> onPlane;
        for (uint32_t fi = 0; fi < copy.faces.size(); ++fi) {
            bool all = true;
            for (uint32_t p : copy.faces[fi].v) all &= std::abs(coord(copy.points[p]) - plane) < 1e-4f;
            if (all) onPlane.insert(fi);
        }
        deleteFaces(copy, onPlane);
        deleteFaces(m, onPlane);
    }
    for (Vec3& p : copy.points) coord(p) = 2.0f * plane - coord(p);
    for (Face& f : copy.faces) {
        std::reverse(f.v.begin(), f.v.end());
        std::reverse(f.uv.begin(), f.uv.end());
    }
    if (!keepOriginal) {
        copy.shape.reset();
        m = std::move(copy);
        return;
    }
    append(m, copy);
    std::set<uint32_t> seam;
    for (uint32_t i = 0; i < m.points.size(); ++i)
        if (std::abs(coord(m.points[i]) - plane) < 1e-4f) seam.insert(i);
    weld(m, 1e-4f, &seam);
}

// ============================================================================ booleans (BSP)
// The classic BSP-tree approach (Evan Wallace's csg.js): each mesh becomes a tree of planes,
// each clips away what of the other lies inside / outside it. Polygons carry their face's look.

namespace {

constexpr float kEps = 1e-5f;

struct CsgVertex {
    Vec3 p;
    Vec2f uv;
};
struct CsgPoly {
    std::vector<CsgVertex> v;
    Vec3 n;
    float w = 0;
    int look = 0;  // index into the looks of both meshes
};

CsgPoly makePoly(std::vector<CsgVertex> v, int look) {
    CsgPoly p;
    p.v = std::move(v);
    p.look = look;
    Vec3 n{};
    for (size_t i = 0; i < p.v.size(); ++i) {
        const Vec3 a = p.v[i].p, b = p.v[(i + 1) % p.v.size()].p;
        n.x += (a.y - b.y) * (a.z + b.z);
        n.y += (a.z - b.z) * (a.x + b.x);
        n.z += (a.x - b.x) * (a.y + b.y);
    }
    p.n = normalize(n);
    p.w = dot(p.n, p.v[0].p);
    return p;
}

void flip(CsgPoly& p) {
    std::reverse(p.v.begin(), p.v.end());
    p.n = p.n * -1.0f;
    p.w = -p.w;
}

struct Plane {
    Vec3 n;
    float w = 0;
};

void splitPoly(const Plane& pl, const CsgPoly& poly, std::vector<CsgPoly>& coFront, std::vector<CsgPoly>& coBack, std::vector<CsgPoly>& front,
               std::vector<CsgPoly>& back) {
    enum { Coplanar = 0, Front = 1, Back = 2, Spanning = 3 };
    int type = 0;
    std::vector<int> types;
    types.reserve(poly.v.size());
    for (const CsgVertex& v : poly.v) {
        const float t = dot(pl.n, v.p) - pl.w;
        const int ty = t < -kEps ? Back : t > kEps ? Front : Coplanar;
        type |= ty;
        types.push_back(ty);
    }
    switch (type) {
        case Coplanar: (dot(pl.n, poly.n) > 0 ? coFront : coBack).push_back(poly); break;
        case Front: front.push_back(poly); break;
        case Back: back.push_back(poly); break;
        default: {
            std::vector<CsgVertex> f, b;
            const size_t k = poly.v.size();
            for (size_t i = 0; i < k; ++i) {
                const size_t j = (i + 1) % k;
                const int ti = types[i], tj = types[j];
                const CsgVertex& vi = poly.v[i];
                const CsgVertex& vj = poly.v[j];
                if (ti != Back) f.push_back(vi);
                if (ti != Front) b.push_back(vi);
                if ((ti | tj) == Spanning) {
                    const float t = (pl.w - dot(pl.n, vi.p)) / dot(pl.n, vj.p - vi.p);
                    const CsgVertex mid{lerp(vi.p, vj.p, t), {vi.uv.x + (vj.uv.x - vi.uv.x) * t, vi.uv.y + (vj.uv.y - vi.uv.y) * t}};
                    f.push_back(mid);
                    b.push_back(mid);
                }
            }
            if (f.size() >= 3) {
                CsgPoly p = poly;
                p.v = std::move(f);
                front.push_back(std::move(p));
            }
            if (b.size() >= 3) {
                CsgPoly p = poly;
                p.v = std::move(b);
                back.push_back(std::move(p));
            }
        }
    }
}

struct Node {
    bool hasPlane = false;
    Plane plane;
    std::unique_ptr<Node> front, back;
    std::vector<CsgPoly> polys;

    void invert() {
        for (CsgPoly& p : polys) flip(p);
        plane.n = plane.n * -1.0f;
        plane.w = -plane.w;
        if (front) front->invert();
        if (back) back->invert();
        std::swap(front, back);
    }
    std::vector<CsgPoly> clip(const std::vector<CsgPoly>& in) const {
        if (!hasPlane) return in;
        std::vector<CsgPoly> f, b;
        for (const CsgPoly& p : in) splitPoly(plane, p, f, b, f, b);
        if (front) f = front->clip(f);
        if (back) b = back->clip(b);
        else b.clear();
        f.insert(f.end(), b.begin(), b.end());
        return f;
    }
    void clipTo(const Node& other) {
        polys = other.clip(polys);
        if (front) front->clipTo(other);
        if (back) back->clipTo(other);
    }
    void all(std::vector<CsgPoly>& out) const {
        out.insert(out.end(), polys.begin(), polys.end());
        if (front) front->all(out);
        if (back) back->all(out);
    }
    void build(const std::vector<CsgPoly>& in) {
        if (in.empty()) return;
        if (!hasPlane) {
            plane = {in[0].n, in[0].w};
            hasPlane = true;
        }
        std::vector<CsgPoly> f, b;
        for (const CsgPoly& p : in) splitPoly(plane, p, polys, polys, f, b);
        if (!f.empty()) {
            if (!front) front = std::make_unique<Node>();
            front->build(f);
        }
        if (!b.empty()) {
            if (!back) back = std::make_unique<Node>();
            back->build(b);
        }
    }
};

std::vector<CsgPoly> toPolys(const PolyMesh& m, int lookBase) {
    std::vector<CsgPoly> out;
    for (size_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        const bool uv = f.uv.size() == f.v.size();
        auto vert = [&](size_t c) { return CsgVertex{m.points[f.v[c]], uv ? f.uv[c] : Vec2f{}}; };
        if (isConvex(m, f)) {
            std::vector<CsgVertex> v;
            for (size_t c = 0; c < f.v.size(); ++c) v.push_back(vert(c));
            out.push_back(makePoly(std::move(v), lookBase + static_cast<int>(fi)));
        } else {
            const std::vector<uint32_t> tris = triangulateFace(m, f);
            for (size_t t = 0; t + 2 < tris.size(); t += 3)
                out.push_back(makePoly({vert(tris[t]), vert(tris[t + 1]), vert(tris[t + 2])}, lookBase + static_cast<int>(fi)));
        }
    }
    std::erase_if(out, [](const CsgPoly& p) { return lengthSq(p.n) < 0.5f; });
    return out;
}

}  // namespace

PolyMesh booleanOp(const PolyMesh& ma, const PolyMesh& mb, BooleanOp op) {
    std::vector<Face> looks;
    for (const Face& f : ma.faces) looks.push_back(f);
    for (const Face& f : mb.faces) looks.push_back(f);
    Node a, b;
    a.build(toPolys(ma, 0));
    b.build(toPolys(mb, static_cast<int>(ma.faces.size())));
    switch (op) {
        case BooleanOp::Union:
            a.clipTo(b);
            b.clipTo(a);
            b.invert();
            b.clipTo(a);
            b.invert();
            {
                std::vector<CsgPoly> bp;
                b.all(bp);
                a.build(bp);
            }
            break;
        case BooleanOp::Subtract:
            a.invert();
            a.clipTo(b);
            b.clipTo(a);
            b.invert();
            b.clipTo(a);
            b.invert();
            {
                std::vector<CsgPoly> bp;
                b.all(bp);
                a.build(bp);
            }
            a.invert();
            break;
        case BooleanOp::Intersect:
            a.invert();
            b.clipTo(a);
            b.invert();
            a.clipTo(b);
            b.clipTo(a);
            {
                std::vector<CsgPoly> bp;
                b.all(bp);
                a.build(bp);
            }
            a.invert();
            break;
    }
    std::vector<CsgPoly> polys;
    a.all(polys);
    PolyMesh out;
    for (const CsgPoly& p : polys) {
        const Face& look = looks[static_cast<size_t>(std::clamp(p.look, 0, static_cast<int>(looks.size()) - 1))];
        Face f = like(look, {});
        const bool uv = look.uv.size() == look.v.size() && look.uvMode == UvMode::Manual;
        for (const CsgVertex& v : p.v) {
            f.v.push_back(addPoint(out, v.p));
            if (uv) f.uv.push_back(v.uv);
        }
        if (uv) f.uvMode = UvMode::Manual;
        out.faces.push_back(std::move(f));
    }
    weld(out, 1e-4f);
    // the tree cut faces into pieces: join the pieces of one plane and look again
    {
        bool changed = true;
        for (int pass = 0; changed && pass < 6; ++pass) {
            changed = false;
            const Topology topo = buildTopology(out);
            std::vector<bool> used(out.faces.size(), false), drop(out.faces.size(), false);
            std::vector<Face> merged;
            for (const auto& [key, uses] : topo.edges) {
                if (uses.size() != 2) continue;
                const uint32_t fa = uses[0].face, fb = uses[1].face;
                if (fa == fb || used[fa] || used[fb]) continue;
                const Face& A = out.faces[fa];
                const Face& B = out.faces[fb];
                if (A.color != B.color || A.material != B.material || A.uvMode != B.uvMode || A.uvMode == UvMode::Manual) continue;
                if (dot(faceNormal(out, A), faceNormal(out, B)) < 0.9999f) continue;
                std::vector<uint32_t> region{fa, fb};
                const auto loops = borderLoops(borderEdges(out, region));
                if (loops.size() != 1) continue;
                Face j = like(A, loops[0]);
                if (!isConvex(out, j)) continue;
                used[fa] = used[fb] = drop[fa] = drop[fb] = true;
                merged.push_back(std::move(j));
                changed = true;
            }
            std::vector<Face> next;
            for (size_t i = 0; i < out.faces.size(); ++i)
                if (!drop[i]) next.push_back(std::move(out.faces[i]));
            for (Face& f : merged) next.push_back(std::move(f));
            out.faces = std::move(next);
        }
    }
    cleanup(out);
    return out;
}

}  // namespace me::modeler
