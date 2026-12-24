// The pointer on documents shown by meshes (me/ui/UiSurface.h): rays against triangles, UVs and back, presses that
// hold on to a mesh, meshes in the way.
#include "me/ui/UiSurface.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>

namespace me::ui {

namespace {

me::Vec3 toWorld(const UiSurface::Part& part, me::Vec3 p) {
    return part.position + me::rotate(part.rotation, me::Vec3{p.x * part.scale.x, p.y * part.scale.y, p.z * part.scale.z});
}

me::Vec3 cornerOf(const UiSurface::Part& part, size_t i) { return part.posed.empty() ? part.mesh->corners[i].position : part.posed[i]; }

bool unproject(const me::Mat4& m, float x, float y, float z, me::Vec3& out) {
    const float v[4] = {x, y, z, 1.0f};
    float r[4];
    for (int row = 0; row < 4; ++row) r[row] = m.m[0][row] * v[0] + m.m[1][row] * v[1] + m.m[2][row] * v[2] + m.m[3][row] * v[3];
    if (std::fabs(r[3]) < 1e-12f) return false;
    out = {r[0] / r[3], r[1] / r[3], r[2] / r[3]};
    return true;
}

// Whether the segment from + dir * [0, 1] can meet a mesh's box (in the mesh's own space).
bool meetsBox(me::Vec3 from, me::Vec3 dir, me::Vec3 lo, me::Vec3 hi) {
    const float o[3] = {from.x, from.y, from.z}, d[3] = {dir.x, dir.y, dir.z};
    const float a[3] = {lo.x, lo.y, lo.z}, b[3] = {hi.x, hi.y, hi.z};
    float t0 = 0.0f, t1 = 1.0f;
    for (int i = 0; i < 3; ++i) {
        const float slack = 1e-4f + (b[i] - a[i]) * 1e-4f;  // flat meshes
        if (std::fabs(d[i]) < 1e-20f) {
            if (o[i] < a[i] - slack || o[i] > b[i] + slack) return false;
            continue;
        }
        float n = (a[i] - slack - o[i]) / d[i], f = (b[i] + slack - o[i]) / d[i];
        if (n > f) std::swap(n, f);
        t0 = std::max(t0, n);
        t1 = std::min(t1, f);
        if (t0 > t1) return false;
    }
    return true;
}

// The copy of the texture a UV is on, and the place on it. Rounding at a texture's very edge is no other copy.
float copyOf(float uv, me::SamplerWrap wrap) { return wrap == me::SamplerWrap::Clamp || (uv > -1e-4f && uv < 1.0001f) ? 0.0f : std::floor(uv); }
float onCopy(float uv, float copy, me::SamplerWrap wrap) {
    const float at = uv - copy;
    return wrap == me::SamplerWrap::Mirror && std::fmod(std::fabs(copy), 2.0f) == 1.0f ? 1.0f - at : at;
}
float settled(float v) { return v > -1e-4f && v < 1.0001f ? std::clamp(v, 0.0f, 1.0f) : v; }

// A ray at a triangle or its plane: from + dir * t, the weights of the second and third corner.
struct Met {
    size_t corner = 0;
    float u = 0, v = 0, t = 0;
    bool front = true;
};

// Moeller-Trumbore, in the world: mirrored scales turn a triangle around there as they do on the GPU. `det` > 0: the
// triangle's front (counterclockwise) faces the ray.
bool meetPlane(const UiSurface::Part& part, size_t i, me::Vec3 from, me::Vec3 dir, Met& out, float* det = nullptr) {
    const me::Vec3 a = toWorld(part, cornerOf(part, i)), ab = toWorld(part, cornerOf(part, i + 1)) - a, ac = toWorld(part, cornerOf(part, i + 2)) - a;
    const me::Vec3 q = me::cross(dir, ac);
    const float d = me::dot(ab, q);
    if (det) *det = d;
    out.front = d > 0.0f;
    const float inv = 1.0f / d;
    if (!std::isfinite(inv)) return false;
    const me::Vec3 o = from - a, r = me::cross(o, ab);
    out.corner = i;
    out.u = me::dot(o, q) * inv;
    out.v = me::dot(dir, r) * inv;
    out.t = me::dot(ac, r) * inv;
    return true;
}
bool meetTriangle(const UiSurface::Part& part, size_t i, me::Vec3 from, me::Vec3 dir, Met& out) {
    float det = 0.0f;
    if (!meetPlane(part, i, from, dir, out, &det) || (!part.twoSided && det <= 0.0f)) return false;
    return out.u >= -1e-6f && out.u <= 1.0f + 1e-6f && out.v >= -1e-6f && out.u + out.v <= 1.0f + 1e-6f;
}

// The triangles whose box the segment from + dir * [0, 1] can meet, until `use` returns false.
template <class F>
void eachTriangle(const UiSurface::Part& part, me::Vec3 from, me::Vec3 dir, F&& use) {
    if (!part.mesh || part.mesh->corners.empty()) return;
    const UiSurfaceMesh& mesh = *part.mesh;
    const size_t count = mesh.corners.size();
    // (scaled to nothing along an axis, or posed: no boxes to test first)
    const bool boxed = part.posed.empty() && std::min({std::fabs(part.scale.x), std::fabs(part.scale.y), std::fabs(part.scale.z)}) > 1e-6f;
    me::Vec3 a, b;
    if (boxed) {
        const me::Quat back = me::conjugate(part.rotation);
        a = me::rotate(back, from - part.position);
        b = me::rotate(back, dir);
        a = {a.x / part.scale.x, a.y / part.scale.y, a.z / part.scale.z};
        b = {b.x / part.scale.x, b.y / part.scale.y, b.z / part.scale.z};
        if (!meetsBox(a, b, mesh.boundsMin, mesh.boundsMax)) return;
    }
    constexpr size_t kRun = UiSurfaceMesh::kRunTriangles * 3;
    for (size_t first = 0; first + 2 < count; first += kRun) {
        const size_t run = first / kRun;
        if (boxed && run < mesh.runs.size() && !meetsBox(a, b, mesh.runs[run].boundsMin, mesh.runs[run].boundsMax)) continue;
        for (size_t i = first; i + 2 < std::min(first + kRun, count); i += 3)
            if (!use(i)) return;
    }
}

// The nearest triangle in front of `limit` (along the ray, 0..1).
bool nearestTriangle(const UiSurface::Part& part, me::Vec3 from, me::Vec3 dir, float limit, Met& out) {
    bool found = false;
    eachTriangle(part, from, dir, [&](size_t i) {
        Met met;
        if (meetTriangle(part, i, from, dir, met) && met.t >= 0.0f && met.t <= 1.0f && (met.t < limit || (!found && limit >= 1.0f))) {
            found = true;
            limit = met.t;
            out = met;
        }
        return true;
    });
    return found;
}

Vec2 uvAt(const UiSurfaceMesh& mesh, const Met& met) {
    const UiSurfaceMesh::Corner* k = &mesh.corners[met.corner];
    const float w = 1.0f - met.u - met.v;
    return {k[0].uv.x * w + k[1].uv.x * met.u + k[2].uv.x * met.v, k[0].uv.y * w + k[1].uv.y * met.u + k[2].uv.y * met.v};
}

// Where the texture is read at a place of a triangle (or its plane): what the material says, else the mesh's UV.
UiSurface::Shown shownAt(const UiSurface::Part& part, size_t view, const Met& met) {
    UiSurface::Shown out;
    out.uv = uvAt(*part.mesh, met);
    if (!part.shown) return out;
    const float w = 1.0f - met.u - met.v;
    const auto mix = [&](me::Vec3 a, me::Vec3 b, me::Vec3 c) { return a * w + b * met.u + c * met.v; };
    const size_t i = met.corner;
    const UiSurfaceMesh::Corner* k = &part.mesh->corners[i];
    const me::Vec3 a = cornerOf(part, i), b = cornerOf(part, i + 1), c = cornerOf(part, i + 2), across = me::cross(b - a, c - a);
    UiSurface::Place place;
    place.view = view;
    place.local = mix(a, b, c);
    place.position = toWorld(part, place.local);
    place.bind = mix(k[0].position, k[1].position, k[2].position);
    place.normal = me::lengthSq(across) > 0.0f ? me::normalize(across) : me::Vec3{0, 1, 0};
    place.uv = out.uv;
    place.front = met.front;
    UiSurface::Shown shown;
    return part.shown(place, shown) && std::isfinite(shown.uv.x) && std::isfinite(shown.uv.y) ? shown : out;
}

// The view's ray under the pointer, near plane to far plane.
bool viewRay(const UiSurface::View& view, float px, float py, me::Vec3& from, me::Vec3& to) {
    if (view.width <= 0 || view.height <= 0) return false;
    const float x = (px - view.x) / view.width * 2.0f - 1.0f, y = (py - view.y) / view.height * 2.0f - 1.0f;
    return unproject(view.inverseViewProj, x, y, 0.0f, from) && unproject(view.inverseViewProj, x, y, 1.0f, to);
}

const UiSurface::View* viewUnder(const UiSurface& s, float px, float py) {
    for (auto it = s.views.rbegin(); it != s.views.rend(); ++it)
        if (it->width > 0 && it->height > 0 && px >= it->x && py >= it->y && px < it->x + it->width && py < it->y + it->height) return &*it;
    return nullptr;
}

}  // namespace

namespace {
void grow(me::Vec3& lo, me::Vec3& hi, me::Vec3 p, bool first) {
    if (first) lo = hi = p;
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}
}  // namespace

void addSurfaceTriangles(UiSurfaceMesh& out, const me::MeshData& mesh, uint32_t firstIndex, uint32_t indexCount) {
    const size_t first = std::min<size_t>(firstIndex, mesh.indices.size());
    const size_t end = indexCount ? std::min(first + indexCount, mesh.indices.size()) : mesh.indices.size();
    for (size_t t = first; t + 2 < end; t += 3) {
        const uint32_t* tri = &mesh.indices[t];
        if (tri[0] >= mesh.vertices.size() || tri[1] >= mesh.vertices.size() || tri[2] >= mesh.vertices.size()) continue;
        for (int k = 0; k < 3; ++k) {
            const me::MeshVertex& v = mesh.vertices[tri[k]];
            const me::Vec3 p{v.position[0], v.position[1], v.position[2]};
            grow(out.boundsMin, out.boundsMax, p, out.corners.empty());
            const bool newRun = out.corners.size() % (UiSurfaceMesh::kRunTriangles * 3) == 0;
            if (newRun) out.runs.push_back({p, p});
            grow(out.runs.back().boundsMin, out.runs.back().boundsMax, p, false);
            out.corners.push_back({p, {v.uv[0], v.uv[1]}});
            out.vertices.push_back(tri[k]);
            if (mesh.skinned()) out.skin.push_back(mesh.skin[tri[k]]);
        }
    }
}

std::shared_ptr<const UiSurfaceMesh> planeSurfaceMesh() {
    static const std::shared_ptr<const UiSurfaceMesh> plane = [] {
        auto mesh = std::make_shared<UiSurfaceMesh>();
        const UiSurfaceMesh::Corner a{{-0.5f, 0, 0.5f}, {0, 1}}, b{{0.5f, 0, 0.5f}, {1, 1}}, c{{0.5f, 0, -0.5f}, {1, 0}}, d{{-0.5f, 0, -0.5f}, {0, 0}};
        mesh->corners = {a, b, c, a, c, d};
        mesh->boundsMin = {-0.5f, 0, -0.5f};
        mesh->boundsMax = {0.5f, 0, 0.5f};
        return mesh;
    }();
    return plane;
}

UiSurface::View surfaceView(const me::Mat4& viewProj, float x, float y, float width, float height) {
    UiSurface::View v;
    v.x = x;
    v.y = y;
    v.width = width;
    v.height = height;
    v.viewProj = viewProj;
    v.inverseViewProj = me::inverse(viewProj);
    return v;
}

void poseSurface(UiSurface::Part& part, const float* matrices, uint32_t boneCount) {
    part.posed.clear();
    if (!part.mesh || part.mesh->skin.size() != part.mesh->corners.size() || !matrices) return;
    part.posed.reserve(part.mesh->corners.size());
    for (size_t i = 0; i < part.mesh->corners.size(); ++i) {
        const me::Vec3 p = part.mesh->corners[i].position;
        const me::SkinVertex& s = part.mesh->skin[i];
        me::Vec3 q;
        for (int k = 0; k < 4; ++k) {
            if (s.weights[k] == 0 || s.joints[k] >= boneCount) continue;
            const float w = static_cast<float>(s.weights[k]) / 65535.0f;
            const float* m = matrices + static_cast<size_t>(s.joints[k]) * 12;
            q.x += w * (m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3]);
            q.y += w * (m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7]);
            q.z += w * (m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]);
        }
        part.posed.push_back(q);
    }
}

void deformSurface(UiSurface::Part& part, const me::MeshVertex* vertices, uint32_t vertexCount) {
    part.posed.clear();
    if (!part.mesh || !vertices || part.mesh->vertices.size() != part.mesh->corners.size()) return;
    for (const uint32_t v : part.mesh->vertices)
        if (v >= vertexCount) return;  // (another mesh's vertices)
    part.posed.reserve(part.mesh->vertices.size());
    for (const uint32_t v : part.mesh->vertices) part.posed.push_back({vertices[v].position[0], vertices[v].position[1], vertices[v].position[2]});
}

bool surfaceHit(const UiSurface& s, float px, float py, UiSurfaceHit& out) {
    if (!s.valid) return false;
    const UiSurface::View* view = viewUnder(s, px, py);
    me::Vec3 from, to;
    if (!view || !viewRay(*view, px, py, from, to)) return false;
    bool found = false;
    Met nearest;
    for (size_t p = 0; p < s.parts.size(); ++p) {
        Met met;
        if (!nearestTriangle(s.parts[p], from, to - from, found ? out.depth : 1.0f, met)) continue;
        found = true;
        out.part = p;
        out.corner = met.corner;
        out.depth = met.t;
        nearest = met;
    }
    if (!found) return false;
    out.view = static_cast<size_t>(view - s.views.data());
    const UiSurface::Shown shown = shownAt(s.parts[out.part], out.view, nearest);
    out.uv = shown.uv;
    out.wrap = shown.wrap;
    const auto point = [&](float uv, float size) { return settled(onCopy(uv, copyOf(uv, shown.wrap), shown.wrap)) * size; };
    out.point = {point(out.uv.x, s.documentSize.x), point(out.uv.y, s.documentSize.y)};
    out.from = from;
    out.position = from + (to - from) * out.depth;
    return true;
}

bool surfacePoint(const UiSurface& s, float px, float py, Vec2& out, float* distance) {
    UiSurfaceHit hit;
    if (!surfaceHit(s, px, py, hit)) return false;
    out = hit.point;
    if (distance) *distance = hit.depth;
    return true;
}

UiSurfaceHold holdSurface(const UiSurface& s, const UiSurfaceHit& hit) {
    UiSurfaceHold hold;
    if (hit.part >= s.parts.size() || s.documentSize.x <= 0 || s.documentSize.y <= 0) return hold;
    hold.held = true;
    hold.view = hit.view;
    hold.entity = s.parts[hit.part].entity;
    for (size_t p = 0; p < hit.part; ++p) hold.part += s.parts[p].entity == hold.entity ? 1 : 0;
    hold.corner = hit.corner;
    hold.tile = {copyOf(hit.uv.x, hit.wrap), copyOf(hit.uv.y, hit.wrap)};
    hold.point = hit.point;
    return hold;
}

bool heldPoint(const UiSurface& s, float px, float py, UiSurfaceHold& hold, Vec2& out) {
    out = hold.point;
    if (!s.valid || hold.view >= s.views.size()) return false;
    me::Vec3 from, to;
    if (!viewRay(s.views[hold.view], px, py, from, to)) return false;
    // the entity's parts that show the texture, the nearest one under the pointer
    const UiSurface::Part* on = nullptr;
    const UiSurface::Part* left = nullptr;
    Met met;
    size_t index = 0, onIndex = 0;
    for (const UiSurface::Part& p : s.parts) {
        if (p.entity != hold.entity || !p.mesh) continue;
        if (index == hold.part) left = &p;
        if (Met m; nearestTriangle(p, from, to - from, on ? met.t : 1.0f, m)) {
            on = &p;
            onIndex = index;
            met = m;
        }
        ++index;
    }
    const UiSurface::Part* part = on ? on : left;
    if (!part) return false;
    if (on) {
        hold.part = onIndex;
        hold.corner = met.corner;
    } else if (hold.corner + 2 >= part->mesh->corners.size() || !meetPlane(*part, hold.corner, from, to - from, met) || met.t < 0.0f) {
        return false;  // on the plane of the triangle it left; a ray that never meets it (past its horizon) leaves the point where it was
    }
    const UiSurface::Shown shown = shownAt(*part, hold.view, met);
    const Vec2 at{onCopy(shown.uv.x, hold.tile.x, shown.wrap), onCopy(shown.uv.y, hold.tile.y, shown.wrap)};
    if (!std::isfinite(at.x) || !std::isfinite(at.y)) return false;
    out = hold.point = {at.x * s.documentSize.x, at.y * s.documentSize.y};
    return on && at.x > -1e-4f && at.y > -1e-4f && at.x < 1.0001f && at.y < 1.0001f;
}

bool partBlocks(const UiSurface::Part& part, me::Vec3 from, me::Vec3 to) {
    bool blocked = false;
    eachTriangle(part, from, to - from, [&](size_t i) {
        Met met;
        blocked = meetTriangle(part, i, from, to - from, met) && met.t >= 0.0f && met.t <= 1.0f;
        return !blocked;
    });
    return blocked;
}

namespace {

// The place of a triangle whose own UV is `want` (0..1).
bool placeOnMesh(const UiSurface::Part& part, size_t corner, Vec2 want, float& u, float& v) {
    const UiSurfaceMesh::Corner* k = &part.mesh->corners[corner];
    const Vec2 ab{k[1].uv.x - k[0].uv.x, k[1].uv.y - k[0].uv.y}, ac{k[2].uv.x - k[0].uv.x, k[2].uv.y - k[0].uv.y};
    const float det = ab.x * ac.y - ab.y * ac.x;
    if (std::fabs(det) < 1e-12f) return false;
    // the texture may repeat over the triangle: the copy its middle is in
    const float mx = (k[0].uv.x + k[1].uv.x + k[2].uv.x) / 3.0f, my = (k[0].uv.y + k[1].uv.y + k[2].uv.y) / 3.0f;
    const Vec2 d{want.x + std::floor(mx) - k[0].uv.x, want.y + std::floor(my) - k[0].uv.y};
    u = (d.x * ac.y - d.y * ac.x) / det;
    v = (ab.x * d.y - ab.y * d.x) / det;
    return u >= -1e-4f && v >= -1e-4f && u + v <= 1.0001f;
}

// The place of a triangle where a material shows the point `want` (0..1) of the texture: Newton's steps on the weights of
// the corners, from a few places of the triangle (a twirl has no way back that could be written down). One is enough for the
// small triangles of a fine mesh.
bool placeShowing(const UiSurface::Part& part, size_t view, size_t corner, bool front, Vec2 want, float& u, float& v) {
    const auto shown = [&](float x, float y) { return shownAt(part, view, Met{corner, x, y, 0.0f, front}); };
    constexpr float kStarts[][2] = {{1.0f / 3, 1.0f / 3}, {0.1f, 0.1f}, {0.8f, 0.1f}, {0.1f, 0.8f}, {0.45f, 0.45f}, {0.45f, 0.1f}, {0.1f, 0.45f}};
    for (const auto& start : std::span(kStarts, part.mesh->corners.size() > 3 * 64 ? 1 : std::size(kStarts))) {
        float x = start[0], y = start[1];
        // the copy of the texture that is there
        const UiSurface::Shown first = shown(x, y);
        const Vec2 copy{copyOf(first.uv.x, first.wrap), copyOf(first.uv.y, first.wrap)};
        const auto off = [&](float a, float b) {
            const UiSurface::Shown s = shown(a, b);
            return Vec2{onCopy(s.uv.x, copy.x, s.wrap) - want.x, onCopy(s.uv.y, copy.y, s.wrap) - want.y};
        };
        for (int step = 0; step < 12; ++step) {
            const Vec2 miss = off(x, y);
            if (std::fabs(miss.x) + std::fabs(miss.y) < 5e-4f) {
                if (x < -1e-3f || y < -1e-3f || x + y > 1.001f) break;
                u = x;
                v = y;
                return true;
            }
            constexpr float h = 1e-3f;
            const Vec2 dx = off(x + h, y), dy = off(x, y + h);
            const Vec2 ax{(dx.x - miss.x) / h, (dx.y - miss.y) / h}, ay{(dy.x - miss.x) / h, (dy.y - miss.y) / h};
            const float det = ax.x * ay.y - ax.y * ay.x;
            if (!std::isfinite(det) || std::fabs(det) < 1e-9f) break;
            x -= std::clamp((miss.x * ay.y - miss.y * ay.x) / det, -0.5f, 0.5f);
            y -= std::clamp((ax.x * miss.y - ax.y * miss.x) / det, -0.5f, 0.5f);
        }
    }
    return false;
}

// Whether a material shows the point where the mesh's own UVs have it: most leave them alone.
bool shownThere(const UiSurface::Part& part, size_t view, size_t corner, Vec2 want, float& u, float& v) {
    if (!placeOnMesh(part, corner, want, u, v)) return false;
    const UiSurface::Shown at = shownAt(part, view, Met{corner, u, v, 0.0f, true});
    const Vec2 is{onCopy(at.uv.x, copyOf(at.uv.x, at.wrap), at.wrap), onCopy(at.uv.y, copyOf(at.uv.y, at.wrap), at.wrap)};
    return std::fabs(is.x - want.x) + std::fabs(is.y - want.y) < 1e-3f;
}

}  // namespace

bool surfaceToView(const UiSurface& s, Vec2 point, float& px, float& py) {
    if (!s.valid || s.documentSize.x <= 0 || s.documentSize.y <= 0) return false;
    const Vec2 want{point.x / s.documentSize.x, point.y / s.documentSize.y};
    bool found = false;
    float best = 0.0f;
    for (const UiSurface::Part& part : s.parts) {
        if (!part.mesh) continue;
        for (size_t i = 0; i + 2 < part.mesh->corners.size(); i += 3) {
            const me::Vec3 a = toWorld(part, cornerOf(part, i)), eb = toWorld(part, cornerOf(part, i + 1)) - a, ec = toWorld(part, cornerOf(part, i + 2)) - a;
            float u = 0.0f, v = 0.0f;
            if (!part.shown && !placeOnMesh(part, i, want, u, v)) continue;
            for (size_t w = 0; w < s.views.size(); ++w) {
                const UiSurface::View& view = s.views[w];
                if (part.shown && !shownThere(part, w, i, want, u, v)) {
                    me::Vec3 eye;
                    if (!unproject(view.inverseViewProj, 0.0f, 0.0f, 0.0f, eye)) continue;
                    const bool front = me::dot(me::cross(eb, ec), a - eye) < 0.0f;
                    if ((!front && !part.twoSided) || !placeShowing(part, w, i, front, want, u, v)) continue;
                }
                const me::Vec3 p = a + eb * u + ec * v;
                const me::Mat4& m = view.viewProj;
                float r[4];
                for (int row = 0; row < 4; ++row) r[row] = m.m[0][row] * p.x + m.m[1][row] * p.y + m.m[2][row] * p.z + m.m[3][row];
                if (r[3] <= 1e-6f) continue;  // behind the camera
                const float x = view.x + (r[0] / r[3] * 0.5f + 0.5f) * view.width, y = view.y + (r[1] / r[3] * 0.5f + 0.5f) * view.height;
                me::Vec3 from;
                if (!unproject(view.inverseViewProj, r[0] / r[3], r[1] / r[3], 0.0f, from)) continue;
                if (!part.twoSided && me::dot(me::cross(eb, ec), p - from) >= 0.0f) continue;  // seen from behind
                const float depth = r[2] / r[3];
                if (found && depth >= best) continue;
                found = true;
                best = depth;
                px = x;
                py = y;
            }
        }
    }
    return found;
}

}  // namespace me::ui
