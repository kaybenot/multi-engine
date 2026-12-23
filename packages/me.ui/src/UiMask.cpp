// Masks of any shape (me/ui/UiMask.h): outlines, the exact inside test, ear clipping and cutting triangles.
#include "me/ui/UiMask.h"

#include <algorithm>
#include <cmath>

namespace me::ui {

namespace {

constexpr float kPi = 3.14159265358979f;

float cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
Vec2 sub(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }

// Segments of an arc of `radius` pixels spanning `angle` radians: about one every 3 pixels of its length.
int arcSegments(float radiusPixels, float angle, int least, int most) {
    return std::clamp(static_cast<int>(std::ceil(radiusPixels * angle / 3.0f)), least, most);
}

// Drops repeated points (and the last one when it repeats the first).
void dropRepeats(std::vector<Vec2>& points) {
    auto same = [](Vec2 a, Vec2 b) { return std::fabs(a.x - b.x) < 1e-5f && std::fabs(a.y - b.y) < 1e-5f; };
    points.erase(std::unique(points.begin(), points.end(), same), points.end());
    while (points.size() > 1 && same(points.front(), points.back())) points.pop_back();
}

}  // namespace

float signedArea(std::span<const Vec2> polygon) {
    float a = 0.0f;
    for (size_t i = 0, n = polygon.size(); i < n; ++i) a += cross(polygon[i], polygon[(i + 1) % n]);
    return a * 0.5f;
}

bool isConvex(std::span<const Vec2> polygon) {
    const size_t n = polygon.size();
    if (n < 3) return false;
    int sign = 0;
    for (size_t i = 0; i < n; ++i) {
        const float c = cross(sub(polygon[(i + 1) % n], polygon[i]), sub(polygon[(i + 2) % n], polygon[(i + 1) % n]));
        if (std::fabs(c) < 1e-9f) continue;
        const int s = c > 0 ? 1 : -1;
        if (sign == 0) sign = s;
        else if (s != sign) return false;
    }
    return sign != 0;
}

bool pointInPolygon(std::span<const Vec2> polygon, Vec2 p) {
    bool inside = false;
    for (size_t i = 0, n = polygon.size(), j = n - 1; i < n; j = i++) {
        const Vec2 a = polygon[i], b = polygon[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) inside = !inside;
    }
    return inside;
}

bool triangulatePolygon(std::span<const Vec2> polygon, std::vector<uint32_t>& out) {
    out.clear();
    const size_t n = polygon.size();
    if (n < 3) return false;
    std::vector<uint32_t> left(n);
    for (size_t i = 0; i < n; ++i) left[i] = static_cast<uint32_t>(i);
    if (signedArea(polygon) < 0.0f) std::reverse(left.begin(), left.end());  // walk it with a positive area
    auto ear = [&](size_t k) {
        const size_t m = left.size();
        const Vec2 a = polygon[left[(k + m - 1) % m]], b = polygon[left[k]], c = polygon[left[(k + 1) % m]];
        if (cross(sub(b, a), sub(c, b)) <= 1e-9f) return false;  // a reflex (or flat) corner
        for (size_t q = 0; q < m; ++q) {
            if (q == k || q == (k + m - 1) % m || q == (k + 1) % m) continue;
            const Vec2 p = polygon[left[q]];
            // another corner inside (or on the edges of) the triangle a, b, c: not an ear
            if (cross(sub(b, a), sub(p, a)) >= 0 && cross(sub(c, b), sub(p, b)) >= 0 && cross(sub(a, c), sub(p, c)) >= 0) return false;
        }
        return true;
    };
    while (left.size() > 3) {
        bool found = false;
        for (size_t k = 0; k < left.size(); ++k) {
            if (!ear(k)) continue;
            const size_t m = left.size();
            out.insert(out.end(), {left[(k + m - 1) % m], left[k], left[(k + 1) % m]});
            left.erase(left.begin() + static_cast<ptrdiff_t>(k));
            found = true;
            break;
        }
        if (!found) return false;  // edges cross: not a simple polygon
    }
    out.insert(out.end(), {left[0], left[1], left[2]});
    // edges that cross can still leave ears; then the triangles do not add up to the outline's area
    float area = 0.0f;
    for (size_t t = 0; t + 2 < out.size(); t += 3) {
        const Vec2 tri[3] = {polygon[out[t]], polygon[out[t + 1]], polygon[out[t + 2]]};
        area += std::fabs(signedArea(tri));
    }
    const float whole = std::fabs(signedArea(polygon));
    return whole > 1e-12f && std::fabs(area - whole) <= whole * 1e-3f;
}

void maskOutline(const MaskDesc& mask, const Rect& r, float radius, float pixelsPerUnit, std::vector<Vec2>& out) {
    out.clear();
    if (r.w <= 0.0f || r.h <= 0.0f) return;
    const float ppu = std::max(pixelsPerUnit, 1e-3f);
    switch (mask.shape) {
        case MaskShape::None:
        case MaskShape::Count: return;
        case MaskShape::Ellipse: {
            const Vec2 c = r.center();
            const float rx = r.w * 0.5f, ry = r.h * 0.5f;
            const int n = arcSegments(std::max(rx, ry) * ppu, 2.0f * kPi, 12, 256);
            for (int i = 0; i < n; ++i) {
                const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(n);
                out.push_back({c.x + std::cos(a) * rx, c.y + std::sin(a) * ry});  // y down: a positive area
            }
            return;
        }
        case MaskShape::Rounded: {
            const float rad = std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f);
            // corners clockwise on screen from the top-left: top-left, top-right, bottom-right, bottom-left
            const Vec2 centers[4] = {{r.x + rad, r.y + rad}, {r.right() - rad, r.y + rad}, {r.right() - rad, r.bottom() - rad}, {r.x + rad, r.bottom() - rad}};
            const int n = rad > 0.0f ? arcSegments(rad * ppu, kPi * 0.5f, 2, 32) : 0;
            for (int k = 0; k < 4; ++k) {
                const float start = kPi + kPi * 0.5f * static_cast<float>(k);  // top-left arc from the left (180°) to the top (270°)
                if (n == 0) {
                    out.push_back(centers[k]);
                    continue;
                }
                for (int i = 0; i <= n; ++i) {
                    const float a = start + kPi * 0.5f * static_cast<float>(i) / static_cast<float>(n);
                    out.push_back({centers[k].x + std::cos(a) * rad, centers[k].y + std::sin(a) * rad});
                }
            }
            dropRepeats(out);
            return;
        }
        case MaskShape::Image: {
            if (mask.image) out = {{r.x, r.y}, {r.right(), r.y}, {r.right(), r.bottom()}, {r.x, r.bottom()}};
            return;
        }
        case MaskShape::Polygon: {
            if (mask.points.size() < 3) return;
            for (const Vec2& p : mask.points) out.push_back({r.x + p.x * r.w, r.y + p.y * r.h});
            dropRepeats(out);
            if (out.size() < 3 || std::fabs(signedArea(out)) < 1e-9f) {
                out.clear();
                return;
            }
            if (signedArea(out) < 0.0f) std::reverse(out.begin(), out.end());
            return;
        }
    }
}

bool maskContains(const MaskDesc& mask, const Rect& r, float radius, Vec2 p) {
    switch (mask.shape) {
        case MaskShape::None:
        case MaskShape::Count: return true;
        case MaskShape::Ellipse: {
            if (r.w <= 0.0f || r.h <= 0.0f) return false;
            const Vec2 c = r.center();
            const float dx = (p.x - c.x) / (r.w * 0.5f), dy = (p.y - c.y) / (r.h * 0.5f);
            return dx * dx + dy * dy <= 1.0f;
        }
        case MaskShape::Rounded: {
            if (!r.contains(p)) return false;
            const float rad = std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f);
            if (rad <= 0.0f) return true;
            // the nearest corner's circle, where the point is in that corner's square
            const float cx = std::clamp(p.x, r.x + rad, r.right() - rad), cy = std::clamp(p.y, r.y + rad, r.bottom() - rad);
            const float dx = p.x - cx, dy = p.y - cy;
            return dx * dx + dy * dy <= rad * rad;
        }
        case MaskShape::Image: return !mask.image || r.contains(p);
        case MaskShape::Polygon: {
            if (mask.points.size() < 3) return true;  // drawn without a mask too
            std::vector<Vec2> outline;
            maskOutline(mask, r, radius, 1.0f, outline);
            return outline.empty() || pointInPolygon(outline, p);
        }
    }
    return true;
}

Rect maskImageUv(ImageMode mode, Vec2 size, Vec2 image) {
    if ((mode != ImageMode::Fit && mode != ImageMode::Fill) || size.x <= 0 || size.y <= 0 || image.x <= 0 || image.y <= 0) return {0, 0, 1, 1};
    const float kx = size.x / image.x, ky = size.y / image.y;
    const float k = mode == ImageMode::Fit ? std::min(kx, ky) : std::max(kx, ky);
    const float w = kx / k, h = ky / k;  // how much of the picture the rect covers
    return {(1.0f - w) * 0.5f, (1.0f - h) * 0.5f, w, h};
}

// ============================================================================ cutting

void MaskClipper::setOutline(std::span<const Vec2> outline) {
    parts_.clear();
    convex_ = false;
    if (outline.size() < 3) return;
    std::vector<Vec2> points(outline.begin(), outline.end());
    if (signedArea(points) < 0.0f) std::reverse(points.begin(), points.end());
    auto addPart = [&](std::vector<Vec2> p) {
        Part part;
        part.min = part.max = p[0];
        for (const Vec2& v : p) {
            part.min = {std::min(part.min.x, v.x), std::min(part.min.y, v.y)};
            part.max = {std::max(part.max.x, v.x), std::max(part.max.y, v.y)};
        }
        part.points = std::move(p);
        parts_.push_back(std::move(part));
    };
    if (isConvex(points)) {
        convex_ = true;
        addPart(std::move(points));
    } else {
        std::vector<uint32_t> triangles;
        triangulatePolygon(points, triangles);  // a polygon whose edges cross keeps what was found
        for (size_t t = 0; t + 2 < triangles.size(); t += 3) {
            std::vector<Vec2> tri{points[triangles[t]], points[triangles[t + 1]], points[triangles[t + 2]]};
            if (signedArea(tri) <= 1e-9f) continue;
            addPart(std::move(tri));
        }
    }
    if (parts_.empty()) return;
    min_ = parts_[0].min;
    max_ = parts_[0].max;
    for (const Part& p : parts_) {
        min_ = {std::min(min_.x, p.min.x), std::min(min_.y, p.min.y)};
        max_ = {std::max(max_.x, p.max.x), std::max(max_.y, p.max.y)};
    }
}

MaskClipper::Result MaskClipper::clip(Vec2 a, Vec2 b, Vec2 c, Pieces& out) {
    if (parts_.empty()) return Result::Inside;  // no outline: nothing is cut
    const Vec2 tmin{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y})};
    const Vec2 tmax{std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y})};
    if (tmax.x < min_.x || tmax.y < min_.y || tmin.x > max_.x || tmin.y > max_.y) return Result::Outside;
    auto insideEdge = [](Vec2 from, Vec2 to, Vec2 p) { return cross(sub(to, from), sub(p, from)); };
    if (convex_) {  // all three corners inside a convex outline: the whole triangle is
        const std::vector<Vec2>& poly = parts_[0].points;
        bool all = true;
        for (size_t i = 0, n = poly.size(); i < n && all; ++i)
            for (Vec2 p : {a, b, c})
                if (insideEdge(poly[i], poly[(i + 1) % n], p) < 0.0f) {
                    all = false;
                    break;
                }
        if (all) return Result::Inside;
    }
    const size_t before = out.counts.size();
    for (const Part& part : parts_) {
        if (tmax.x < part.min.x || tmax.y < part.min.y || tmin.x > part.max.x || tmin.y > part.max.y) continue;
        // Sutherland-Hodgman: the triangle cut by each edge of the convex part
        a_.clear();
        a_.push_back({a, {1, 0, 0}});
        a_.push_back({b, {0, 1, 0}});
        a_.push_back({c, {0, 0, 1}});
        const std::vector<Vec2>& poly = part.points;
        for (size_t i = 0, n = poly.size(); i < n && !a_.empty(); ++i) {
            const Vec2 from = poly[i], to = poly[(i + 1) % n];
            b_.clear();
            for (size_t k = 0, m = a_.size(); k < m; ++k) {
                const Corner& p = a_[k];
                const Corner& q = a_[(k + 1) % m];
                const float dp = insideEdge(from, to, p.pos), dq = insideEdge(from, to, q.pos);
                if (dp >= 0.0f) b_.push_back(p);
                if ((dp >= 0.0f) != (dq >= 0.0f)) {
                    const float t = dp / (dp - dq);
                    Corner x;
                    x.pos = {p.pos.x + (q.pos.x - p.pos.x) * t, p.pos.y + (q.pos.y - p.pos.y) * t};
                    for (int w = 0; w < 3; ++w) x.w[w] = p.w[w] + (q.w[w] - p.w[w]) * t;
                    b_.push_back(x);
                }
            }
            std::swap(a_, b_);
        }
        if (a_.size() < 3) continue;
        out.corners.insert(out.corners.end(), a_.begin(), a_.end());
        out.counts.push_back(static_cast<uint32_t>(a_.size()));
    }
    return out.counts.size() > before ? Result::Cut : Result::Outside;
}

}  // namespace me::ui
