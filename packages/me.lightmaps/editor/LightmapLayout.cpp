#include "LightmapLayout.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <unordered_map>

#include "me/core/Hash.h"
#include "me/core/JobSystem.h"

namespace me::lightmaps {
namespace {

Vec3 positionOf(const MeshVertex& v) { return {v.position[0], v.position[1], v.position[2]}; }
Vec3 normalOf(const MeshVertex& v) { return {v.normal[0], v.normal[1], v.normal[2]}; }

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0], m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}
Vec3 axisOf(const Mat4& m, int k) { return {m.m[k][0], m.m[k][1], m.m[k][2]}; }
float length(Vec3 v) { return std::sqrt(lengthSq(v)); }
Vec3 unit(Vec3 v, Vec3 otherwise) {
    const float l = length(v);
    return l > 1e-20f ? v * (1.0f / l) : otherwise;
}

// Normals go through the inverse transpose, here as the cofactors (right for mirrored and squashed objects too).
struct NormalTransform {
    Vec3 x, y, z;
    explicit NormalTransform(const Mat4& m) {
        const Vec3 a = axisOf(m, 0), b = axisOf(m, 1), c = axisOf(m, 2);
        const float side = dot(cross(a, b), c) < 0.0f ? -1.0f : 1.0f;
        x = cross(b, c) * side, y = cross(c, a) * side, z = cross(a, b) * side;
    }
    Vec3 operator()(Vec3 n) const { return x * n.x + y * n.y + z * n.z; }
};

// The pieces of the unwrapped mesh: triangles that share vertices.
std::vector<uint32_t> chartsOf(const MeshData& mesh) {
    std::vector<uint32_t> parent(mesh.vertices.size());
    std::iota(parent.begin(), parent.end(), 0u);
    const auto root = [&](uint32_t v) {
        while (parent[v] != v) v = parent[v] = parent[parent[v]];
        return v;
    };
    // (vertices split for a hard edge or another color still are one piece where their uv is the same)
    std::unordered_map<uint64_t, uint32_t> at;
    at.reserve(mesh.vertices.size());
    for (uint32_t v = 0; v < mesh.vertices.size(); ++v) {
        const MeshVertex& m = mesh.vertices[v];
        uint64_t key = (uint64_t{m.lightUv[0]} << 16) | m.lightUv[1];
        for (float p : m.position) {
            uint32_t bits;
            std::memcpy(&bits, &p, 4);
            key = hashCombine(key, bits);
        }
        const auto [it, added] = at.try_emplace(key, v);
        if (!added) parent[root(v)] = root(it->second);
    }
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        parent[root(mesh.indices[t + 1])] = root(mesh.indices[t]);
        parent[root(mesh.indices[t + 2])] = root(mesh.indices[t]);
    }
    std::vector<uint32_t> charts(mesh.indices.size() / 3);
    for (size_t t = 0; t < charts.size(); ++t) charts[t] = root(mesh.indices[t * 3]);
    return charts;
}

struct Point2 {
    float x, y;
};

// The nearest point of a triangle, as weights of its corners, and how far it is (squared).
float nearestOnTriangle(const Point2 (&c)[3], Point2 p, float (&w)[3]) {
    const auto side = [](Point2 a, Point2 b, Point2 q) { return (b.x - a.x) * (q.y - a.y) - (b.y - a.y) * (q.x - a.x); };
    const float area = side(c[0], c[1], c[2]);
    if (std::fabs(area) > 1e-12f) {
        w[0] = side(c[1], c[2], p) / area, w[1] = side(c[2], c[0], p) / area, w[2] = 1.0f - w[0] - w[1];
        if (w[0] >= 0.0f && w[1] >= 0.0f && w[2] >= 0.0f) return 0.0f;
    }
    float best = 1e30f;
    for (int k = 0; k < 3; ++k) {
        const Point2 a = c[k], b = c[(k + 1) % 3];
        const float dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
        const float t = l2 > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0f, 1.0f) : 0.0f;
        const float ex = a.x + dx * t - p.x, ey = a.y + dy * t - p.y, d = ex * ex + ey * ey;
        if (d < best) {
            best = d;
            w[k] = 1.0f - t, w[(k + 1) % 3] = t, w[(k + 2) % 3] = 0.0f;
        }
    }
    return best;
}

// Whether filtering at some point of the triangle reads the texel at (x, y): the triangle meets the square of 2 x 2 around it.
bool reaches(const Point2 (&c)[3], float x, float y) {
    constexpr float kHalf = 0.999f;
    float lowX = 1e30f, highX = -1e30f, lowY = 1e30f, highY = -1e30f;
    for (const Point2& p : c) {
        lowX = std::min(lowX, p.x), highX = std::max(highX, p.x);
        lowY = std::min(lowY, p.y), highY = std::max(highY, p.y);
    }
    if (lowX > x + kHalf || highX < x - kHalf || lowY > y + kHalf || highY < y - kHalf) return false;
    for (int k = 0; k < 3; ++k) {
        const Point2 a = c[k], b = c[(k + 1) % 3], o = c[(k + 2) % 3];
        const float nx = a.y - b.y, ny = b.x - a.x;
        const float third = nx * (o.x - a.x) + ny * (o.y - a.y);
        const float middle = nx * (x - a.x) + ny * (y - a.y), reach = kHalf * (std::fabs(nx) + std::fabs(ny));
        if (middle - reach > std::max(third, 0.0f) || middle + reach < std::min(third, 0.0f)) return false;
    }
    return true;
}

uint32_t roundUp(double texels, uint32_t most) {
    const auto n = static_cast<uint32_t>(std::clamp(std::ceil(texels), 4.0, static_cast<double>(most)));
    return std::min((n + 3) / 4 * 4, most);
}

// Texels an object wants: as many as meters along its uv's u and v ask for (averaged over its surface).
void sizeOf(const BakeObject& o, const LayoutSettings& s, uint32_t& width, uint32_t& height, bool& cut) {
    double alongU = 0.0, alongV = 0.0, surface = 0.0;
    const MeshData& m = *o.data;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const MeshVertex &a = m.vertices[m.indices[t]], &b = m.vertices[m.indices[t + 1]], &c = m.vertices[m.indices[t + 2]];
        const Vec3 pa = transformPoint(o.toBake, positionOf(a));
        const Vec3 e1 = transformPoint(o.toBake, positionOf(b)) - pa, e2 = transformPoint(o.toBake, positionOf(c)) - pa;
        const double u1 = (b.lightUv[0] - a.lightUv[0]) / 65535.0, v1 = (b.lightUv[1] - a.lightUv[1]) / 65535.0;
        const double u2 = (c.lightUv[0] - a.lightUv[0]) / 65535.0, v2 = (c.lightUv[1] - a.lightUv[1]) / 65535.0;
        const double det = u1 * v2 - u2 * v1, area = static_cast<double>(length(cross(e1, e2)));
        if (std::fabs(det) < 1e-14 || !(area > 0.0)) continue;
        const Vec3 du = (e1 * static_cast<float>(v2) - e2 * static_cast<float>(v1)) * static_cast<float>(1.0 / det);
        const Vec3 dv = (e2 * static_cast<float>(u1) - e1 * static_cast<float>(u2)) * static_cast<float>(1.0 / det);
        alongU += area * static_cast<double>(length(du));
        alongV += area * static_cast<double>(length(dv));
        surface += area;
    }
    const double perMeter = static_cast<double>(std::max(s.texelsPerMeter, 1e-4f)) * std::max(o.resolution, 1e-4f);
    double w = surface > 0.0 ? alongU / surface * perMeter + 1.0 : 4.0, h = surface > 0.0 ? alongV / surface * perMeter + 1.0 : 4.0;
    cut = w > s.pageSize || h > s.pageSize;
    width = roundUp(w, s.pageSize), height = roundUp(h, s.pageSize);
    // pieces that lie too close for this many texels: more of them, until filtering reads no foreign ones
    for (int i = 0; i < 6; ++i) {
        if (uint64_t{width} * height > 512 * 512) break;  // (this large, the gaps the unwrapping left are wide enough)
        uint32_t clashes = 0;
        objectTexels(o, width, height, 0.0f, 0.0f, &clashes);
        if (!clashes || (width >= 128 && height >= 128) || (width >= s.pageSize && height >= s.pageSize)) break;
        width = roundUp(width * 1.3, s.pageSize), height = roundUp(height * 1.3, s.pageSize);
    }
}

// Rectangles in a page: the lowest place along the edge of what lies there already (a skyline).
class PagePacker {
public:
    explicit PagePacker(uint32_t size) : size_(size), line_{{0, 0, size}} {}
    bool place(uint32_t w, uint32_t h, uint32_t& outX, uint32_t& outY) {
        size_t best = line_.size();
        uint32_t bestTop = UINT32_MAX, bestWidth = 0, bestY = 0;
        for (size_t i = 0; i < line_.size(); ++i) {
            if (line_[i].x + w > size_) break;
            uint32_t y = 0, left = w;
            for (size_t k = i; left > 0; ++k) {
                y = std::max(y, line_[k].y);
                left -= std::min(left, line_[k].width);
            }
            if (y + h > size_ || y + h > bestTop || (y + h == bestTop && line_[i].width >= bestWidth)) continue;
            best = i, bestTop = y + h, bestWidth = line_[i].width, bestY = y;
        }
        if (best == line_.size()) return false;
        outX = line_[best].x, outY = bestY;
        Step top{outX, bestTop, w};
        line_.insert(line_.begin() + static_cast<std::ptrdiff_t>(best), top);
        for (size_t i = best + 1; i < line_.size();) {  // what it covers
            const uint32_t end = outX + w;
            if (line_[i].x >= end) break;
            const uint32_t covered = end - line_[i].x;
            if (line_[i].width > covered) {
                line_[i].x += covered, line_[i].width -= covered;
                break;
            }
            line_.erase(line_.begin() + static_cast<std::ptrdiff_t>(i));
        }
        for (size_t i = 0; i + 1 < line_.size();) {
            if (line_[i].y == line_[i + 1].y) line_[i].width += line_[i + 1].width, line_.erase(line_.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            else ++i;
        }
        return true;
    }

private:
    struct Step {
        uint32_t x, y, width;
    };
    uint32_t size_;
    std::vector<Step> line_;
};

uint64_t spread(uint64_t v) {  // 21 bits, two empty ones between each
    v &= 0x1FFFFF;
    v = (v | v << 32) & 0x1F00000000FFFFull;
    v = (v | v << 16) & 0x1F0000FF0000FFull;
    v = (v | v << 8) & 0x100F00F00F00F00Full;
    v = (v | v << 4) & 0x10C30C30C30C30C3ull;
    return (v | v << 2) & 0x1249249249249249ull;
}

}  // namespace

Layout layoutObjects(std::span<const BakeObject> objects, const LayoutSettings& settings) {
    Layout out;
    out.rects.resize(objects.size());
    std::vector<uint8_t> cut(objects.size(), 0);
    JobSystem::instance().parallelFor(objects.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            uint32_t w = 4, h = 4;
            bool c = false;
            sizeOf(objects[i], settings, w, h, c);
            out.rects[i].width = static_cast<uint16_t>(w), out.rects[i].height = static_cast<uint16_t>(h);
            cut[i] = c;
        }
    });
    if (const auto n = std::count(cut.begin(), cut.end(), 1); n > 0)
        out.notes.push_back(std::to_string(n) + (n == 1 ? " object is" : " objects are") + " larger than a page and " + (n == 1 ? "gets" : "get") +
                            " fewer texels per meter: larger pages, or split them");
    // along a curve that visits what is close together one after another (Morton order of the objects' middles)
    Vec3 low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    std::vector<Vec3> middle(objects.size());
    for (size_t i = 0; i < objects.size(); ++i) {
        Vec3 a{1e30f, 1e30f, 1e30f}, b{-1e30f, -1e30f, -1e30f};
        for (const MeshVertex& v : objects[i].data->vertices) {
            const Vec3 p = positionOf(v);
            a = {std::min(a.x, p.x), std::min(a.y, p.y), std::min(a.z, p.z)}, b = {std::max(b.x, p.x), std::max(b.y, p.y), std::max(b.z, p.z)};
        }
        const Vec3 m = middle[i] = transformPoint(objects[i].toBake, (a + b) * 0.5f);
        low = {std::min(low.x, m.x), std::min(low.y, m.y), std::min(low.z, m.z)}, high = {std::max(high.x, m.x), std::max(high.y, m.y), std::max(high.z, m.z)};
    }
    const float extent = std::max({high.x - low.x, high.y - low.y, high.z - low.z, 1e-3f});
    std::vector<std::pair<uint64_t, uint32_t>> order(objects.size());
    for (uint32_t i = 0; i < objects.size(); ++i) {
        const Vec3 p = (middle[i] - low) * (2097151.0f / extent);
        order[i] = {spread(static_cast<uint64_t>(p.x)) | spread(static_cast<uint64_t>(p.y)) << 1 | spread(static_cast<uint64_t>(p.z)) << 2, i};
    }
    std::sort(order.begin(), order.end());
    // page by page: as many of the next objects as could fill it, the high ones first; what finds no place goes first into the next
    std::vector<uint32_t> rest;
    for (size_t next = 0; next < order.size() || !rest.empty();) {
        std::vector<uint32_t> batch = std::move(rest);
        rest.clear();
        const uint64_t page = uint64_t{settings.pageSize} * settings.pageSize;
        uint64_t area = 0;
        for (uint32_t i : batch) area += uint64_t{out.rects[i].width} * out.rects[i].height;
        while (next < order.size() && area < page) {
            const uint32_t i = order[next++].second;
            area += uint64_t{out.rects[i].width} * out.rects[i].height;
            batch.push_back(i);
        }
        std::sort(batch.begin(), batch.end(), [&](uint32_t a, uint32_t b) {
            const LightmapRect &ra = out.rects[a], &rb = out.rects[b];
            return ra.height != rb.height ? ra.height > rb.height : ra.width != rb.width ? ra.width > rb.width : a < b;
        });
        PagePacker packer(settings.pageSize);
        for (uint32_t i : batch) {
            uint32_t x = 0, y = 0;
            if (!packer.place(out.rects[i].width, out.rects[i].height, x, y)) {
                rest.push_back(i);
                continue;
            }
            out.rects[i].page = out.pages;
            out.rects[i].x = static_cast<uint16_t>(x), out.rects[i].y = static_cast<uint16_t>(y);
        }
        ++out.pages;
    }
    return out;
}

std::vector<Texel> objectTexels(const BakeObject& object, uint32_t width, uint32_t height, float shiftX, float shiftY, uint32_t* clashes) {
    const MeshData& m = *object.data;
    const std::vector<uint32_t> charts = chartsOf(m);
    const NormalTransform toNormal(object.toBake);
    std::vector<Texel> out(size_t{width} * height);
    std::vector<float> distance(out.size(), 1e30f);
    std::vector<uint8_t> contested(clashes ? out.size() : 0, 0);
    for (size_t t = 0; t < charts.size(); ++t) {
        const MeshVertex* v[3];
        Point2 c[3];
        for (int k = 0; k < 3; ++k) {
            v[k] = &m.vertices[m.indices[t * 3 + static_cast<size_t>(k)]];
            c[k] = {static_cast<float>(v[k]->lightUv[0]) / 65535.0f * static_cast<float>(width - 1), static_cast<float>(v[k]->lightUv[1]) / 65535.0f * static_cast<float>(height - 1)};
        }
        const Vec3 p[3] = {transformPoint(object.toBake, positionOf(*v[0])), transformPoint(object.toBake, positionOf(*v[1])), transformPoint(object.toBake, positionOf(*v[2]))};
        Vec3 face = cross(p[1] - p[0], p[2] - p[0]);
        const float surface = length(face);
        const Vec3 n[3] = {toNormal(normalOf(*v[0])), toNormal(normalOf(*v[1])), toNormal(normalOf(*v[2]))};
        face = unit(face, {0, 1, 0});
        if (dot(face, n[0] + n[1] + n[2]) < 0.0f) face = face * -1.0f;  // (mirrored)
        const float inTexels = std::fabs((c[1].x - c[0].x) * (c[2].y - c[0].y) - (c[1].y - c[0].y) * (c[2].x - c[0].x));
        const float size = inTexels > 1e-9f ? std::sqrt(surface / inTexels) : 0.0f;
        const auto from = [](float a, float b, float d) { return static_cast<int>(std::floor(std::min({a, b, d}))); };
        const auto to = [](float a, float b, float d) { return static_cast<int>(std::ceil(std::max({a, b, d}))); };
        const int x0 = std::max(from(c[0].x, c[1].x, c[2].x), 0), x1 = std::min(to(c[0].x, c[1].x, c[2].x), static_cast<int>(width) - 1);
        const int y0 = std::max(from(c[0].y, c[1].y, c[2].y), 0), y1 = std::min(to(c[0].y, c[1].y, c[2].y), static_cast<int>(height) - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                if (!reaches(c, static_cast<float>(x), static_cast<float>(y))) continue;
                const size_t at = static_cast<size_t>(y) * width + static_cast<size_t>(x);
                Texel& o = out[at];
                if (clashes && o.chart != Texel::kNone && o.chart != charts[t] && !contested[at]) contested[at] = 1, ++*clashes;
                float w[3];
                const float d = nearestOnTriangle(c, {static_cast<float>(x) + shiftX, static_cast<float>(y) + shiftY}, w);
                if (d >= distance[at]) continue;
                distance[at] = d;
                o.chart = charts[t];
                o.position = p[0] * w[0] + p[1] * w[1] + p[2] * w[2];
                o.normal = unit(n[0] * w[0] + n[1] * w[1] + n[2] * w[2], face);
                o.face = face;
                o.size = size;
            }
    }
    return out;
}

std::vector<SeamPoint> objectSeams(const BakeObject& object, uint32_t width, uint32_t height) {
    const MeshData& m = *object.data;
    // edges by both ends' position and normal: the surface goes on smoothly over the ones that come twice with different uvs
    struct Edge {
        uint32_t a, b;
    };
    const auto keyOf = [&](uint32_t v) {
        uint64_t h = 0x5345414dull;
        for (float p : m.vertices[v].position) h = hashCombine(h, static_cast<uint64_t>(std::llround(static_cast<double>(p) * 1e5)));
        for (float n : m.vertices[v].normal) h = hashCombine(h, static_cast<uint64_t>(std::llround(static_cast<double>(n) * 50.0)));
        return h;
    };
    std::vector<uint64_t> keys(m.vertices.size());
    for (uint32_t v = 0; v < keys.size(); ++v) keys[v] = keyOf(v);
    std::unordered_map<uint64_t, std::vector<Edge>> edges;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3)
        for (size_t k = 0; k < 3; ++k) {
            Edge e{m.indices[t + k], m.indices[t + (k + 1) % 3]};
            if (keys[e.a] == keys[e.b]) continue;
            if (keys[e.a] > keys[e.b]) std::swap(e.a, e.b);
            edges[hashCombine(keys[e.a], keys[e.b])].push_back(e);
        }
    const auto texelOf = [&](uint32_t v) {
        return Point2{static_cast<float>(m.vertices[v].lightUv[0]) / 65535.0f * static_cast<float>(width - 1), static_cast<float>(m.vertices[v].lightUv[1]) / 65535.0f * static_cast<float>(height - 1)};
    };
    std::vector<SeamPoint> out;
    for (const auto& [key, same] : edges)
        for (size_t i = 0; i + 1 < same.size(); ++i) {
            const Edge &e = same[i], &f = same[i + 1];
            const Point2 a0 = texelOf(e.a), a1 = texelOf(e.b), b0 = texelOf(f.a), b1 = texelOf(f.b);
            const auto apart = [](Point2 p, Point2 q) { return std::hypot(p.x - q.x, p.y - q.y); };
            if (apart(a0, b0) < 0.01f && apart(a1, b1) < 0.01f) continue;
            const int steps = std::clamp(static_cast<int>(std::ceil(std::max(apart(a0, a1), apart(b0, b1)) * 2.0f)), 1, 4096);
            for (int s = 0; s <= steps; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(steps);
                const Point2 at[2] = {{a0.x + (a1.x - a0.x) * t, a0.y + (a1.y - a0.y) * t}, {b0.x + (b1.x - b0.x) * t, b0.y + (b1.y - b0.y) * t}};
                SeamPoint p;
                for (int side = 0; side < 2; ++side) {
                    const uint32_t x = std::min(static_cast<uint32_t>(std::max(at[side].x, 0.0f)), width - 2), y = std::min(static_cast<uint32_t>(std::max(at[side].y, 0.0f)), height - 2);
                    const float fx = at[side].x - static_cast<float>(x), fy = at[side].y - static_cast<float>(y);
                    for (uint32_t k = 0; k < 4; ++k) {
                        p.texel[side][k] = (y + k / 2) * width + x + k % 2;
                        p.weight[side][k] = (k % 2 ? fx : 1.0f - fx) * (k / 2 ? fy : 1.0f - fy);
                    }
                }
                out.push_back(p);
            }
        }
    return out;
}

}  // namespace me::lightmaps
