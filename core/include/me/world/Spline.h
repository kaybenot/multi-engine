#pragma once
// Curves in space: the Spline component (points, how the curve goes through them, handles) and SplineCurve, the same
// curve measured in meters along it. Rails that Path joints ride on (me.physics), roads and rivers (me.terrain), whatever
// a game sends along a line (Splines in C#). Curves of a value (a fade, a speed over time) are me/core/Curve.h.
//
// Every kind is made of cubic pieces, one between two points, so that whoever uses a curve does not care which kind it is.
// SplineCurve stores samples at even distances with their directions, between which it is a cubic again: smooth, and any
// place is found without a search. Design: docs/design/curves.md.
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me {

class World;

// How the curve goes from point to point.
enum class SplineKind : uint32_t {
    // Through every point, without loops or dents between points that are unevenly far apart (centripetal Catmull-Rom).
    CatmullRom = 0,
    // Through every point, with handles that say which way and how far it swings (cubic Bezier). Points whose handles are
    // Auto look like CatmullRom.
    Bezier = 1,
    // Near the points, only through the first and the last one: the smoothest (uniform cubic B-spline; no sudden change of the
    // bend anywhere, for cameras and fast tracks).
    BSpline = 2,
    // Straight from point to point.
    Linear = 3,
    // Through every point, the same share of the way between each two (uniform Catmull-Rom): what roads and rivers of terrains
    // are. Points that are unevenly far apart make it swing out.
    UniformCatmullRom = 4,
};
inline constexpr uint32_t kSplineKinds = 5;

enum class SplineHandleMode : uint32_t {
    Auto = 0,     // `in` and `out` are not used: a smooth curve by itself
    Aligned = 1,  // the editor keeps them in one line: no corner, each side with a length of its own
    Free = 2,     // each its own way: a corner. Handles of no length on both ends of a piece make it straight
};

struct SplinePoint {
    Vec3 position;
    float roll = 0.0f;  // rad: how the curve banks here, to the right when looking along it
};
// Of a point of a Bezier curve, relative to the point, in the entity's space.
struct SplineHandles {
    Vec3 in;            // where the curve comes from
    Vec3 out;           // where it goes to
    uint32_t mode = 0;  // SplineHandleMode
};

inline constexpr uint32_t kSplinePoints = 32;  // points in one component; `next` adds more, without a limit

// A curve through points. They are in the entity's space (its Transform, scale included), so moving the entity moves the
// whole curve.
struct Spline {
    uint32_t count = 2;                 // points used
    uint32_t closed = 0;                // 1 = the last point is joined to the first
    // Which way is up along the curve. 0: as close to the entity's Y as the curve allows (rails, roads, cables). 1: carried along
    // the curve without twisting, so it goes over the top of a loop upside down (roller coasters).
    uint32_t carryUp = 0;
    EntityId next = kInvalidEntity;     // another Spline whose points continue this one (in this entity's space; its other fields are not used)
    SplinePoint points[kSplinePoints] = {{{0.0f, 0.0f, 0.0f}, 0.0f}, {{0.0f, 0.0f, -10.0f}, 0.0f}};
    uint32_t kind = 0;                  // SplineKind
    SplineHandles handles[kSplinePoints];  // Bezier: of each point
};
inline constexpr const char* kSplineName = "MultiEngine.Spline";

// All of a curve in one place: the points of a Spline and of those that continue it.
struct SplineShape {
    std::vector<SplinePoint> points;
    std::vector<SplineHandles> handles;  // Bezier; missing ones are Auto
    SplineKind kind = SplineKind::CatmullRom;
    bool closed = false;
    bool carryUp = false;

    // The handles of a point as the curve uses them: those of an Auto point worked out from the points around it.
    SplineHandles handlesOf(size_t point) const;
    // A new point on the piece after point `after`, `t` (0..1) of the way through it. A Bezier piece with handles of its own
    // keeps its shape; elsewhere the curve goes through the new point its own way.
    void split(size_t after, float t);
    // The other way round.
    void reverse();
    // In a space of its own scale: points and handles multiplied.
    void scale(Vec3 by);
};

// The points along a curve at even steps of each piece, at most `spacing` meters apart where the piece is straight, all of
// the shape's points of curves that go through them included: a line to draw or to lay something under.
std::vector<Vec3> splineLine(const SplineShape& shape, float spacing);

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
    // Null when fewer than two points are apart from each other. `closed` needs three. Corners are rounded within a few
    // centimeters, so that a direction along the curve is known everywhere.
    static std::shared_ptr<const SplineCurve> build(const SplineShape& shape);
    static std::shared_ptr<const SplineCurve> build(std::span<const SplinePoint> points, bool closed, bool carryUp);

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

// The curve of an entity as its components say, in the entity's space (not scaled). No points: it has no Spline.
SplineShape splineShape(const World& world, EntityId spline);
// The same where the entity is: in world space.
SplineShape placedSplineShape(const World& world, EntityId spline);
// Its points only.
std::vector<SplinePoint> splinePoints(const World& world, EntityId spline);
// Its curve, scaled like the entity. Null: no Spline, or no two points apart. World::splines() keeps them.
std::shared_ptr<const SplineCurve> splineCurve(const World& world, EntityId spline);

// The curves of a world's splines, each built again only when its points or scale changed. Any thread.
class SplineCache {
public:
    std::shared_ptr<const SplineCurve> curve(const World& world, EntityId spline);

private:
    struct Entry {
        uint64_t key = 0;
        std::shared_ptr<const SplineCurve> curve;
    };
    std::mutex mutex_;
    std::unordered_map<EntityId, Entry> entries_;
    size_t tidyAt_ = 64;  // entries, before those whose splines are gone are dropped
};

// One place on a curve in world space, exact at any distance from the origin.
struct PlacedSplinePlace {
    WorldPosition position;
    Vec3 tangent{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    Quat rotation() const { return SplinePlace{{}, tangent, up}.rotation(); }
};

// The curve of an entity where the entity is: places in world space.
struct PlacedSpline {
    std::shared_ptr<const SplineCurve> curve;
    WorldPosition position;
    Quat rotation;
    explicit operator bool() const { return curve != nullptr; }
    PlacedSplinePlace at(float distance) const;
    float closest(const WorldPosition& point) const;
};
PlacedSpline placedSpline(const World& world, EntityId spline);

}  // namespace me
