#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace me {

using EntityId = uint32_t;      // 0 = invalid. Server ids are never reused within a session.
using ComponentId = uint16_t;   // assigned by ComponentRegistry::finalize()
using ClientId = uint32_t;      // 0 = nobody (or "the server")
using RpcId = uint32_t;         // FNV-1a hash of the message's full name
using Tick = uint32_t;

inline constexpr EntityId kInvalidEntity = 0;
inline constexpr ClientId kNoClient = 0;
inline constexpr ComponentId kInvalidComponent = 0xFFFF;

// Client-side local (non-replicated) entities live in the upper half of the id space,
// so they can never collide with ids that come from the server.
inline constexpr EntityId kFirstLocalEntity = 0x80000000u;

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

// A rotation as a unit quaternion (x, y, z, w); the default is no rotation. Helpers: me/core/Math.h.
struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float lengthSq(Vec3 v) { return v.x * v.x + v.y * v.y + v.z * v.z; }
inline float distanceSq(Vec3 a, Vec3 b) { return lengthSq(a - b); }
inline Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

// A place in a world of any size. x, y, z are what a Vec3 holds; `rest` is what rounding them to 32 bits left out (a
// float has steps of 1 mm at 16 km and 6 cm at 1000 km), so a slow step far from the origin is not lost and the
// difference of two places is exact. It reads and assigns like a Vec3: code that does not care keeps using it as
// one and is off by half a step at most. A rest longer than that is out of date (x, y or z was written on its own) and
// counts as zero. C#: MultiEngine.WorldPosition, the same layout.
struct WorldPosition {
    float x = 0, y = 0, z = 0;
    Vec3 rest;

    WorldPosition() = default;
    WorldPosition(float px, float py, float pz) : x(px), y(py), z(pz) {}
    WorldPosition(Vec3 v) : x(v.x), y(v.y), z(v.z) {}
    static WorldPosition at(double px, double py, double pz) {
        WorldPosition p{static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)};
        p.rest = {static_cast<float>(px - p.x), static_cast<float>(py - p.y), static_cast<float>(pz - p.z)};
        return p;
    }

    operator Vec3() const { return {x, y, z}; }
    double exactX() const { return exact(x, rest.x); }
    double exactY() const { return exact(y, rest.y); }
    double exactZ() const { return exact(z, rest.z); }
    static double exact(float v, float r) { return std::fabs(r) <= std::fabs(v) * 0x1p-24f ? static_cast<double>(v) + r : v; }

    WorldPosition& operator+=(Vec3 d) { return *this = at(exactX() + d.x, exactY() + d.y, exactZ() + d.z); }
    WorldPosition& operator-=(Vec3 d) { return *this = at(exactX() - d.x, exactY() - d.y, exactZ() - d.z); }
};
static_assert(sizeof(WorldPosition) == 24);

// The way from b to a, exact however far from the origin both are.
inline Vec3 operator-(const WorldPosition& a, const WorldPosition& b) {
    return {static_cast<float>(a.exactX() - b.exactX()), static_cast<float>(a.exactY() - b.exactY()), static_cast<float>(a.exactZ() - b.exactZ())};
}
inline WorldPosition operator+(WorldPosition a, Vec3 d) { return a += d; }
inline WorldPosition operator+(Vec3 d, WorldPosition a) { return a += d; }
inline WorldPosition operator+(const WorldPosition& a, const WorldPosition& b) {
    return WorldPosition::at(a.exactX() + b.exactX(), a.exactY() + b.exactY(), a.exactZ() + b.exactZ());
}
inline WorldPosition operator-(WorldPosition a, Vec3 d) { return a -= d; }
inline Vec3 operator-(Vec3 a, const WorldPosition& b) { return WorldPosition(a) - b; }
inline WorldPosition operator*(const WorldPosition& a, float s) { return WorldPosition::at(a.exactX() * s, a.exactY() * s, a.exactZ() * s); }
// (a template, so that distanceSq(position, {1, 2, 3}) has one meaning: braces are a Vec3)
template <class A = Vec3, class B = Vec3>
    requires(std::is_same_v<A, WorldPosition> || std::is_same_v<B, WorldPosition>)
float distanceSq(const A& a, const B& b) {
    return lengthSq(WorldPosition(a) - WorldPosition(b));
}
// The six floats of a WorldPosition that C# passes by pointer.
inline WorldPosition worldPosition(const float* p6) {
    WorldPosition p{p6[0], p6[1], p6[2]};
    p.rest = {p6[3], p6[4], p6[5]};
    return p;
}
inline WorldPosition lerp(const WorldPosition& a, const WorldPosition& b, float t) { return a + (b - a) * t; }

inline float lerpAngle(float a, float b, float t) {
    constexpr float kPi = 3.14159265358979f;
    float d = std::fmod(b - a + kPi, 2.0f * kPi);
    if (d < 0) d += 2.0f * kPi;
    return a + (d - kPi) * t;
}

}  // namespace me
