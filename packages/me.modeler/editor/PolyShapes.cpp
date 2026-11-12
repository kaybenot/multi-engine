// Parametric shapes of the modeler: what the shape tools draw (box, cylinder, stairs, door, ...).
// Every shape is a closed mesh (except the plane) standing on y = 0 around the origin; the
// pivot moves it afterwards. Faces are built one by one and welded at the end, so neighbors
// share their points.
#include <algorithm>
#include <cmath>

#include "PolyMesh.h"

namespace me::modeler {

namespace {

constexpr float kPi = 3.14159265358979f;

struct Builder {
    PolyMesh m;
    uint32_t color;
    uint32_t point(Vec3 p) {
        m.points.push_back(p);
        return static_cast<uint32_t>(m.points.size() - 1);
    }
    void face(std::initializer_list<Vec3> pts, uint32_t smooth = 0) { face(std::vector<Vec3>(pts), smooth); }
    void face(const std::vector<Vec3>& pts, uint32_t smooth = 0) {
        Face f;
        f.color = color;
        f.smooth = smooth;
        for (const Vec3& p : pts) f.v.push_back(point(p));
        m.faces.push_back(std::move(f));
    }
    // A grid of quads from corner `o` along `u` (nu cells) and `v` (nv cells); faces point along u x v.
    void grid(Vec3 o, Vec3 u, Vec3 v, int nu, int nv) {
        nu = std::max(nu, 1);
        nv = std::max(nv, 1);
        for (int i = 0; i < nu; ++i)
            for (int j = 0; j < nv; ++j) {
                const float u0 = static_cast<float>(i) / nu, u1 = static_cast<float>(i + 1) / nu;
                const float v0 = static_cast<float>(j) / nv, v1 = static_cast<float>(j + 1) / nv;
                face({o + u * u0 + v * v0, o + u * u1 + v * v0, o + u * u1 + v * v1, o + u * u0 + v * v1});
            }
    }
    // A closed loop moved by `offset`: two caps and a quad per side (orientation fixed later).
    void extrudeLoop(const std::vector<Vec3>& loop, Vec3 offset) {
        const size_t n = loop.size();
        std::vector<Vec3> top;
        for (const Vec3& p : loop) top.push_back(p + offset);
        std::vector<Vec3> bottom(loop.rbegin(), loop.rend());
        face(bottom);
        face(top);
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1) % n;
            face({loop[i], loop[j], top[j], top[i]});
        }
    }
};

float signedVolume(const PolyMesh& m) {
    double v = 0;
    for (const Face& f : m.faces) {
        const std::vector<uint32_t> tris = triangulateFace(m, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            const Vec3 a = m.points[f.v[tris[t]]], b = m.points[f.v[tris[t + 1]]], c = m.points[f.v[tris[t + 2]]];
            v += dot(a, cross(b, c));
        }
    }
    return static_cast<float>(v / 6.0);
}

void flipAll(PolyMesh& m) {
    for (Face& f : m.faces) std::reverse(f.v.begin(), f.v.end());
}

// Faces whose corners turn the wrong way compared with a closed mesh's outside: per face, compare
// with the direction from the mesh's center (good enough for the convex-ish parts we build).
void orientOutward(PolyMesh& m) {
    if (signedVolume(m) < 0) flipAll(m);
}

void box(Builder& b, const ShapeParams& s) {
    const float w = s.size.x, h = s.size.y, d = s.size.z;
    const float x0 = -w * 0.5f, z0 = -d * 0.5f;
    const int sx = s.segments[0], sy = s.segments[1], sz = s.segments[2];
    // bottom (-y), top (+y), front (+z), back (-z), right (+x), left (-x)
    b.grid({x0, 0, z0}, {w, 0, 0}, {0, 0, d}, sx, sz);
    b.grid({x0, h, z0}, {0, 0, d}, {w, 0, 0}, sz, sx);
    b.grid({x0, 0, -z0}, {w, 0, 0}, {0, h, 0}, sx, sy);
    b.grid({x0, 0, z0}, {0, h, 0}, {w, 0, 0}, sy, sx);
    b.grid({-x0, 0, z0}, {0, h, 0}, {0, 0, d}, sy, sz);
    b.grid({x0, 0, z0}, {0, 0, d}, {0, h, 0}, sz, sy);
}

void plane(Builder& b, const ShapeParams& s) {
    const float w = s.size.x, d = s.size.z;
    b.grid({-w * 0.5f, 0, -d * 0.5f}, {0, 0, d}, {w, 0, 0}, s.segments[2], s.segments[0]);
}

std::vector<Vec3> ring(float rx, float rz, float y, int n, float phase = 0.0f) {
    std::vector<Vec3> out;
    for (int i = 0; i < n; ++i) {
        const float a = phase + 2.0f * kPi * static_cast<float>(i) / n;
        out.push_back({rx * std::cos(a), y, -rz * std::sin(a)});  // counter-clockwise from above
    }
    return out;
}

void cylinder(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.sides, 3, 256);
    const int rows = std::max(s.segments[1], 1);
    const float rx = s.size.x * 0.5f, rz = s.size.z * 0.5f, h = s.size.y;
    for (int r = 0; r < rows; ++r) {
        const auto lo = ring(rx, rz, h * r / rows, n), hi = ring(rx, rz, h * (r + 1) / rows, n);
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            b.face({lo[i], lo[j], hi[j], hi[i]}, 1);
        }
    }
    if (s.caps) {
        auto bottom = ring(rx, rz, 0, n);
        std::reverse(bottom.begin(), bottom.end());
        b.face(bottom);
        b.face(ring(rx, rz, h, n));
    }
}

void cone(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.sides, 3, 256);
    const float rx = s.size.x * 0.5f, rz = s.size.z * 0.5f, h = s.size.y;
    const auto lo = ring(rx, rz, 0, n);
    for (int i = 0; i < n; ++i) b.face({lo[i], lo[(i + 1) % n], {0, h, 0}}, 1);
    if (s.caps) {
        auto bottom = lo;
        std::reverse(bottom.begin(), bottom.end());
        b.face(bottom);
    }
}

void sphere(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.sides, 3, 256), rings = std::clamp(s.rings, 2, 128);
    const float rx = s.size.x * 0.5f, ry = s.size.y * 0.5f, rz = s.size.z * 0.5f;
    auto at = [&](int ringIndex, int i) {
        const float t = kPi * static_cast<float>(ringIndex) / rings;  // 0 = top
        const float a = 2.0f * kPi * static_cast<float>(i) / n;
        return Vec3{rx * std::sin(t) * std::cos(a), ry + ry * std::cos(t), -rz * std::sin(t) * std::sin(a)};
    };
    for (int r = 0; r < rings; ++r)
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            if (r == 0) b.face({at(1, i), at(1, j), at(0, 0)}, 1);
            else if (r == rings - 1) b.face({at(r, j), at(r, i), at(rings, 0)}, 1);
            else b.face({at(r + 1, i), at(r + 1, j), at(r, j), at(r, i)}, 1);
        }
}

// Steps going up towards -Z (the engine's forward): the first step at +Z.
void stairs(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.steps, 1, 256);
    const float w = s.size.x, h = s.size.y, d = s.size.z;
    const float sh = h / n, sd = d / n, x0 = -w * 0.5f;
    if (!s.sideWalls) {  // floating steps: one block per step
        for (int i = 0; i < n; ++i) {
            const float z1 = d * 0.5f - sd * i, z0 = z1 - sd, y1 = sh * (i + 1), y0 = y1 - sh;
            ShapeParams step;
            step.size = {w, sh, sd};
            Builder one{{}, b.color};
            box(one, step);
            for (Face& f : one.m.faces) {
                Face g = f;
                g.v.clear();
                for (uint32_t k : f.v) {
                    const Vec3 p = one.m.points[k];
                    g.v.push_back(b.point({p.x, p.y + y0, p.z + (z0 + z1) * 0.5f}));
                }
                b.m.faces.push_back(std::move(g));
            }
        }
        return;
    }
    // profile in the (z, y) plane, swept along x
    std::vector<Vec3> profile;
    profile.push_back({x0, 0, d * 0.5f});
    for (int i = 0; i < n; ++i) {
        const float z = d * 0.5f - sd * i;
        profile.push_back({x0, sh * (i + 1), z});
        profile.push_back({x0, sh * (i + 1), z - sd});
    }
    profile.push_back({x0, 0, -d * 0.5f});
    b.extrudeLoop(profile, {w, 0, 0});
}

void ramp(Builder& b, const ShapeParams& s) {
    const float w = s.size.x, h = s.size.y, d = s.size.z, x0 = -w * 0.5f;
    b.extrudeLoop({{x0, 0, d * 0.5f}, {x0, h, -d * 0.5f}, {x0, 0, -d * 0.5f}}, {w, 0, 0});
}

// A wall with a round-topped opening (arch), swept along z.
void arch(Builder& b, const ShapeParams& s) {
    const float w = s.size.x, h = s.size.y, d = s.size.z;
    const float t = std::clamp(s.thickness, 0.05f, std::min(w * 0.45f, h * 0.9f));
    const float r = w * 0.5f - t;               // radius of the opening
    const float spring = std::max(h - t - r, 0.0f);  // where the round part starts
    const int n = std::clamp(s.sides, 2, 128);
    const float z0 = -d * 0.5f;
    std::vector<Vec3> loop;
    loop.push_back({-w * 0.5f, 0, z0});
    loop.push_back({-r, 0, z0});
    loop.push_back({-r, spring, z0});
    for (int i = 1; i < n; ++i) {
        const float a = kPi - kPi * static_cast<float>(i) / n;
        loop.push_back({r * std::cos(a), spring + r * std::sin(a), z0});
    }
    loop.push_back({r, spring, z0});
    loop.push_back({r, 0, z0});
    loop.push_back({w * 0.5f, 0, z0});
    loop.push_back({w * 0.5f, h, z0});
    loop.push_back({-w * 0.5f, h, z0});
    b.extrudeLoop(loop, {0, 0, d});
}

// A wall (size) with a rectangular hole (opening, sill above the bottom): a door or a window.
// Faces are split where the hole's edges meet the wall's, so there are no T-junctions.
void door(Builder& b, const ShapeParams& s) {
    const float w = s.size.x, h = s.size.y, d = s.size.z;
    const float ow = std::clamp(s.opening.x, 0.05f, w - 0.02f);
    const float sill = std::clamp(s.sill, 0.0f, h - 0.06f);
    const float oh = std::clamp(s.opening.y, 0.05f, h - sill - 0.01f);
    const float zf = d * 0.5f, zb = -d * 0.5f;
    const float xs[4] = {-w * 0.5f, -ow * 0.5f, ow * 0.5f, w * 0.5f};
    std::vector<float> ys = {0.0f};
    if (sill > 0.0f) ys.push_back(sill);
    ys.push_back(sill + oh);
    ys.push_back(h);
    const size_t holeRow = sill > 0.0f ? 1 : 0;  // the row of cells the hole is in
    for (size_t r = 0; r + 1 < ys.size(); ++r)
        for (int c = 0; c < 3; ++c) {
            if (c == 1 && r == holeRow) continue;
            const float ax = xs[c], bx = xs[c + 1], ay = ys[r], by = ys[r + 1];
            b.face({{ax, ay, zf}, {bx, ay, zf}, {bx, by, zf}, {ax, by, zf}});  // front
            b.face({{bx, ay, zb}, {ax, ay, zb}, {ax, by, zb}, {bx, by, zb}});  // back
        }
    for (size_t r = 0; r + 1 < ys.size(); ++r) {
        const float ay = ys[r], by = ys[r + 1];
        b.face({{xs[0], ay, zb}, {xs[0], ay, zf}, {xs[0], by, zf}, {xs[0], by, zb}});  // left
        b.face({{xs[3], ay, zf}, {xs[3], ay, zb}, {xs[3], by, zb}, {xs[3], by, zf}});  // right
    }
    for (int c = 0; c < 3; ++c) {
        const float ax = xs[c], bx = xs[c + 1];
        b.face({{ax, h, zf}, {bx, h, zf}, {bx, h, zb}, {ax, h, zb}});                    // top
        if (c != 1 || sill > 0.0f) b.face({{ax, 0, zb}, {bx, 0, zb}, {bx, 0, zf}, {ax, 0, zf}});  // bottom
    }
    // inside of the hole: left, right, top, sill
    const float hl = xs[1], hr = xs[2], y0 = sill, y1 = sill + oh;
    b.face({{hl, y0, zf}, {hl, y0, zb}, {hl, y1, zb}, {hl, y1, zf}});
    b.face({{hr, y0, zb}, {hr, y0, zf}, {hr, y1, zf}, {hr, y1, zb}});
    b.face({{hl, y1, zb}, {hr, y1, zb}, {hr, y1, zf}, {hl, y1, zf}});
    if (sill > 0.0f) b.face({{hl, y0, zf}, {hr, y0, zf}, {hr, y0, zb}, {hl, y0, zb}});
}

void pipe(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.sides, 3, 256);
    const float rx = s.size.x * 0.5f, rz = s.size.z * 0.5f, h = s.size.y;
    const float t = std::clamp(s.thickness, 0.01f, std::min(rx, rz) * 0.95f);
    const auto ob = ring(rx, rz, 0, n), ot = ring(rx, rz, h, n);
    const auto ib = ring(rx - t, rz - t, 0, n), it = ring(rx - t, rz - t, h, n);
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        b.face({ob[i], ob[j], ot[j], ot[i]}, 1);  // outside
        b.face({ib[j], ib[i], it[i], it[j]}, 2);  // inside
        if (s.caps) {
            b.face({ot[i], ot[j], it[j], it[i]});  // top ring
            b.face({ob[j], ob[i], ib[i], ib[j]});  // bottom ring
        }
    }
}

void torus(Builder& b, const ShapeParams& s) {
    const int n = std::clamp(s.sides, 3, 256), m = std::clamp(s.rings, 3, 128);
    const float tube = std::clamp(s.thickness, 0.01f, std::min(s.size.x, s.size.z) * 0.25f);
    const float rx = s.size.x * 0.5f - tube, rz = s.size.z * 0.5f - tube;
    auto at = [&](int i, int j) {
        const float a = 2.0f * kPi * static_cast<float>(i) / n, c = 2.0f * kPi * static_cast<float>(j) / m;
        const float k = std::cos(c) * tube;
        return Vec3{(rx + k) * std::cos(a), tube + std::sin(c) * tube, -(rz + k) * std::sin(a)};
    };
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j) b.face({at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)}, 1);
}

void prism(Builder& b, const ShapeParams& s) {
    std::vector<Vec3> loop;
    for (const Vec2f& p : s.outline) loop.push_back({p.x, 0, p.y});
    if (loop.size() < 3) {
        box(b, s);
        return;
    }
    b.extrudeLoop(loop, {0, s.size.y, 0});
}

}  // namespace

const char* shapeName(ShapeKind kind) {
    switch (kind) {
        case ShapeKind::Box: return "Box";
        case ShapeKind::Cylinder: return "Cylinder";
        case ShapeKind::Cone: return "Cone";
        case ShapeKind::Sphere: return "Sphere";
        case ShapeKind::Plane: return "Plane";
        case ShapeKind::Stairs: return "Stairs";
        case ShapeKind::Ramp: return "Ramp";
        case ShapeKind::Arch: return "Arch";
        case ShapeKind::Door: return "Door";
        case ShapeKind::Pipe: return "Pipe";
        case ShapeKind::Prism: return "Shape";
        case ShapeKind::Torus: return "Torus";
        default: return "Shape";
    }
}

PolyMesh makeShape(const ShapeParams& in) {
    ShapeParams s = in;
    s.size = {std::max(std::abs(s.size.x), 0.01f), std::max(std::abs(s.size.y), 0.0f), std::max(std::abs(s.size.z), 0.01f)};
    if (s.kind != ShapeKind::Plane) s.size.y = std::max(s.size.y, 0.01f);
    for (int& seg : s.segments) seg = std::clamp(seg, 1, 64);
    Builder b{{}, s.color};
    switch (s.kind) {
        case ShapeKind::Box: box(b, s); break;
        case ShapeKind::Cylinder: cylinder(b, s); break;
        case ShapeKind::Cone: cone(b, s); break;
        case ShapeKind::Sphere: sphere(b, s); break;
        case ShapeKind::Plane: plane(b, s); break;
        case ShapeKind::Stairs: stairs(b, s); break;
        case ShapeKind::Ramp: ramp(b, s); break;
        case ShapeKind::Arch: arch(b, s); break;
        case ShapeKind::Door: door(b, s); break;
        case ShapeKind::Pipe: pipe(b, s); break;
        case ShapeKind::Prism: prism(b, s); break;
        case ShapeKind::Torus: torus(b, s); break;
        default: box(b, s); break;
    }
    PolyMesh m = std::move(b.m);
    weld(m, 1e-5f);
    const bool closed = s.kind != ShapeKind::Plane && !((s.kind == ShapeKind::Cylinder || s.kind == ShapeKind::Cone || s.kind == ShapeKind::Pipe) && !s.caps);
    if (closed) orientOutward(m);
    if (s.inward) flipAll(m);
    Vec3 mn, mx;
    bounds(m, mn, mx);
    switch (s.pivot) {
        case Pivot::Center: translate(m, {0, -(mn.y + mx.y) * 0.5f, 0}); break;
        case Pivot::Corner: translate(m, {-mn.x, -mn.y, -mn.z}); break;
        default: break;
    }
    m.shape = s;
    return m;
}

bool rebuildShape(PolyMesh& m) {
    if (!m.shape) return false;
    PolyMesh fresh = makeShape(*m.shape);
    // keep painted faces when the face count did not change
    if (fresh.faces.size() == m.faces.size())
        for (size_t i = 0; i < fresh.faces.size(); ++i) {
            fresh.faces[i].color = m.faces[i].color;
            fresh.faces[i].material = m.faces[i].material;
            fresh.faces[i].uvMode = m.faces[i].uvMode == UvMode::Manual ? UvMode::World : m.faces[i].uvMode;
            fresh.faces[i].uvScale = m.faces[i].uvScale;
            fresh.faces[i].uvRotation = m.faces[i].uvRotation;
            fresh.faces[i].uvOffset = m.faces[i].uvOffset;
        }
    fresh.smoothAngleDegrees = m.smoothAngleDegrees;
    m = std::move(fresh);
    return true;
}

}  // namespace me::modeler
