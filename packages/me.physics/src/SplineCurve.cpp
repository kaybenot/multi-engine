#include "me/physics/SplineCurve.h"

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

}  // namespace

Quat SplinePlace::rotation() const {
    const Vec3 right = cross(tangent, up);
    const float m[3][3] = {{right.x, up.x, -tangent.x}, {right.y, up.y, -tangent.y}, {right.z, up.z, -tangent.z}};
    return normalize(quatFromMatrix(m));
}

std::shared_ptr<const SplineCurve> SplineCurve::build(std::span<const SplinePoint> points, bool closed, bool carryUp, Vec3 scale) {
    std::vector<SplinePoint> p;
    for (SplinePoint q : points) {
        q.position = {q.position.x * scale.x, q.position.y * scale.y, q.position.z * scale.z};
        if (!std::isfinite(q.position.x) || !std::isfinite(q.position.y) || !std::isfinite(q.position.z)) continue;
        if (!std::isfinite(q.roll)) q.roll = 0.0f;
        if (p.empty() || distanceSq(p.back().position, q.position) > 1e-6f) p.push_back(q);  // (a point twice in one place has no direction)
    }
    if (closed && p.size() > 1 && distanceSq(p.front().position, p.back().position) <= 1e-6f) p.pop_back();
    if (p.size() < 2) return nullptr;
    closed = closed && p.size() > 2;
    const int n = static_cast<int>(p.size()), pieces = closed ? n : n - 1;

    auto position = [&](int i) {
        if (closed) return p[static_cast<size_t>((i % n + n) % n)].position;
        if (i < 0) return p[0].position * 2.0f - p[1].position;  // the ends go straight on
        if (i >= n) return p[static_cast<size_t>(n - 1)].position * 2.0f - p[static_cast<size_t>(n - 2)].position;
        return p[static_cast<size_t>(i)].position;
    };
    std::vector<Cubic> cubic(static_cast<size_t>(pieces));
    float shortest = FLT_MAX;
    for (int i = 0; i < pieces; ++i) {
        const Vec3 p0 = position(i - 1), p1 = position(i), p2 = position(i + 1), p3 = position(i + 2);
        const float d0 = std::sqrt(norm(p1 - p0)), d1 = std::sqrt(norm(p2 - p1)), d2 = std::sqrt(norm(p3 - p2));  // centripetal
        const Vec3 m1 = ((p1 - p0) * (1 / d0) - (p2 - p0) * (1 / (d0 + d1)) + (p2 - p1) * (1 / d1)) * d1;
        const Vec3 m2 = ((p2 - p1) * (1 / d1) - (p3 - p1) * (1 / (d1 + d2)) + (p3 - p2) * (1 / d2)) * d1;
        cubic[static_cast<size_t>(i)] = {p1, m1, p2, m2};
        shortest = std::min(shortest, norm(p2 - p1));
    }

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
    const float wanted = std::clamp(shortest / 8.0f, curve->length_ / 262144.0f, 1.0f);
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
        curve->samples_[i].tangent = normalize(c.derivative(t));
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

std::vector<SplinePoint> splinePoints(const World& world, EntityId spline) {
    std::vector<SplinePoint> points;
    std::vector<EntityId> seen;  // a chain that comes back to itself ends there
    const ComponentId id = world.registry().idOf(kSplineName);
    while (spline != kInvalidEntity && id != kInvalidComponent && std::find(seen.begin(), seen.end(), spline) == seen.end()) {
        const auto* s = static_cast<const Spline*>(world.get(id, spline));
        if (!s) break;
        points.insert(points.end(), s->points, s->points + std::min(s->count, kSplinePoints));
        seen.push_back(spline);
        spline = s->next;
    }
    return points;
}

namespace {
uint64_t hashOf(const void* data, size_t size) { return fnv1a64(std::string_view(static_cast<const char*>(data), size)); }
Vec3 scaleOf(const World& world, EntityId e) {
    const Transform* t = world.get<Transform>(e);
    return t ? t->scale : Vec3{1.0f, 1.0f, 1.0f};
}
}  // namespace

std::shared_ptr<const SplineCurve> splineCurve(const World& world, EntityId spline) {
    const ComponentId id = world.registry().idOf(kSplineName);
    const auto* s = id == kInvalidComponent ? nullptr : static_cast<const Spline*>(world.get(id, spline));
    return s ? SplineCurve::build(splinePoints(world, spline), s->closed != 0, s->carryUp != 0, scaleOf(world, spline)) : nullptr;
}

std::shared_ptr<const SplineCurve> SplineCache::curve(const World& world, EntityId spline) {
    const ComponentId id = world.registry().idOf(kSplineName);
    const auto* s = id == kInvalidComponent ? nullptr : static_cast<const Spline*>(world.get(id, spline));
    if (!s) return nullptr;
    const std::vector<SplinePoint> points = splinePoints(world, spline);
    const Vec3 scale = scaleOf(world, spline);
    uint64_t key = hashCombine(hashOf(points.data(), points.size() * sizeof(SplinePoint)), hashOf(&scale, sizeof(scale)));
    key = hashCombine(hashCombine(key, s->closed != 0), s->carryUp != 0);
    std::lock_guard lock(mutex_);
    Entry& entry = entries_[spline];
    if (entry.key != key) {
        entry.curve = SplineCurve::build(points, s->closed != 0, s->carryUp != 0, scale);
        entry.key = key;
    }
    return entry.curve;
}

void SplineCache::dropMissing(const World& world) {
    std::lock_guard lock(mutex_);
    if (entries_.empty()) return;
    const ComponentId id = world.registry().idOf(kSplineName);
    std::erase_if(entries_, [&](const auto& entry) { return !world.get(id, entry.first); });
}

}  // namespace me
