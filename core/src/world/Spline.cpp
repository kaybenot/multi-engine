#include "me/world/Spline.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string_view>

#include "me/core/Hash.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

namespace {

// A piece between two points: a cubic from a to b that leaves with da and arrives with db (per unit of t).
struct Cubic {
    Vec3 a, da, b, db;
    Vec3 position(float t) const {
        const float t2 = t * t, t3 = t2 * t;
        return a * (2 * t3 - 3 * t2 + 1) + da * (t3 - 2 * t2 + t) + b * (3 * t2 - 2 * t3) + db * (t3 - t2);
    }
    Vec3 derivative(float t) const {
        const float t2 = t * t;
        return (b - a) * (6 * t - 6 * t2) + da * (3 * t2 - 4 * t + 1) + db * (3 * t2 - 2 * t);
    }
    // The way it goes, unit length: at an end with a handle of no length, where it stands still, the way it leaves or arrives.
    Vec3 direction(float t) const {
        Vec3 d = derivative(t);
        const float enough = 1e-6f * distanceSq(a, b);
        for (float aside = 0.01f; lengthSq(d) <= enough && aside < 0.5f; aside *= 2.0f) d = derivative(t < 0.5f ? t + aside : t - aside);
        return lengthSq(d) > 0.0f ? normalize(d) : normalize(b - a);
    }
};

float norm(Vec3 v) { return std::sqrt(lengthSq(v)); }

// Meters between two places of a piece (Gauss-Legendre, 3 points: exact far beyond float precision on short stretches).
float stretch(const Cubic& c, float t0, float t1) {
    const float mid = 0.5f * (t0 + t1), half = 0.5f * (t1 - t0);
    constexpr float x = 0.7745966692f;
    return half * (8.0f * norm(c.derivative(mid)) + 5.0f * (norm(c.derivative(mid - x * half)) + norm(c.derivative(mid + x * half)))) / 9.0f;
}

Vec3 turned(Vec3 v, Vec3 axis, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.0f - c));
}

// `up` made square to the direction; false when it (almost) points along it.
bool square(Vec3 up, Vec3 tangent, Vec3& out) {
    const Vec3 across = up - tangent * dot(up, tangent);
    if (lengthSq(across) < 1e-3f) return false;
    out = normalize(across);
    return true;
}

// The points around the ends of a piece. The ends of an open curve go straight on; those of the roads' curve stand still.
Vec3 pointAt(const SplineShape& shape, int i) {
    const int n = static_cast<int>(shape.points.size());
    const auto at = [&](int k) { return shape.points[static_cast<size_t>(k)].position; };
    if (shape.closed) return at((i % n + n) % n);
    if (shape.kind == SplineKind::UniformCatmullRom) return at(std::clamp(i, 0, n - 1));
    if (i < 0) return at(0) * 2.0f - at(1);
    if (i >= n) return at(n - 1) * 2.0f - at(n - 2);
    return at(i);
}

// The centripetal Catmull-Rom piece from p1 to p2.
Cubic centripetal(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3) {
    const float d0 = std::sqrt(norm(p1 - p0)), d1 = std::sqrt(norm(p2 - p1)), d2 = std::sqrt(norm(p3 - p2));
    if (d1 <= 0.0f) return {p1, {}, p2, {}};
    const Vec3 m1 = d0 > 0.0f ? ((p1 - p0) * (1 / d0) - (p2 - p0) * (1 / (d0 + d1)) + (p2 - p1) * (1 / d1)) * d1 : p2 - p1;
    const Vec3 m2 = d2 > 0.0f ? ((p2 - p1) * (1 / d1) - (p3 - p1) * (1 / (d1 + d2)) + (p3 - p2) * (1 / d2)) * d1 : p2 - p1;
    return {p1, m1, p2, m2};
}

SplineHandles handlesAt(const SplineShape& shape, size_t i) { return i < shape.handles.size() ? shape.handles[i] : SplineHandles{}; }
bool automatic(const SplineHandles& h) { return h.mode == static_cast<uint32_t>(SplineHandleMode::Auto); }

// Piece i, from point i to the next one.
Cubic pieceOf(const SplineShape& shape, int i) {
    const Vec3 p0 = pointAt(shape, i - 1), p1 = pointAt(shape, i), p2 = pointAt(shape, i + 1), p3 = pointAt(shape, i + 2);
    switch (shape.kind) {
        case SplineKind::BSpline: return {(p0 + p1 * 4.0f + p2) * (1.0f / 6.0f), (p2 - p0) * 0.5f, (p1 + p2 * 4.0f + p3) * (1.0f / 6.0f), (p3 - p1) * 0.5f};
        case SplineKind::Linear: return {p1, p2 - p1, p2, p2 - p1};
        case SplineKind::UniformCatmullRom: return {p1, (p2 - p0) * 0.5f, p2, (p3 - p1) * 0.5f};
        case SplineKind::Bezier: {
            Cubic c = centripetal(p0, p1, p2, p3);
            const SplineHandles from = handlesAt(shape, static_cast<size_t>(i)), to = handlesAt(shape, static_cast<size_t>(i + 1) % shape.points.size());
            if (!automatic(from)) c.da = from.out * 3.0f;
            if (!automatic(to)) c.db = to.in * -3.0f;
            return c;
        }
        default: return centripetal(p0, p1, p2, p3);
    }
}

int pieceCount(const SplineShape& shape) {
    const int n = static_cast<int>(shape.points.size());
    return n < 2 ? 0 : shape.closed && n > 2 ? n : n - 1;
}

std::vector<Cubic> piecesOf(const SplineShape& shape) {
    std::vector<Cubic> out(static_cast<size_t>(pieceCount(shape)));
    for (size_t i = 0; i < out.size(); ++i) out[i] = pieceOf(shape, static_cast<int>(i));
    return out;
}

bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Without points that are not numbers and points twice in one place (they have no direction).
SplineShape cleaned(const SplineShape& shape) {
    SplineShape out;
    out.kind = shape.kind;
    out.carryUp = shape.carryUp;
    for (size_t i = 0; i < shape.points.size(); ++i) {
        SplinePoint q = shape.points[i];
        SplineHandles h = handlesAt(shape, i);
        if (!finite(q.position)) continue;
        if (!std::isfinite(q.roll)) q.roll = 0.0f;
        if (!finite(h.in) || !finite(h.out)) h = {};
        if (!out.points.empty() && distanceSq(out.points.back().position, q.position) <= 1e-6f) continue;
        out.points.push_back(q);
        out.handles.push_back(h);
    }
    if (shape.closed && out.points.size() > 1 && distanceSq(out.points.front().position, out.points.back().position) <= 1e-6f) {
        out.points.pop_back();
        out.handles.pop_back();
    }
    out.closed = shape.closed && out.points.size() > 2;
    return out;
}

// How far apart samples may be for the sharpest bend: about a ninth of a radian each; a corner within 5 cm.
float tightest(const std::vector<Cubic>& cubic, const std::vector<float>& along, int parts, bool closed) {
    constexpr float kCorner = 0.05f;
    float wanted = 1.0f;
    Vec3 last = closed ? cubic.back().direction(1.0f) : cubic.front().direction(0.0f);
    for (size_t i = 0; i < cubic.size(); ++i)
        for (int k = 0; k <= parts; ++k) {
            const Vec3 now = cubic[i].direction(static_cast<float>(k) / static_cast<float>(parts));
            const float turn = std::sqrt(distanceSq(now, last));
            last = now;
            if (turn < 1e-3f) continue;
            const size_t at = i * static_cast<size_t>(parts) + static_cast<size_t>(k);
            const float stretch = k ? along[at] - along[at - 1] : 0.0f;  // (0: a corner between two pieces)
            wanted = std::min(wanted, std::max(kCorner, stretch * 0.11f / turn));
        }
    return wanted;
}

}  // namespace

Quat SplinePlace::rotation() const {
    const Vec3 right = cross(tangent, up);
    const float m[3][3] = {{right.x, up.x, -tangent.x}, {right.y, up.y, -tangent.y}, {right.z, up.z, -tangent.z}};
    return normalize(quatFromMatrix(m));
}

std::shared_ptr<const SplineCurve> SplineCurve::build(std::span<const SplinePoint> points, bool closed, bool carryUp) {
    SplineShape shape;
    shape.points.assign(points.begin(), points.end());
    shape.closed = closed;
    shape.carryUp = carryUp;
    return build(shape);
}

std::shared_ptr<const SplineCurve> SplineCurve::build(const SplineShape& given) {
    const SplineShape shape = cleaned(given);
    const std::vector<SplinePoint>& p = shape.points;
    if (p.size() < 2) return nullptr;
    const bool closed = shape.closed, carryUp = shape.carryUp;
    const std::vector<Cubic> cubic = piecesOf(shape);
    const int pieces = static_cast<int>(cubic.size());
    float shortest = FLT_MAX;
    for (int i = 0; i < pieces; ++i)
        shortest = std::min(shortest, norm(p[static_cast<size_t>(i + 1) % p.size()].position - p[static_cast<size_t>(i)].position));

    // distance along the curve at every 1/64 of each piece
    constexpr int kParts = 64;
    std::vector<float> along(static_cast<size_t>(pieces) * kParts + 1, 0.0f);
    double total = 0.0;
    for (int i = 0; i < pieces; ++i)
        for (int k = 0; k < kParts; ++k) {
            total += stretch(cubic[static_cast<size_t>(i)], static_cast<float>(k) / kParts, static_cast<float>(k + 1) / kParts);
            along[static_cast<size_t>(i) * kParts + static_cast<size_t>(k) + 1] = static_cast<float>(total);
        }
    auto curve = std::make_shared<SplineCurve>();
    curve->closed_ = closed;
    curve->length_ = static_cast<float>(total);

    // samples at even distances, dense enough for the tightest piece
    float wanted = std::min(shortest / 8.0f, 1.0f);
    if (shape.kind != SplineKind::CatmullRom) wanted = std::min(wanted, tightest(cubic, along, kParts, closed));
    wanted = std::max(wanted, curve->length_ / 262144.0f);
    const size_t steps = std::max<size_t>(8, static_cast<size_t>(std::ceil(curve->length_ / wanted)));
    curve->step_ = curve->length_ / static_cast<float>(steps);
    curve->samples_.resize(steps + 1);
    std::vector<float> roll(steps + 1);
    size_t part = 0;
    for (size_t i = 0; i <= steps; ++i) {
        const float s = i == steps ? curve->length_ : curve->step_ * static_cast<float>(i);
        while (part + 2 < along.size() && along[part + 1] < s) ++part;
        const Cubic& c = cubic[part / kParts];
        const float t0 = static_cast<float>(part % kParts) / kParts;
        const float span = along[part + 1] - along[part];
        float t = t0 + (span > 0.0f ? std::clamp((s - along[part]) / span, 0.0f, 1.0f) : 0.0f) / kParts;
        const float speed = norm(c.derivative(t));
        if (speed > 1e-6f) t = std::clamp(t + (s - along[part] - stretch(c, t0, t)) / speed, t0, t0 + 1.0f / kParts);
        curve->samples_[i].position = c.position(t);
        curve->samples_[i].tangent = c.direction(t);
        const size_t from = part / kParts, to = (from + 1) % p.size();
        roll[i] = p[from].roll + (p[to].roll - p[from].roll) * (t * t * (3 - 2 * t));
    }
    if (closed) curve->samples_[steps] = curve->samples_[0];

    // up: the entity's Y where the curve does not run along it, else (or with carryUp) the one before, turned with the curve
    const Vec3 y{0, 1, 0};
    Vec3 up;
    if (!square(y, curve->samples_[0].tangent, up) && !square({0, 0, 1}, curve->samples_[0].tangent, up)) up = {1, 0, 0};
    curve->samples_[0].up = up;
    for (size_t i = 1; i <= steps; ++i) {
        const Sample& a = curve->samples_[i - 1];
        Sample& b = curve->samples_[i];
        if (carryUp || !square(y, b.tangent, up)) {
            // the least turn that takes one direction to the other takes the up along
            const Vec3 axis = cross(a.tangent, b.tangent);
            const float sine = norm(axis);
            Vec3 carried = a.up;
            if (sine > 1e-7f) carried = turned(a.up, axis * (1.0f / sine), std::atan2(sine, dot(a.tangent, b.tangent)));
            if (!square(carried, b.tangent, up)) up = a.up;
        }
        b.up = up;
    }
    if (closed && carryUp) {  // around a closed curve the up may come back turned: the difference spread over all of it
        const Vec3 first = curve->samples_[0].up, last = curve->samples_[steps].up, tangent = curve->samples_[0].tangent;
        const float twist = std::atan2(dot(cross(last, first), tangent), dot(last, first));
        for (size_t i = 0; i <= steps; ++i) {
            Sample& s = curve->samples_[i];
            s.up = turned(s.up, s.tangent, twist * static_cast<float>(i) / static_cast<float>(steps));
        }
    }
    for (size_t i = 0; i <= steps; ++i)
        if (roll[i] != 0.0f) curve->samples_[i].up = turned(curve->samples_[i].up, curve->samples_[i].tangent, roll[i]);
    return curve;
}

SplinePlace SplineCurve::at(float distance) const {
    if (!std::isfinite(distance)) distance = 0.0f;
    if (closed_) {
        distance = std::fmod(distance, length_);
        if (distance < 0.0f) distance += length_;
    }
    distance = std::clamp(distance, 0.0f, length_);
    const float place = distance / step_;
    const size_t i = std::min(static_cast<size_t>(place), samples_.size() - 2);
    const float t = std::clamp(place - static_cast<float>(i), 0.0f, 1.0f);
    const Sample &a = samples_[i], &b = samples_[i + 1];
    const Cubic c{a.position, a.tangent * step_, b.position, b.tangent * step_};
    SplinePlace out;
    out.position = c.position(t);
    out.tangent = normalize(c.derivative(t));
    if (!square(lerp(a.up, b.up, t), out.tangent, out.up)) out.up = a.up;
    return out;
}

float SplineCurve::closest(Vec3 point) const {
    size_t best = 0;
    float bestSq = FLT_MAX;
    for (size_t i = 0; i < samples_.size(); ++i)
        if (const float d = distanceSq(samples_[i].position, point); d < bestSq) {
            bestSq = d;
            best = i;
        }
    const float from = static_cast<float>(best) * step_;
    const float found = closed_ ? closestFrom(point, from, -length_, 2.0f * length_) : closestFrom(point, from, 0.0f, length_);
    const float wrapped = closed_ ? std::fmod(found + length_, length_) : found;
    return wrapped;
}

float SplineCurve::closestFrom(Vec3 point, float from, float lo, float hi) const {
    float s = std::clamp(from, lo, hi);
    // downhill in steps of a sample
    float here = distanceSqAt(point, s);
    for (const float direction : {step_, -step_}) {
        bool moved = false;
        for (size_t guard = 0; guard < samples_.size(); ++guard) {
            const float next = std::clamp(s + direction, lo, hi);
            const float there = next == s ? here : distanceSqAt(point, next);
            if (there >= here) break;
            s = next;
            here = there;
            moved = true;
        }
        if (moved) break;
    }
    // then to where the line to the point is square to the curve: exact in a step or two for a body close to its curve
    float a = std::max(lo, s - step_), b = std::min(hi, s + step_);
    for (int i = 0; i < 16; ++i) {
        const SplinePlace place = at(s);
        const float slope = dot(place.position - point, place.tangent);  // > 0: the nearest place is before this one
        (slope > 0.0f ? b : a) = s;
        float next = s - slope;
        if (next < a || next > b) next = 0.5f * (a + b);
        const float moved = std::abs(next - s);
        s = next;
        if (moved < 1e-5f) break;
    }
    return s;
}

// ---------------------------------------------------------------- shapes

SplineHandles SplineShape::handlesOf(size_t point) const {
    if (point >= points.size()) return {};
    SplineHandles h = handlesAt(*this, point);
    if (!automatic(h) || points.size() < 2) return h;
    const int i = static_cast<int>(point);
    SplineShape smooth;  // (without the handles of the points around: an Auto one does not follow them)
    smooth.points = points;
    smooth.closed = closed && points.size() > 2;
    h.out = pieceOf(smooth, i).da * (1.0f / 3.0f);
    h.in = pieceOf(smooth, i - 1).db * (-1.0f / 3.0f);
    return h;
}

void SplineShape::split(size_t after, float t) {
    if (after >= static_cast<size_t>(pieceCount(*this))) return;
    t = std::clamp(t, 0.0f, 1.0f);
    handles.resize(points.size());
    const size_t next = (after + 1) % points.size();
    const Cubic c = pieceOf(*this, static_cast<int>(after));
    SplinePoint point{c.position(t), points[after].roll + (points[next].roll - points[after].roll) * (t * t * (3 - 2 * t))};
    SplineHandles h;
    if (kind == SplineKind::Bezier && !(automatic(handles[after]) && automatic(handles[next]))) {
        const Vec3 c1 = c.a + c.da * (1.0f / 3.0f), c2 = c.b - c.db * (1.0f / 3.0f);  // de Casteljau
        const Vec3 l1 = lerp(c.a, c1, t), m = lerp(c1, c2, t), r2 = lerp(c2, c.b, t);
        h = {lerp(l1, m, t) - point.position, lerp(m, r2, t) - point.position, static_cast<uint32_t>(SplineHandleMode::Aligned)};
        // both ends get handles that keep the piece: an Auto one would follow the new point
        for (const size_t end : {after, next}) {
            if (!automatic(handles[end])) continue;
            handles[end] = handlesOf(end);
            handles[end].mode = static_cast<uint32_t>(SplineHandleMode::Aligned);
        }
        handles[after].out = l1 - c.a;
        handles[next].in = r2 - c.b;
    }
    points.insert(points.begin() + static_cast<std::ptrdiff_t>(after) + 1, point);
    handles.insert(handles.begin() + static_cast<std::ptrdiff_t>(after) + 1, h);
}

void SplineShape::reverse() {
    handles.resize(points.size());
    std::reverse(points.begin(), points.end());
    std::reverse(handles.begin(), handles.end());
    for (SplinePoint& p : points) p.roll = -p.roll;  // (right is left the other way)
    for (SplineHandles& h : handles) std::swap(h.in, h.out);
}

void SplineShape::scale(Vec3 by) {
    const auto scaled = [by](Vec3 v) { return Vec3{v.x * by.x, v.y * by.y, v.z * by.z}; };
    for (SplinePoint& p : points) p.position = scaled(p.position);
    for (SplineHandles& h : handles) {
        h.in = scaled(h.in);
        h.out = scaled(h.out);
    }
}

std::vector<Vec3> splineLine(const SplineShape& given, float spacing) {
    // roads keep their points as they are, also two in one place: the ground made from them stays the same to the last bit
    const bool uniform = given.kind == SplineKind::UniformCatmullRom;
    SplineShape shape = uniform ? given : cleaned(given);
    if (shape.points.size() < 3) shape.closed = false;
    std::vector<Vec3> out;
    const int pieces = pieceCount(shape);
    if (!pieces) return out;
    spacing = std::max(spacing, 0.01f);
    for (int i = 0; i < pieces; ++i) {
        const Vec3 p0 = pointAt(shape, i - 1), p1 = pointAt(shape, i), p2 = pointAt(shape, i + 1), p3 = pointAt(shape, i + 2);
        const Cubic c = pieceOf(shape, i);
        // (handles can make a piece much longer than the way between its points)
        const float straight = shape.kind == SplineKind::Bezier ? std::max(norm(p2 - p1), (norm(c.da) + norm(c.db) + norm(p2 - p1)) / 3.0f) : std::sqrt(distanceSq(p1, p2));
        const int steps = std::clamp(static_cast<int>(std::ceil(straight / spacing)), 1, 512);
        for (int k = 0; k < steps; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(steps), t2 = t * t, t3 = t2 * t;
            if (uniform) out.push_back((p1 * 2.0f + (p2 - p0) * t + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2 + (p1 * 3.0f - p0 - p2 * 3.0f + p3) * t3) * 0.5f);
            else out.push_back(c.position(t));
        }
    }
    out.push_back(uniform ? pointAt(shape, pieces) : pieceOf(shape, pieces - 1).b);
    return out;
}

// ---------------------------------------------------------------- the component

namespace {

const Spline* splineOf(const World& world, EntityId e) {
    const ComponentId id = world.registry().idOf(kSplineName);
    return id == kInvalidComponent || e == kInvalidEntity ? nullptr : static_cast<const Spline*>(world.get(id, e));
}

Vec3 scaleOf(const World& world, EntityId e) {
    const Transform* t = world.get<Transform>(e);
    return t ? t->scale : Vec3{1.0f, 1.0f, 1.0f};
}

template <class T>
uint64_t hashOf(const std::vector<T>& v) {
    return fnv1a64(std::string_view(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T)));
}

}  // namespace

SplineShape splineShape(const World& world, EntityId spline) {
    SplineShape shape;
    const Spline* s = splineOf(world, spline);
    if (!s) return shape;
    shape.kind = static_cast<SplineKind>(s->kind);
    shape.closed = s->closed != 0;
    shape.carryUp = s->carryUp != 0;
    std::vector<EntityId> seen;  // a chain that comes back to itself ends there
    for (; s && std::find(seen.begin(), seen.end(), spline) == seen.end(); s = splineOf(world, spline)) {
        const uint32_t count = std::min(s->count, kSplinePoints);
        shape.points.insert(shape.points.end(), s->points, s->points + count);
        if (shape.kind == SplineKind::Bezier) shape.handles.insert(shape.handles.end(), s->handles, s->handles + count);
        seen.push_back(spline);
        spline = s->next;
    }
    return shape;
}

SplineShape placedSplineShape(const World& world, EntityId spline) {
    SplineShape shape = splineShape(world, spline);
    if (const Transform* t = world.get<Transform>(spline)) {
        shape.scale(t->scale);
        const Quat rotation = normalize(t->rotation);
        const bool turned = rotation.x != 0.0f || rotation.y != 0.0f || rotation.z != 0.0f;
        for (SplinePoint& p : shape.points) p.position = t->position + (turned ? rotate(rotation, p.position) : p.position);
        for (SplineHandles& h : shape.handles) {
            h.in = rotate(rotation, h.in);
            h.out = rotate(rotation, h.out);
        }
    }
    return shape;
}

std::vector<SplinePoint> splinePoints(const World& world, EntityId spline) { return splineShape(world, spline).points; }

std::shared_ptr<const SplineCurve> splineCurve(const World& world, EntityId spline) {
    SplineShape shape = splineShape(world, spline);
    shape.scale(scaleOf(world, spline));
    return SplineCurve::build(shape);
}

std::shared_ptr<const SplineCurve> SplineCache::curve(const World& world, EntityId spline) {
    if (!splineOf(world, spline)) return nullptr;
    SplineShape shape = splineShape(world, spline);
    shape.scale(scaleOf(world, spline));
    uint64_t key = hashCombine(hashOf(shape.points), hashOf(shape.handles));
    key = hashCombine(hashCombine(hashCombine(key, shape.closed), shape.carryUp), static_cast<uint64_t>(shape.kind));
    std::lock_guard lock(mutex_);
    if (entries_.size() >= tidyAt_) {
        std::erase_if(entries_, [&](const auto& entry) { return !splineOf(world, entry.first); });
        tidyAt_ = std::max<size_t>(64, entries_.size() * 2);
    }
    Entry& entry = entries_[spline];
    if (entry.key != key) {
        entry.curve = SplineCurve::build(shape);
        entry.key = key;
    }
    return entry.curve;
}

SplinePlace PlacedSpline::at(float distance) const {
    SplinePlace p = curve->at(distance);
    p.position = position + rotate(rotation, p.position);
    p.tangent = rotate(rotation, p.tangent);
    p.up = rotate(rotation, p.up);
    return p;
}

float PlacedSpline::closest(Vec3 point) const { return curve->closest(rotate(conjugate(rotation), point - position)); }

PlacedSpline placedSpline(const World& world, EntityId spline) {
    PlacedSpline out;
    if (!splineOf(world, spline)) return out;
    out.curve = world.splines().curve(world, spline);
    if (const Transform* t = world.get<Transform>(spline)) {
        out.position = t->position;
        out.rotation = normalize(t->rotation);
    }
    return out;
}

}  // namespace me
