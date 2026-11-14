#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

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

inline float lerpAngle(float a, float b, float t) {
    constexpr float kPi = 3.14159265358979f;
    float d = std::fmod(b - a + kPi, 2.0f * kPi);
    if (d < 0) d += 2.0f * kPi;
    return a + (d - kPi) * t;
}

}  // namespace me
