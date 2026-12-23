#pragma once
// The curve of a Spline component (PhysicsComponents.h), measured in meters along it: what Path joints move along, what
// the scene view draws and what C# asks (Splines.Place). Nothing here needs Jolt.
//
// A centripetal Catmull-Rom curve goes through every point: unlike the uniform one it has no loops or cusps between points
// that are unevenly far apart, where a body would stop dead. It is stored as samples at even distances with their
// directions, between which it is a cubic curve again: smooth, and any place is found without a search.
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/physics/PhysicsComponents.h"

namespace me {

class World;

// One place on a curve, in the space of its points.
struct SplinePlace {
    Vec3 position;
    Vec3 tangent{0.0f, 0.0f, -1.0f};  // the direction the curve goes, unit length
    Vec3 up{0.0f, 1.0f, 0.0f};        // square to it: up, with the points' roll
    // Looking along the curve (-Z) with `up` as Y: what a body that rides on it is turned to.
    Quat rotation() const;
};

class SplineCurve {
public:
    // Null when fewer than two points are apart from each other. `closed` needs three.
    static std::shared_ptr<const SplineCurve> build(std::span<const SplinePoint> points, bool closed, bool carryUp, Vec3 scale = {1.0f, 1.0f, 1.0f});

    float length() const { return length_; }
    bool closed() const { return closed_; }
    // `distance` in meters from the first point; before the start and after the end: the ends (closed: goes round).
    SplinePlace at(float distance) const;
    // The place nearest to a point, in meters from the start.
    float closest(Vec3 point) const;
    // The nearest place that is reached from `from` without going away from the point first: a body on a curve that
    // crosses itself stays on its own track. From lo to hi; closed curves may go beyond their ends (-5 .. 5 is around the start).
    float closestFrom(Vec3 point, float from, float lo, float hi) const;

private:
    struct Sample {
        Vec3 position, tangent, up;
    };
    float distanceSqAt(Vec3 point, float distance) const { return distanceSq(at(distance).position, point); }

    std::vector<Sample> samples_;  // every step_ meters, both ends included (closed: the last is the first)
    float step_ = 1.0f, length_ = 0.0f;
    bool closed_ = false;
};

// The points of a Spline with those of the ones that continue it (Spline::next).
std::vector<SplinePoint> splinePoints(const World& world, EntityId spline);
// Its curve, scaled like the entity. Null: no Spline, or no two points apart.
std::shared_ptr<const SplineCurve> splineCurve(const World& world, EntityId spline);

// The curves of a world's splines, each built again only when its points or scale changed. Any thread.
class SplineCache {
public:
    std::shared_ptr<const SplineCurve> curve(const World& world, EntityId spline);
    void dropMissing(const World& world);  // splines that are gone

private:
    struct Entry {
        uint64_t key = 0;
        std::shared_ptr<const SplineCurve> curve;
    };
    std::mutex mutex_;
    std::unordered_map<EntityId, Entry> entries_;
};

}  // namespace me
