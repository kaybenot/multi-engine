// PolyMesh: helpers, triangulation, compiling to the engine's mesh, .polymesh files, conversion
// of imported models, OBJ export and ray picking.
#include "PolyMesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <unordered_map>

namespace me::modeler {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

float len(Vec3 v) { return std::sqrt(dot(v, v)); }

// The two axes of the plane a normal looks along most (for 2D work on a face).
void dropAxis(Vec3 n, int& ax, int& ay) {
    const float x = std::abs(n.x), y = std::abs(n.y), z = std::abs(n.z);
    if (x >= y && x >= z) ax = 1, ay = 2;
    else if (y >= z) ax = 2, ay = 0;
    else ax = 0, ay = 1;
}
float comp(Vec3 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }

std::string colorHex(uint32_t c) {
    char buf[16];
    if ((c >> 24) == 255) std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255);
    else std::snprintf(buf, sizeof(buf), "#%02x%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24);
    return buf;
}
uint32_t parseColor(const std::string& s, uint32_t fallback) {
    if (s.size() != 7 && s.size() != 9) return fallback;
    if (s[0] != '#') return fallback;
    unsigned v[4] = {0, 0, 0, 255};
    for (size_t i = 0; i < (s.size() - 1) / 2; ++i) {
        unsigned x = 0;
        if (std::sscanf(s.c_str() + 1 + i * 2, "%2x", &x) != 1) return fallback;
        v[i] = x;
    }
    return v[0] | (v[1] << 8) | (v[2] << 16) | (v[3] << 24);
}
std::string idHex(uint64_t id) {
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(id));
    return buf;
}
uint64_t parseId(const std::string& s) {
    uint64_t v = 0;
    for (char c : s) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint64_t>(c - 'A' + 10);
        else return 0;
    }
    return v;
}
float round5(float v) { return std::round(v * 100000.0f) / 100000.0f; }

const char* kShapeKeys[] = {"box", "cylinder", "cone", "sphere", "plane", "stairs", "ramp", "arch", "door", "pipe", "prism", "torus"};
const char* kPivotKeys[] = {"bottom", "center", "corner"};
const char* kUvKeys[] = {"world", "planar", "manual"};

template <size_t N>
int keyIndex(const char* const (&keys)[N], const std::string& s, int fallback) {
    for (size_t i = 0; i < N; ++i)
        if (s == keys[i]) return static_cast<int>(i);
    return fallback;
}

}  // namespace

// ============================================================================ helpers

Vec3 faceNormal(const PolyMesh& m, const Face& f) {
    Vec3 n{};
    const size_t k = f.v.size();
    for (size_t i = 0; i < k; ++i) {
        const Vec3 a = m.points[f.v[i]], b = m.points[f.v[(i + 1) % k]];
        n.x += (a.y - b.y) * (a.z + b.z);
        n.y += (a.z - b.z) * (a.x + b.x);
        n.z += (a.x - b.x) * (a.y + b.y);
    }
    const float l = len(n);
    return l > 1e-12f ? n * (1.0f / l) : Vec3{};
}

Vec3 faceCenter(const PolyMesh& m, const Face& f) {
    Vec3 c{};
    if (f.v.empty()) return c;
    for (uint32_t i : f.v) c = c + m.points[i];
    return c * (1.0f / static_cast<float>(f.v.size()));
}

float faceArea(const PolyMesh& m, const Face& f) {
    Vec3 n{};
    const size_t k = f.v.size();
    for (size_t i = 0; i < k; ++i) n = n + cross(m.points[f.v[i]], m.points[f.v[(i + 1) % k]]);
    return 0.5f * len(n);
}

void bounds(const PolyMesh& m, Vec3& mn, Vec3& mx) {
    mn = {1e30f, 1e30f, 1e30f};
    mx = {-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (const Face& f : m.faces)
        for (uint32_t i : f.v) {
            const Vec3 p = m.points[i];
            mn = {std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z)};
            mx = {std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z)};
            any = true;
        }
    if (!any) mn = mx = {};
}

const std::vector<EdgeUse>* Topology::find(EdgeKey k) const {
    auto it = std::lower_bound(edges.begin(), edges.end(), k, [](const auto& e, EdgeKey key) { return e.first < key; });
    return it != edges.end() && it->first == k ? &it->second : nullptr;
}

Topology buildTopology(const PolyMesh& m) {
    Topology t;
    std::unordered_map<EdgeKey, std::vector<EdgeUse>> map;
    t.facesOfPoint.resize(m.points.size());
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        const size_t k = f.v.size();
        for (uint32_t c = 0; c < k; ++c) {
            map[edgeKey(f.v[c], f.v[(c + 1) % k])].push_back({fi, c});
            if (f.v[c] < t.facesOfPoint.size()) t.facesOfPoint[f.v[c]].push_back(fi);
        }
    }
    t.edges.assign(map.begin(), map.end());
    std::sort(t.edges.begin(), t.edges.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [key, uses] : t.edges) {
        if (uses.size() == 1) ++t.boundaryEdges;
        else if (uses.size() > 2) ++t.nonManifoldEdges;
        else {
            const Face& f0 = m.faces[uses[0].face];
            const Face& f1 = m.faces[uses[1].face];
            if (f0.v[uses[0].corner] == f1.v[uses[1].corner]) ++t.nonManifoldEdges;  // same direction: flipped neighbor
        }
    }
    return t;
}

std::vector<EdgeKey> allEdges(const PolyMesh& m) {
    std::vector<EdgeKey> out;
    for (const Face& f : m.faces)
        for (size_t c = 0; c < f.v.size(); ++c) out.push_back(edgeKey(f.v[c], f.v[(c + 1) % f.v.size()]));
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<uint32_t> triangulateFace(const PolyMesh& m, const Face& f) {
    std::vector<uint32_t> tris;
    const size_t k = f.v.size();
    if (k < 3) return tris;
    if (k == 3) return {0, 1, 2};
    const Vec3 n = faceNormal(m, f);
    int ax, ay;
    dropAxis(n, ax, ay);
    // keep the polygon counter-clockwise in 2D
    const float sign = comp(n, 3 - ax - ay) >= 0 ? 1.0f : -1.0f;
    std::vector<Vec2f> p(k);
    for (size_t i = 0; i < k; ++i) {
        const Vec3 q = m.points[f.v[i]];
        p[i] = {comp(q, ax), comp(q, ay) * sign};
    }
    auto cross2 = [](Vec2f a, Vec2f b, Vec2f c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); };
    std::vector<uint32_t> idx(k);
    for (size_t i = 0; i < k; ++i) idx[i] = static_cast<uint32_t>(i);
    size_t guard = 0;
    while (idx.size() > 3 && guard++ < k * k) {
        bool clipped = false;
        const size_t n2 = idx.size();
        for (size_t i = 0; i < n2; ++i) {
            const uint32_t a = idx[(i + n2 - 1) % n2], b = idx[i], c = idx[(i + 1) % n2];
            if (cross2(p[a], p[b], p[c]) <= 1e-10f) continue;  // reflex or flat
            bool inside = false;
            for (uint32_t o : idx) {
                if (o == a || o == b || o == c) continue;
                if (cross2(p[a], p[b], p[o]) >= 0 && cross2(p[b], p[c], p[o]) >= 0 && cross2(p[c], p[a], p[o]) >= 0) {
                    inside = true;
                    break;
                }
            }
            if (inside) continue;
            tris.insert(tris.end(), {a, b, c});
            idx.erase(idx.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
            break;
        }
        if (!clipped) break;  // degenerate: fan the rest
    }
    for (size_t i = 1; i + 1 < idx.size(); ++i) tris.insert(tris.end(), {idx[0], idx[i], idx[i + 1]});
    return tris;
}

void cleanup(PolyMesh& m) {
    // repeated corners (also first == last), faces that fell below 3 corners
    for (Face& f : m.faces) {
        std::vector<uint32_t> v;
        std::vector<Vec2f> uv;
        for (size_t i = 0; i < f.v.size(); ++i) {
            if (!v.empty() && v.back() == f.v[i]) continue;
            v.push_back(f.v[i]);
            if (!f.uv.empty()) uv.push_back(f.uv[i]);
        }
        while (v.size() > 1 && v.front() == v.back()) {
            v.pop_back();
            if (!uv.empty()) uv.pop_back();
        }
        f.v = std::move(v);
        f.uv = f.uv.empty() || uv.size() != f.v.size() ? std::vector<Vec2f>{} : std::move(uv);
        if (f.uv.empty() && f.uvMode == UvMode::Manual) f.uvMode = UvMode::World;
    }
    std::erase_if(m.faces, [](const Face& f) {
        if (f.v.size() < 3) return true;
        std::vector<uint32_t> s = f.v;
        std::sort(s.begin(), s.end());
        return std::unique(s.begin(), s.end()) - s.begin() < 3;
    });
    // unused points
    std::vector<uint32_t> remap(m.points.size(), UINT32_MAX);
    std::vector<Vec3> points;
    for (Face& f : m.faces)
        for (uint32_t& i : f.v) {
            if (remap[i] == UINT32_MAX) {
                remap[i] = static_cast<uint32_t>(points.size());
                points.push_back(m.points[i]);
            }
            i = remap[i];
        }
    m.points = std::move(points);
}

size_t weld(PolyMesh& m, float distance, const std::set<uint32_t>* only) {
    const float d2 = distance * distance;
    std::vector<uint32_t> target(m.points.size());
    for (uint32_t i = 0; i < target.size(); ++i) target[i] = i;
    // grid buckets keep this fast on large imported meshes
    const float cell = std::max(distance * 2.0f, 1e-5f);
    std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
    auto keyOf = [&](Vec3 p, int dx, int dy, int dz) {
        const auto x = static_cast<int64_t>(std::floor(p.x / cell)) + dx, y = static_cast<int64_t>(std::floor(p.y / cell)) + dy,
                   z = static_cast<int64_t>(std::floor(p.z / cell)) + dz;
        return (static_cast<uint64_t>(x & 0x1FFFFF) << 42) | (static_cast<uint64_t>(y & 0x1FFFFF) << 21) | static_cast<uint64_t>(z & 0x1FFFFF);
    };
    size_t merged = 0;
    for (uint32_t i = 0; i < m.points.size(); ++i) {
        if (only && !only->count(i)) continue;
        const Vec3 p = m.points[i];
        uint32_t found = UINT32_MAX;
        for (int dx = -1; dx <= 1 && found == UINT32_MAX; ++dx)
            for (int dy = -1; dy <= 1 && found == UINT32_MAX; ++dy)
                for (int dz = -1; dz <= 1 && found == UINT32_MAX; ++dz) {
                    auto it = grid.find(keyOf(p, dx, dy, dz));
                    if (it == grid.end()) continue;
                    for (uint32_t j : it->second)
                        if (distanceSq(m.points[j], p) <= d2) {
                            found = j;
                            break;
                        }
                }
        if (found != UINT32_MAX) {
            target[i] = found;
            ++merged;
        } else {
            grid[keyOf(p, 0, 0, 0)].push_back(i);
        }
    }
    if (!merged) return 0;
    for (Face& f : m.faces)
        for (uint32_t& i : f.v) i = target[i];
    cleanup(m);
    return merged;
}

void translate(PolyMesh& m, Vec3 offset) {
    for (Vec3& p : m.points) p = p + offset;
}

void transformPoints(PolyMesh& m, const std::set<uint32_t>& which, const Mat4& t) {
    for (uint32_t i : which) {
        if (i >= m.points.size()) continue;
        const Vec3 p = m.points[i];
        m.points[i] = {t.m[0][0] * p.x + t.m[1][0] * p.y + t.m[2][0] * p.z + t.m[3][0], t.m[0][1] * p.x + t.m[1][1] * p.y + t.m[2][1] * p.z + t.m[3][1],
                       t.m[0][2] * p.x + t.m[1][2] * p.y + t.m[2][2] * p.z + t.m[3][2]};
    }
}

// ============================================================================ compile

namespace {

Vec2f faceUv(const Face& f, Vec3 p, Vec3 n, Vec3 origin, Vec3 tangent, size_t corner) {
    Vec2f uv;
    switch (f.uvMode) {
        case UvMode::Manual:
            return corner < f.uv.size() ? f.uv[corner] : Vec2f{};
        case UvMode::Planar: {
            const Vec3 b = cross(n, tangent);
            const Vec3 d = p - origin;
            uv = {dot(d, tangent), dot(d, b)};
            break;
        }
        default: {
            const float x = std::abs(n.x), y = std::abs(n.y), z = std::abs(n.z);
            if (y >= x && y >= z) uv = {n.y >= 0 ? p.x : -p.x, -p.z};
            else if (x >= z) uv = {n.x >= 0 ? -p.z : p.z, p.y};
            else uv = {n.z >= 0 ? p.x : -p.x, p.y};
            break;
        }
    }
    const float s = f.uvScale > 1e-6f ? 1.0f / f.uvScale : 1.0f;
    uv = {uv.x * s, uv.y * s};
    if (std::abs(f.uvRotation) > 1e-4f) {
        const float a = f.uvRotation * 0.01745329f, c = std::cos(a), sn = std::sin(a);
        uv = {uv.x * c - uv.y * sn, uv.x * sn + uv.y * c};
    }
    return {uv.x + f.uvOffset.x, uv.y + f.uvOffset.y};
}

}  // namespace

MeshData compile(const PolyMesh& m) {
    MeshData out;
    // smoothed normals: per point and smoothing group, area weighted
    std::vector<Vec3> faceN(m.faces.size());
    std::vector<float> faceA(m.faces.size());
    for (size_t i = 0; i < m.faces.size(); ++i) {
        faceN[i] = faceNormal(m, m.faces[i]);
        faceA[i] = faceArea(m, m.faces[i]);
    }
    std::map<std::pair<uint32_t, uint32_t>, Vec3> smooth;  // (point, group) -> normal sum
    const float cosAngle = m.smoothAngleDegrees > 0 ? std::cos(static_cast<float>(m.smoothAngleDegrees) * 0.01745329f) : 2.0f;
    std::vector<std::vector<uint32_t>> pointFaces;
    if (m.smoothAngleDegrees > 0) {
        pointFaces.resize(m.points.size());
        for (uint32_t fi = 0; fi < m.faces.size(); ++fi)
            for (uint32_t v : m.faces[fi].v) pointFaces[v].push_back(fi);
    } else {
        for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
            const Face& f = m.faces[fi];
            if (!f.smooth) continue;
            for (uint32_t v : f.v) {
                Vec3& s = smooth[{v, f.smooth}];
                s = s + faceN[fi] * std::max(faceA[fi], 1e-6f);
            }
        }
    }
    // faces in material order: one submesh per material
    std::vector<uint32_t> order(m.faces.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return m.faces[a].material < m.faces[b].material; });
    bool anyMaterial = false;
    for (const Face& f : m.faces) anyMaterial |= f.material != 0;

    for (uint32_t fi : order) {
        const Face& f = m.faces[fi];
        if (f.v.size() < 3) continue;
        const std::vector<uint32_t> tris = triangulateFace(m, f);
        if (tris.empty()) continue;
        const Vec3 n = faceN[fi];
        const Vec3 origin = m.points[f.v[0]];
        Vec3 tangent = normalize(m.points[f.v[1]] - origin);
        if (lengthSq(tangent) < 1e-12f) tangent = {1, 0, 0};
        const auto base = static_cast<uint32_t>(out.vertices.size());
        for (size_t c = 0; c < f.v.size(); ++c) {
            const Vec3 p = m.points[f.v[c]];
            Vec3 nn = n;
            if (m.smoothAngleDegrees > 0) {
                Vec3 sum{};
                for (uint32_t of : pointFaces[f.v[c]])
                    if (dot(faceN[of], n) >= cosAngle) sum = sum + faceN[of] * std::max(faceA[of], 1e-6f);
                if (lengthSq(sum) > 1e-12f) nn = normalize(sum);
            } else if (f.smooth) {
                auto it = smooth.find({f.v[c], f.smooth});
                if (it != smooth.end() && lengthSq(it->second) > 1e-12f) nn = normalize(it->second);
            }
            const Vec2f uv = faceUv(f, p, n, origin, tangent, c);
            MeshVertex v{};
            v.position[0] = p.x;
            v.position[1] = p.y;
            v.position[2] = p.z;
            v.normal[0] = nn.x;
            v.normal[1] = nn.y;
            v.normal[2] = nn.z;
            v.color = f.color;
            v.uv[0] = uv.x;
            v.uv[1] = uv.y;
            out.vertices.push_back(v);
        }
        const auto first = static_cast<uint32_t>(out.indices.size());
        for (uint32_t t : tris) out.indices.push_back(base + t);
        if (anyMaterial) {
            if (out.submeshes.empty() || out.submeshes.back().material != f.material)
                out.submeshes.push_back({first, 0, f.material});
            out.submeshes.back().indexCount += static_cast<uint32_t>(tris.size());
        }
    }
    computeBounds(out);
    return out;
}

void compileCollision(const PolyMesh& m, std::vector<Vec3>& points, std::vector<uint32_t>& triangles) {
    points = m.points;
    triangles.clear();
    for (const Face& f : m.faces) {
        for (uint32_t t : triangulateFace(m, f)) triangles.push_back(f.v[t]);
    }
}

// ============================================================================ files

json toJson(const PolyMesh& m) {
    json j;
    j["format"] = "me.polymesh";
    j["version"] = kPolyMeshVersion;
    json pts = json::array();
    for (const Vec3& p : m.points) {
        pts.push_back(round5(p.x));
        pts.push_back(round5(p.y));
        pts.push_back(round5(p.z));
    }
    j["points"] = std::move(pts);
    json faces = json::array();
    const Face defaults;
    for (const Face& f : m.faces) {
        json fj;
        fj["v"] = f.v;
        if (f.color != defaults.color) fj["color"] = colorHex(f.color);
        if (f.material) fj["material"] = idHex(f.material);
        if (f.uvMode != UvMode::World) fj["uvMode"] = kUvKeys[static_cast<int>(f.uvMode)];
        if (f.uvScale != 1.0f) fj["uvScale"] = f.uvScale;
        if (f.uvRotation != 0.0f) fj["uvRotation"] = f.uvRotation;
        if (f.uvOffset.x != 0.0f || f.uvOffset.y != 0.0f) fj["uvOffset"] = {f.uvOffset.x, f.uvOffset.y};
        if (f.smooth) fj["smooth"] = f.smooth;
        if (!f.uv.empty()) {
            json uv = json::array();
            for (const Vec2f& t : f.uv) {
                uv.push_back(round5(t.x));
                uv.push_back(round5(t.y));
            }
            fj["uv"] = std::move(uv);
        }
        faces.push_back(std::move(fj));
    }
    j["faces"] = std::move(faces);
    if (m.smoothAngleDegrees) j["smoothAngle"] = m.smoothAngleDegrees;
    if (m.shape) {
        const ShapeParams& s = *m.shape;
        json sj;
        sj["kind"] = kShapeKeys[static_cast<int>(s.kind)];
        sj["size"] = {s.size.x, s.size.y, s.size.z};
        sj["segments"] = {s.segments[0], s.segments[1], s.segments[2]};
        sj["sides"] = s.sides;
        sj["rings"] = s.rings;
        sj["steps"] = s.steps;
        sj["thickness"] = s.thickness;
        sj["opening"] = {s.opening.x, s.opening.y};
        sj["sill"] = s.sill;
        sj["sideWalls"] = s.sideWalls;
        sj["caps"] = s.caps;
        sj["inward"] = s.inward;
        sj["pivot"] = kPivotKeys[static_cast<int>(s.pivot)];
        sj["color"] = colorHex(s.color);
        if (!s.outline.empty()) {
            json o = json::array();
            for (const Vec2f& p : s.outline) o.push_back({p.x, p.y});
            sj["outline"] = std::move(o);
        }
        j["shape"] = std::move(sj);
    }
    return j;
}

bool fromJson(const json& j, PolyMesh& m, std::string* error) {
    auto fail = [&](const std::string& what) {
        if (error) *error = what;
        return false;
    };
    if (!j.is_object() || j.value("format", "") != "me.polymesh") return fail("not a .polymesh file");
    if (j.value("version", 0) > kPolyMeshVersion) return fail("made by a newer modeler (version " + std::to_string(j.value("version", 0)) + ")");
    PolyMesh out;
    const json& pts = j.value("points", json::array());
    if (!pts.is_array() || pts.size() % 3) return fail("bad points");
    for (size_t i = 0; i + 2 < pts.size(); i += 3) out.points.push_back({pts[i].get<float>(), pts[i + 1].get<float>(), pts[i + 2].get<float>()});
    const json& faces = j.value("faces", json::array());
    if (!faces.is_array()) return fail("bad faces");
    for (const json& fj : faces) {
        Face f;
        f.v = fj.value("v", std::vector<uint32_t>{});
        for (uint32_t i : f.v)
            if (i >= out.points.size()) return fail("a face uses a point that does not exist");
        if (fj.contains("color")) f.color = parseColor(fj["color"].get<std::string>(), f.color);
        if (fj.contains("material")) f.material = parseId(fj["material"].get<std::string>());
        if (fj.contains("uvMode")) f.uvMode = static_cast<UvMode>(keyIndex(kUvKeys, fj["uvMode"].get<std::string>(), 0));
        f.uvScale = fj.value("uvScale", 1.0f);
        f.uvRotation = fj.value("uvRotation", 0.0f);
        if (fj.contains("uvOffset") && fj["uvOffset"].size() == 2) f.uvOffset = {fj["uvOffset"][0].get<float>(), fj["uvOffset"][1].get<float>()};
        f.smooth = fj.value("smooth", 0u);
        if (fj.contains("uv")) {
            const json& uv = fj["uv"];
            for (size_t i = 0; i + 1 < uv.size(); i += 2) f.uv.push_back({uv[i].get<float>(), uv[i + 1].get<float>()});
            if (f.uv.size() != f.v.size()) f.uv.clear();
        }
        if (f.uvMode == UvMode::Manual && f.uv.empty()) f.uvMode = UvMode::World;
        if (f.v.size() >= 3) out.faces.push_back(std::move(f));
    }
    out.smoothAngleDegrees = j.value("smoothAngle", 0u);
    if (j.contains("shape") && j["shape"].is_object()) {
        const json& sj = j["shape"];
        ShapeParams s;
        s.kind = static_cast<ShapeKind>(keyIndex(kShapeKeys, sj.value("kind", "box"), 0));
        if (sj.contains("size") && sj["size"].size() == 3) s.size = {sj["size"][0].get<float>(), sj["size"][1].get<float>(), sj["size"][2].get<float>()};
        if (sj.contains("segments") && sj["segments"].size() == 3)
            for (int i = 0; i < 3; ++i) s.segments[i] = sj["segments"][i].get<int>();
        s.sides = sj.value("sides", s.sides);
        s.rings = sj.value("rings", s.rings);
        s.steps = sj.value("steps", s.steps);
        s.thickness = sj.value("thickness", s.thickness);
        if (sj.contains("opening") && sj["opening"].size() == 2) s.opening = {sj["opening"][0].get<float>(), sj["opening"][1].get<float>()};
        s.sill = sj.value("sill", s.sill);
        s.sideWalls = sj.value("sideWalls", s.sideWalls);
        s.caps = sj.value("caps", s.caps);
        s.inward = sj.value("inward", s.inward);
        s.pivot = static_cast<Pivot>(keyIndex(kPivotKeys, sj.value("pivot", "bottom"), 0));
        if (sj.contains("color")) s.color = parseColor(sj["color"].get<std::string>(), s.color);
        if (sj.contains("outline"))
            for (const json& p : sj["outline"])
                if (p.size() == 2) s.outline.push_back({p[0].get<float>(), p[1].get<float>()});
        out.shape = s;
    }
    m = std::move(out);
    return true;
}

bool readPolyMesh(const fs::path& file, PolyMesh& m, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = file.string() + ": not valid JSON";
        return false;
    }
    return fromJson(j, m, error);
}

bool writePolyMesh(const fs::path& file, const PolyMesh& m, std::string* error) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    // faces one per line: readable diffs in git, still compact
    const json j = toJson(m);
    std::string text = "{\n  \"format\": \"me.polymesh\",\n  \"version\": " + std::to_string(kPolyMeshVersion) + ",\n";
    if (j.contains("shape")) text += "  \"shape\": " + j["shape"].dump() + ",\n";
    if (j.contains("smoothAngle")) text += "  \"smoothAngle\": " + j["smoothAngle"].dump() + ",\n";
    text += "  \"points\": [";
    const json& pts = j["points"];
    for (size_t i = 0; i < pts.size(); ++i) {
        if (i % 3 == 0) text += i ? ",\n    " : "\n    ";
        else text += ", ";
        text += pts[i].dump();
    }
    text += "\n  ],\n  \"faces\": [";
    const json& faces = j["faces"];
    for (size_t i = 0; i < faces.size(); ++i) text += (i ? ",\n    " : "\n    ") + faces[i].dump();
    text += "\n  ]\n}\n";
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out || !(out << text)) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

// ============================================================================ imported models

PolyMesh fromMeshData(const MeshData& mesh, const ConvertOptions& options, ConvertReport* report) {
    PolyMesh m;
    m.points.reserve(mesh.vertices.size());
    for (const MeshVertex& v : mesh.vertices) m.points.push_back({v.position[0], v.position[1], v.position[2]});
    // material of each triangle (submeshes cover the indices in order)
    auto materialOf = [&](size_t index) -> uint64_t {
        for (const SubMesh& s : mesh.submeshes)
            if (index >= s.firstIndex && index < s.firstIndex + s.indexCount) return s.material;
        return 0;
    };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        Face f;
        f.v = {mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]};
        if (options.keepColors) f.color = mesh.vertices[f.v[0]].color;
        else f.color = Face{}.color;
        f.material = materialOf(i);
        if (options.keepUvs) {
            f.uvMode = UvMode::Manual;
            for (uint32_t k : f.v) f.uv.push_back({mesh.vertices[k].uv[0], mesh.vertices[k].uv[1]});
        }
        if (options.smoothNormals) f.smooth = 1;
        m.faces.push_back(std::move(f));
    }
    ConvertReport r;
    r.triangles = m.faces.size();
    // the importer splits points at UV / normal seams: weld them (UVs stay per corner)
    r.welded = weld(m, std::max(options.weldDistance, 0.0f));

    if (options.mergeCoplanar) {
        // greedily join neighbor faces of one plane, color and material into convex polygons
        const float cosLimit = std::cos(options.coplanarDegrees * 0.01745329f);
        bool changed = true;
        int passes = 0;
        while (changed && passes++ < 8) {
            changed = false;
            const Topology topo = buildTopology(m);
            std::vector<bool> used(m.faces.size(), false);
            std::vector<Face> merged;
            std::vector<bool> drop(m.faces.size(), false);
            for (const auto& [key, uses] : topo.edges) {
                if (uses.size() != 2) continue;
                const uint32_t a = uses[0].face, b = uses[1].face;
                if (a == b || used[a] || used[b]) continue;
                const Face& fa = m.faces[a];
                const Face& fb = m.faces[b];
                if (fa.color != fb.color || fa.material != fb.material || fa.smooth != fb.smooth || fa.uvMode != fb.uvMode) continue;
                if (fa.v.size() + fb.v.size() - 2 > 8) continue;
                const Vec3 na = faceNormal(m, fa), nb = faceNormal(m, fb);
                if (dot(na, nb) < cosLimit) continue;
                // join: fa's loop with fb's loop spliced in at the shared edge
                const uint32_t ca = uses[0].corner, cb = uses[1].corner;
                if (fa.v[ca] == fb.v[cb]) continue;  // inconsistent winding
                Face j = fa;
                j.v.clear();
                j.uv.clear();
                const size_t ka = fa.v.size(), kb = fb.v.size();
                // fa: ... v[ca] -> v[ca+1] ...; fb runs v[cb] = fa.v[ca+1] -> v[cb+1] = fa.v[ca]
                for (size_t s = 0; s < ka; ++s) {
                    const size_t i = (ca + 1 + s) % ka;  // from fa.v[ca+1] around to fa.v[ca]
                    j.v.push_back(fa.v[i]);
                    if (!fa.uv.empty()) j.uv.push_back(fa.uv[i]);
                    if (i == ca) break;
                }
                // fb's corners between v[cb+1] (= fa.v[ca]) and v[cb] (= fa.v[ca+1]), exclusive
                for (size_t s = 2; s < kb; ++s) {
                    const size_t i = (cb + s) % kb;
                    j.v.push_back(fb.v[i]);
                    if (!fb.uv.empty()) j.uv.push_back(fb.uv[i]);
                }
                if (!fa.uv.empty() && !fb.uv.empty()) {
                    // shared corners must have the same UV, or the texture would jump
                    const Vec2f u1 = fa.uv[ca], u2 = fa.uv[(ca + 1) % ka], w1 = fb.uv[(cb + 1) % kb], w2 = fb.uv[cb];
                    if (std::abs(u1.x - w1.x) + std::abs(u1.y - w1.y) > 1e-4f || std::abs(u2.x - w2.x) + std::abs(u2.y - w2.y) > 1e-4f) continue;
                }
                if (j.uv.size() != j.v.size()) j.uv.clear();
                // convex only (no reflex corner), so triangulation stays as before
                const Vec3 n = faceNormal(m, fa);
                bool convex = true;
                const size_t k = j.v.size();
                for (size_t i = 0; i < k && convex; ++i) {
                    const Vec3 p0 = m.points[j.v[(i + k - 1) % k]], p1 = m.points[j.v[i]], p2 = m.points[j.v[(i + 1) % k]];
                    if (dot(cross(p1 - p0, p2 - p1), n) < -1e-7f) convex = false;
                }
                std::vector<uint32_t> sorted = j.v;
                std::sort(sorted.begin(), sorted.end());
                if (!convex || std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) continue;
                used[a] = used[b] = true;
                drop[a] = drop[b] = true;
                merged.push_back(std::move(j));
                changed = true;
            }
            if (!changed) break;
            std::vector<Face> next;
            for (size_t i = 0; i < m.faces.size(); ++i)
                if (!drop[i]) next.push_back(std::move(m.faces[i]));
            for (Face& f : merged) next.push_back(std::move(f));
            m.faces = std::move(next);
        }
    }
    cleanup(m);
    const Topology topo = buildTopology(m);
    r.faces = m.faces.size();
    r.points = m.points.size();
    r.boundaryEdges = topo.boundaryEdges;
    r.nonManifoldEdges = topo.nonManifoldEdges;
    if (report) *report = r;
    return m;
}

bool writeObj(const fs::path& file, const PolyMesh& m, std::string* error) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << "# Multi Engine modeler export\n";
    for (const Vec3& p : m.points) out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
    // UVs as the engine computes them (one per face corner)
    size_t uvBase = 1;
    std::map<uint32_t, std::vector<size_t>> byColor;
    for (size_t i = 0; i < m.faces.size(); ++i) byColor[m.faces[i].color].push_back(i);
    std::vector<size_t> firstUv(m.faces.size());
    for (size_t i = 0; i < m.faces.size(); ++i) {
        const Face& f = m.faces[i];
        const Vec3 n = faceNormal(m, f);
        const Vec3 origin = m.points[f.v[0]];
        Vec3 tangent = normalize(m.points[f.v[1]] - origin);
        firstUv[i] = uvBase;
        for (size_t c = 0; c < f.v.size(); ++c) {
            const Vec2f uv = faceUv(f, m.points[f.v[c]], n, origin, tangent, c);
            out << "vt " << uv.x << ' ' << uv.y << '\n';
            ++uvBase;
        }
    }
    for (const auto& [color, faces] : byColor) {
        out << "g color_" << colorHex(color).substr(1) << '\n';
        for (size_t i : faces) {
            const Face& f = m.faces[i];
            out << 'f';
            for (size_t c = 0; c < f.v.size(); ++c) out << ' ' << (f.v[c] + 1) << '/' << (firstUv[i] + c);
            out << '\n';
        }
    }
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

// ============================================================================ picking

RayHit raycast(const PolyMesh& m, Vec3 o, Vec3 d, bool twoSided) {
    RayHit best;
    for (uint32_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        const Vec3 n = faceNormal(m, f);
        const float denom = dot(n, d);
        if (std::abs(denom) < 1e-9f || (!twoSided && denom > 0)) continue;
        const std::vector<uint32_t> tris = triangulateFace(m, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            const Vec3 a = m.points[f.v[tris[t]]], b = m.points[f.v[tris[t + 1]]], c = m.points[f.v[tris[t + 2]]];
            // Moller-Trumbore
            const Vec3 e1 = b - a, e2 = c - a;
            const Vec3 pv = cross(d, e2);
            const float det = dot(e1, pv);
            if (std::abs(det) < 1e-12f) continue;
            const float inv = 1.0f / det;
            const Vec3 tv = o - a;
            const float u = dot(tv, pv) * inv;
            if (u < -1e-6f || u > 1.0f + 1e-6f) continue;
            const Vec3 qv = cross(tv, e1);
            const float v = dot(d, qv) * inv;
            if (v < -1e-6f || u + v > 1.0f + 1e-6f) continue;
            const float dist = dot(e2, qv) * inv;
            if (dist < 0 || (best.hit() && dist >= best.distance)) continue;
            best.distance = dist;
            best.face = fi;
            best.point = o + d * dist;
            best.normal = n;
        }
    }
    return best;
}

}  // namespace me::modeler
