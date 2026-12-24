// Optimal reciprocal collision avoidance on the ground plane (the algorithm of van den Berg, Guy, Lin and
// Manocha, "Reciprocal n-body collision avoidance", 2011), written for this engine: fixed-size buffers (no
// allocation per agent), responsibility shares from avoidance priorities, neighbors from a spatial hash.
#include "NavAvoidance.h"

#include <algorithm>
#include <cmath>

namespace me::nav {

// ---------------------------------------------------------------- spatial hash

uint32_t SpatialHash::slot(uint64_t k) const {
    uint64_t h = k * 0x9E3779B97F4A7C15ull;
    uint32_t s = static_cast<uint32_t>(h >> 32) & mask_;
    while (keys_[s] != k && keys_[s] != ~0ull) s = (s + 1) & mask_;
    return s;
}

void SpatialHash::build(const std::vector<Neighbor>& items, float cellSize) {
    cellSize_ = std::max(cellSize, 0.5f);
    uint32_t buckets = 16;
    while (buckets < items.size() * 2) buckets <<= 1;
    mask_ = buckets - 1;
    keys_.assign(buckets, ~0ull);
    count_.assign(buckets, 0);
    start_.assign(buckets, 0);
    items_.resize(items.size());
    const float inv = 1.0f / cellSize_;
    std::vector<uint32_t>& slots = scratch_;
    slots.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const uint64_t k = key(static_cast<int32_t>(std::floor(items[i].x * inv)), static_cast<int32_t>(std::floor(items[i].z * inv)));
        const uint32_t s = slot(k);
        keys_[s] = k;
        ++count_[s];
        slots[i] = s;
    }
    uint32_t sum = 0;
    for (uint32_t b = 0; b < buckets; ++b) {
        start_[b] = sum;
        sum += count_[b];
        count_[b] = 0;
    }
    for (size_t i = 0; i < items.size(); ++i) {  // in item order: the same layout every run
        const uint32_t s = slots[i];
        items_[start_[s] + count_[s]++] = static_cast<uint32_t>(i);
    }
}

int SpatialHash::query(const std::vector<Neighbor>& items, double x, double z, float y, float height, float range, uint32_t self, uint32_t* out,
                       int maxCount) const {
    if (keys_.empty() || maxCount <= 0) return 0;
    const float inv = 1.0f / cellSize_;
    const int32_t x0 = static_cast<int32_t>(std::floor((x - range) * inv)), x1 = static_cast<int32_t>(std::floor((x + range) * inv));
    const int32_t z0 = static_cast<int32_t>(std::floor((z - range) * inv)), z1 = static_cast<int32_t>(std::floor((z + range) * inv));
    float dist[32];
    int n = 0;
    maxCount = std::min(maxCount, 32);
    const float range2 = range * range;
    for (int32_t cz = z0; cz <= z1; ++cz)
        for (int32_t cx = x0; cx <= x1; ++cx) {
            const uint32_t s = slot(key(cx, cz));
            if (keys_[s] == ~0ull) continue;
            for (uint32_t k = 0; k < count_[s]; ++k) {
                const uint32_t i = items_[start_[s] + k];
                const Neighbor& b = items[i];
                if (b.id == self || std::abs(b.y - y) > height) continue;
                const float dx = static_cast<float>(b.x - x), dz = static_cast<float>(b.z - z), d = dx * dx + dz * dz;
                if (d > range2) continue;
                // keep the nearest maxCount, sorted (ties: lower id), insertion into a small array
                if (n == maxCount && (d > dist[n - 1] || (d == dist[n - 1] && b.id > items[out[n - 1]].id))) continue;
                int at = n < maxCount ? n++ : n - 1;
                while (at > 0 && (dist[at - 1] > d || (dist[at - 1] == d && items[out[at - 1]].id > b.id))) {
                    dist[at] = dist[at - 1];
                    out[at] = out[at - 1];
                    --at;
                }
                dist[at] = d;
                out[at] = i;
            }
        }
    return n;
}

// ---------------------------------------------------------------- ORCA

namespace {

struct V2 {
    float x = 0, y = 0;
};
V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
V2 operator*(V2 a, float s) { return {a.x * s, a.y * s}; }
float dotV(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
float det(V2 a, V2 b) { return a.x * b.y - a.y * b.x; }
float lenSq(V2 a) { return dotV(a, a); }

struct Line {
    V2 point, direction;  // the allowed half plane is to the left of the directed line
};

constexpr float kEpsilon = 1e-5f;
constexpr int kMaxLines = 32;

// The best velocity on line `index` that satisfies lines [0, index) within the speed circle.
bool program1(const Line* lines, int index, float radius, V2 optimal, bool directionOnly, V2& result) {
    const Line& l = lines[index];
    const float d = dotV(l.point, l.direction);
    const float disc = d * d + radius * radius - lenSq(l.point);
    if (disc < 0.0f) return false;  // the speed circle misses the line
    const float s = std::sqrt(disc);
    float tLeft = -d - s, tRight = -d + s;
    for (int i = 0; i < index; ++i) {
        const float denominator = det(l.direction, lines[i].direction);
        const float numerator = det(lines[i].direction, l.point - lines[i].point);
        if (std::abs(denominator) <= kEpsilon) {  // parallel
            if (numerator < 0.0f) return false;
            continue;
        }
        const float t = numerator / denominator;
        if (denominator >= 0.0f) tRight = std::min(tRight, t);
        else tLeft = std::max(tLeft, t);
        if (tLeft > tRight) return false;
    }
    if (directionOnly) {
        result = dotV(optimal, l.direction) > 0.0f ? l.point + l.direction * tRight : l.point + l.direction * tLeft;
    } else {
        const float t = std::clamp(dotV(l.direction, optimal - l.point), tLeft, tRight);
        result = l.point + l.direction * t;
    }
    return true;
}

// Lines one by one; returns the first that cannot be satisfied (count when all are).
int program2(const Line* lines, int count, float radius, V2 optimal, bool directionOnly, V2& result) {
    if (directionOnly) result = optimal * radius;
    else if (lenSq(optimal) > radius * radius) result = optimal * (radius / std::sqrt(lenSq(optimal)));
    else result = optimal;
    for (int i = 0; i < count; ++i) {
        if (det(lines[i].direction, lines[i].point - result) > 0.0f) {
            const V2 previous = result;
            if (!program1(lines, i, radius, optimal, directionOnly, result)) {
                result = previous;
                return i;
            }
        }
    }
    return count;
}

// Nothing satisfies every line (a crowd): the velocity that violates them the least.
void program3(const Line* lines, int count, int begin, float radius, V2& result) {
    float distance = 0.0f;
    Line projected[kMaxLines];
    for (int i = begin; i < count; ++i) {
        if (det(lines[i].direction, lines[i].point - result) <= distance) continue;
        int n = 0;
        for (int j = 0; j < i; ++j) {
            Line line;
            const float determinant = det(lines[i].direction, lines[j].direction);
            if (std::abs(determinant) <= kEpsilon) {
                if (dotV(lines[i].direction, lines[j].direction) > 0.0f) continue;  // same direction
                line.point = (lines[i].point + lines[j].point) * 0.5f;
            } else {
                line.point = lines[i].point + lines[i].direction * (det(lines[j].direction, lines[i].point - lines[j].point) / determinant);
            }
            const V2 dir = lines[j].direction - lines[i].direction;
            const float l = std::sqrt(lenSq(dir));
            if (l <= kEpsilon) continue;
            line.direction = dir * (1.0f / l);
            projected[n++] = line;
        }
        const V2 previous = result;
        if (program2(projected, n, radius, V2{-lines[i].direction.y, lines[i].direction.x}, true, result) < n) result = previous;
        distance = det(lines[i].direction, lines[i].point - result);
    }
}

}  // namespace

Vec3 orcaVelocity(double x, double z, Vec3 v, float r, float selfWeight, Vec3 preferred, float maxSpeed, const std::vector<Neighbor>& items,
                  const uint32_t* neighbors, int count, const OrcaParams& params) {
    Line lines[kMaxLines];
    int n = 0;
    const float invTau = 1.0f / std::max(params.timeHorizon, 0.01f);
    const V2 velocity{v.x, v.z};
    for (int k = 0; k < count && n < kMaxLines; ++k) {
        const Neighbor& b = items[neighbors[k]];
        const V2 relPos{static_cast<float>(b.x - x), static_cast<float>(b.z - z)};
        const V2 relVel = velocity - V2{b.vx, b.vz};
        const float distSq = lenSq(relPos);
        const float combined = r + b.radius, combinedSq = combined * combined;
        Line line;
        V2 u;
        if (distSq > combinedSq) {
            const V2 w = relVel - relPos * invTau;  // from the center of the cut-off circle
            const float wLenSq = lenSq(w), dot1 = dotV(w, relPos);
            if (dot1 < 0.0f && dot1 * dot1 > combinedSq * wLenSq) {
                // onto the cut-off circle
                const float wLen = std::sqrt(wLenSq);
                const V2 unit = w * (1.0f / std::max(wLen, kEpsilon));
                line.direction = {unit.y, -unit.x};
                u = unit * (combined * invTau - wLen);
            } else {
                // onto a leg of the cone
                const float leg = std::sqrt(std::max(distSq - combinedSq, 0.0f));
                if (det(relPos, w) > 0.0f)
                    line.direction = V2{relPos.x * leg - relPos.y * combined, relPos.x * combined + relPos.y * leg} * (1.0f / distSq);
                else
                    line.direction = V2{relPos.x * leg + relPos.y * combined, -relPos.x * combined + relPos.y * leg} * (-1.0f / distSq);
                u = line.direction * dotV(relVel, line.direction) - relVel;
            }
        } else {
            // already overlapping: separate within one step
            const float invStep = 1.0f / std::max(params.timeStep, 0.001f);
            const V2 w = relVel - relPos * invStep;
            const float wLen = std::sqrt(lenSq(w));
            const V2 unit = wLen > kEpsilon ? w * (1.0f / wLen) : V2{1.0f, 0.0f};
            line.direction = {unit.y, -unit.x};
            u = unit * (combined * invStep - wLen);
        }
        // the share: an obstacle (weight 0) never moves, so the agent does all of it
        const float share = b.weight <= 0.0f ? 1.0f : selfWeight / std::max(selfWeight + b.weight, kEpsilon);
        line.point = velocity + u * share;
        lines[n++] = line;
    }
    V2 result;
    const V2 optimal{preferred.x, preferred.z};
    const int failed = program2(lines, n, maxSpeed, optimal, false, result);
    if (failed < n) program3(lines, n, failed, maxSpeed, result);
    return {result.x, 0.0f, result.y};
}

Vec3 separationVelocity(double x, double z, float r, Vec3 preferred, float maxSpeed, const std::vector<Neighbor>& items, const uint32_t* neighbors,
                        int count) {
    V2 push;
    for (int k = 0; k < count; ++k) {
        const Neighbor& b = items[neighbors[k]];
        const V2 away{static_cast<float>(x - b.x), static_cast<float>(z - b.z)};
        const float d = std::sqrt(lenSq(away)), wanted = (r + b.radius) * 1.2f;
        if (d >= wanted || d <= kEpsilon) continue;
        push = push + away * ((wanted - d) / (wanted * d));
    }
    V2 v{preferred.x + push.x * maxSpeed, preferred.z + push.y * maxSpeed};
    const float l = std::sqrt(lenSq(v));
    if (l > maxSpeed && l > 0.0f) v = v * (maxSpeed / l);
    return {v.x, 0.0f, v.y};
}

}  // namespace me::nav
