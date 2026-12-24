// The pointer on documents shown by meshes (me/ui/UiSurface.h): rays against triangles, UVs and back, presses that
// hold on to a mesh, meshes in the way.
#include "me/ui/UiSurface.h"

#include <algorithm>
#include <cmath>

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

float wrap(float v) { return v >= 0.0f && v <= 1.0f ? v : v - std::floor(v); }

// A ray at a triangle or its plane: from + dir * t, the weights of the second and third corner.
struct Met {
    size_t corner = 0;
    float u = 0, v = 0, t = 0;
};

// Moeller-Trumbore, in the world: mirrored scales turn a triangle around there as they do on the GPU. `det` > 0: the
// triangle's front (counterclockwise) faces the ray.
bool meetPlane(const UiSurface::Part& part, size_t i, me::Vec3 from, me::Vec3 dir, Met& out, float* det = nullptr) {
    const me::Vec3 a = toWorld(part, cornerOf(part, i)), ab = toWorld(part, cornerOf(part, i + 1)) - a, ac = toWorld(part, cornerOf(part, i + 2)) - a;
    const me::Vec3 q = me::cross(dir, ac);
    const float d = me::dot(ab, q);
    if (det) *det = d;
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
    for (size_t p = 0; p < s.parts.size(); ++p) {
        Met met;
        if (!nearestTriangle(s.parts[p], from, to - from, found ? out.depth : 1.0f, met)) continue;
        found = true;
        out.part = p;
        out.corner = met.corner;
        out.depth = met.t;
        out.uv = uvAt(*s.parts[p].mesh, met);
    }
    if (!found) return false;
    // (rounding at a texture's very edge does not wrap to the other side)
    auto settle = [](float v) { return v > -1e-4f && v < 1.0001f ? std::clamp(v, 0.0f, 1.0f) : wrap(v); };
    out.point = {settle(out.uv.x) * s.documentSize.x, settle(out.uv.y) * s.documentSize.y};
    out.view = static_cast<size_t>(view - s.views.data());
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
    hold.corner = hit.corner;
    hold.tile = {std::round(hit.uv.x - hit.point.x / s.documentSize.x), std::round(hit.uv.y - hit.point.y / s.documentSize.y)};
    hold.point = hit.point;
    return hold;
}

bool heldPoint(const UiSurface& s, float px, float py, UiSurfaceHold& hold, Vec2& out) {
    out = hold.point;
    if (!s.valid || hold.view >= s.views.size()) return false;
    const auto part = std::find_if(s.parts.begin(), s.parts.end(), [&](const UiSurface::Part& p) { return p.entity == hold.entity; });
    me::Vec3 from, to;
    if (part == s.parts.end() || !part->mesh || !viewRay(s.views[hold.view], px, py, from, to)) return false;
    Met met;
    const bool on = nearestTriangle(*part, from, to - from, 1.0f, met);
    if (on) {
        hold.corner = met.corner;
    } else {
        // on the plane of the triangle it left; a ray that never meets it (past its horizon) leaves the point where it was
        if (hold.corner + 2 >= part->mesh->corners.size() || !meetPlane(*part, hold.corner, from, to - from, met) || met.t < 0.0f) return false;
    }
    const Vec2 uv = uvAt(*part->mesh, met);
    const Vec2 at{uv.x - hold.tile.x, uv.y - hold.tile.y};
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

bool surfaceToView(const UiSurface& s, Vec2 point, float& px, float& py) {
    if (!s.valid || s.documentSize.x <= 0 || s.documentSize.y <= 0) return false;
    const Vec2 want{point.x / s.documentSize.x, point.y / s.documentSize.y};
    bool found = false;
    float best = 0.0f;
    for (const UiSurface::Part& part : s.parts) {
        if (!part.mesh) continue;
        for (size_t i = 0; i + 2 < part.mesh->corners.size(); i += 3) {
            const UiSurfaceMesh::Corner* k = &part.mesh->corners[i];
            const Vec2 ab{k[1].uv.x - k[0].uv.x, k[1].uv.y - k[0].uv.y}, ac{k[2].uv.x - k[0].uv.x, k[2].uv.y - k[0].uv.y};
            const float det = ab.x * ac.y - ab.y * ac.x;
            if (std::fabs(det) < 1e-12f) continue;
            // the texture may repeat over the triangle: the copy its middle is in
            const float mx = (k[0].uv.x + k[1].uv.x + k[2].uv.x) / 3.0f, my = (k[0].uv.y + k[1].uv.y + k[2].uv.y) / 3.0f;
            const Vec2 d{want.x + std::floor(mx) - k[0].uv.x, want.y + std::floor(my) - k[0].uv.y};
            const float u = (d.x * ac.y - d.y * ac.x) / det, v = (ab.x * d.y - ab.y * d.x) / det;
            if (u < -1e-4f || v < -1e-4f || u + v > 1.0001f) continue;
            const me::Vec3 a = toWorld(part, cornerOf(part, i)), eb = toWorld(part, cornerOf(part, i + 1)) - a, ec = toWorld(part, cornerOf(part, i + 2)) - a;
            const me::Vec3 p = a + eb * u + ec * v;
            for (const UiSurface::View& view : s.views) {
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
