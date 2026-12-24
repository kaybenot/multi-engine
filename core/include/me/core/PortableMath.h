#pragma once
// sin, cos, tan, atan, exp, log and pow with the same result on every platform, bit for bit. Those of the C library differ in
// the last digits between Windows, Linux, macOS and browsers, so whatever the server and its clients each work out for themselves
// (terrain generated while playing) uses these. They take only operations that IEEE 754 defines exactly (+ - * / and
// powers of two), in doubles, and are right to about 1e-14 of the value: more than enough for floats. The engine is built
// without fused multiply-add (CMakeLists.txt) for the same reason. std::sqrt, floor and round are exact everywhere.
#include <cmath>
#include <cstdint>
#include <limits>

namespace me::portable {

inline constexpr double kPi = 3.14159265358979323846;

namespace detail {
// x = quarter turns * pi/2 + rest, |rest| <= pi/4. For angles up to about a million radians.
inline double quarterTurns(double x, int64_t& quarter) {
    const double k = std::floor(x * (2.0 / kPi) + 0.5);
    quarter = static_cast<int64_t>(k);
    return (x - k * 1.57079632673412561417) - k * 6.07710050650619224932e-11;  // (pi/2 in two parts: the first has 33 bits)
}
inline double sinNear(double x) {  // |x| <= pi/4
    const double q = x * x;
    double s = 1.0;
    for (int n = 17; n >= 3; n -= 2) s = 1.0 - s * q / static_cast<double>(n * (n - 1));
    return x * s;
}
inline double cosNear(double x) {
    const double q = x * x;
    double s = 1.0;
    for (int n = 18; n >= 2; n -= 2) s = 1.0 - s * q / static_cast<double>(n * (n - 1));
    return s;
}
}  // namespace detail

inline double sin(double x) {
    if (!std::isfinite(x)) return std::numeric_limits<double>::quiet_NaN();
    int64_t quarter = 0;
    const double r = detail::quarterTurns(x, quarter);
    const double v = quarter & 1 ? detail::cosNear(r) : detail::sinNear(r);
    return quarter & 2 ? -v : v;
}

inline double cos(double x) {
    if (!std::isfinite(x)) return std::numeric_limits<double>::quiet_NaN();
    int64_t quarter = 0;
    const double r = detail::quarterTurns(x, quarter);
    const double v = quarter & 1 ? detail::sinNear(r) : detail::cosNear(r);
    return (quarter + 1) & 2 ? -v : v;
}

inline double tan(double x) { return portable::sin(x) / portable::cos(x); }

inline double atan(double x) {
    if (x < 0.0) return -portable::atan(-x);
    if (x > 1.0) return 0.5 * kPi - portable::atan(1.0 / x);
    constexpr double kRoot3 = 1.73205080756887729353;
    if (x > 0.26794919243112270647) return kPi / 6.0 + portable::atan((x * kRoot3 - 1.0) / (kRoot3 + x));  // (tan 15 degrees)
    const double q = x * x;
    double s = 0.0;
    for (int n = 27; n >= 1; n -= 2) s = 1.0 / static_cast<double>(n) - s * q;
    return x * s;
}

inline double exp(double x) {
    if (x != x) return x;
    if (x > 709.7) return std::numeric_limits<double>::infinity();
    if (x < -745.0) return 0.0;
    const double k = std::floor(x * 1.44269504088896340736 + 0.5);
    const double r = (x - k * 6.93147180369123816490e-01) - k * 1.90821492927058770002e-10;  // (ln 2 in two parts)
    double s = 1.0;
    for (int n = 14; n >= 1; --n) s = 1.0 + s * r / static_cast<double>(n);
    return std::ldexp(s, static_cast<int>(k));
}

inline double log(double x) {
    if (!(x > 0.0)) return x == 0.0 ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::quiet_NaN();
    if (!std::isfinite(x)) return x;
    int e = 0;
    double m = std::frexp(x, &e);
    if (m < 0.70710678118654752440) {
        m *= 2.0;
        --e;
    }
    const double t = (m - 1.0) / (m + 1.0), q = t * t;
    double s = 0.0;
    for (int n = 21; n >= 1; n -= 2) s = 1.0 / static_cast<double>(n) + s * q;
    return static_cast<double>(e) * 6.93147180369123816490e-01 + (2.0 * t * s + static_cast<double>(e) * 1.90821492927058770002e-10);
}

// x to the power of y, x >= 0 (like std::pow there; negative x: not a number).
inline double pow(double x, double y) {
    if (y == 0.0 || x == 1.0) return 1.0;
    if (x == 0.0) return y > 0.0 ? 0.0 : std::numeric_limits<double>::infinity();
    return portable::exp(y * portable::log(x));
}

inline float sin(float x) { return static_cast<float>(portable::sin(static_cast<double>(x))); }
inline float cos(float x) { return static_cast<float>(portable::cos(static_cast<double>(x))); }
inline float tan(float x) { return static_cast<float>(portable::tan(static_cast<double>(x))); }
inline float atan(float x) { return static_cast<float>(portable::atan(static_cast<double>(x))); }
inline float exp(float x) { return static_cast<float>(portable::exp(static_cast<double>(x))); }
inline float log(float x) { return static_cast<float>(portable::log(static_cast<double>(x))); }
inline float pow(float x, float y) { return static_cast<float>(portable::pow(static_cast<double>(x), static_cast<double>(y))); }

}  // namespace me::portable
