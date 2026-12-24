#pragma once
// A value that changes along something: time, distance, a particle's life, a parameter. The engine's one curve of keys:
// animation clips, VFX Graph, Terrain Graph and Curve fields of components (FieldKind::Curve, C# MultiEngine.Curve) use it,
// and ui::curveField / ui::CurveEditor (me/editor/CurveField.h) edit it. Curves in space are splines, not this.
//
// JSON (curveToJson): [] for no keys; [[x, y], ...] when every segment is a straight line; else keys as objects
// {"t", "v", "interp", "tangent", "in", "out", "inWeight", "outWeight"} without what is default, in an array or, when the
// curve does not simply hold its ends, in {"before", "after", "keys"}.
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me {

// Of the segment that starts at a key. Values are stored nowhere but mirrored by C# (CurveInterpolation, ...).
enum class CurveInterpolation : uint8_t { Constant, Linear, Cubic };
// How a key's tangents are set: Clamped (default: smooth, no overshoot, flat at extremes and at the ends), Auto (smooth
// through the neighbours), Free (one tangent, set by hand), Broken (in and out set separately).
enum class CurveTangent : uint8_t { Clamped, Auto, Free, Broken };
// What the curve does before its first and after its last key: holds the value, repeats, repeats back and forth, or goes
// straight on in the direction it had there.
enum class CurveWrap : uint8_t { Hold, Loop, PingPong, Extend };
const char* curveInterpolationName(CurveInterpolation i);  // "constant", "linear", "cubic"
const char* curveTangentName(CurveTangent t);              // "clamped", "auto", "free", "broken"
const char* curveWrapName(CurveWrap w);                    // "hold", "loop", "pingPong", "extend"

struct CurveKey {
    float time = 0.0f;   // seconds in clips; whatever the curve is read with elsewhere
    float value = 0.0f;
    float inTangent = 0.0f, outTangent = 0.0f;  // value units per unit of time
    // How far the handles reach into the segment (share of its length, 0..1). 1/3 each: a plain Hermite curve; other
    // values bend it (weighted tangents).
    float inWeight = 1.0f / 3.0f, outWeight = 1.0f / 3.0f;
    CurveInterpolation interpolation = CurveInterpolation::Cubic;  // of the segment that starts at this key
    CurveTangent tangent = CurveTangent::Clamped;
    uint64_t asset = 0;  // curves of assets in clips (a material that changes): the asset from this key on, value unused

    bool operator==(const CurveKey&) const = default;
};

struct Curve {
    std::vector<CurveKey> keys;  // by time
    CurveWrap before = CurveWrap::Hold, after = CurveWrap::Hold;

    bool empty() const { return keys.empty(); }
    // The value at a time (no keys: 0).
    float evaluate(float time) const;
    // The same, faster for times read in order (samples of a sound): `segment` is kept between the calls, 0 at first.
    float evaluate(float time, size_t& segment) const;
    // How fast the value changes there (per unit of time; a held segment: 0).
    float slope(float time) const;
    // Asset / stepped curves: the key in effect at a time (-1: none).
    int keyAt(float time) const;
    // Auto / Clamped keys take their tangents from their neighbours (call after keys change).
    void updateTangents();
    // Adds a key or replaces the one at (almost) the same time; returns its index. Tangents updated.
    int setKey(float time, float value, float snap = 1e-4f);
    // Adds a key on the curve without changing its shape (nothing when there is one already); returns its index. Two handles
    // that reach across each other are the exception: a handle of the shorter piece would have to reach past its end.
    int insertKey(float time);
    void sort();
    bool operator==(const Curve&) const = default;

    // Straight lines through points.
    static Curve lines(const std::vector<std::pair<float, float>>& points);
    // Through points, flat at each of them (every segment eases in and out: smoothstep).
    static Curve eased(const std::vector<std::pair<float, float>>& points);
};

// Every number finite, weights within 0..1, keys sorted, tangents up to date: what the functions below return and take.
void tidyCurve(Curve& curve);

nlohmann::json curveToJson(const Curve& curve);
// Pairs, objects or a mix of them. False: not a curve (`out` unchanged).
bool curveFromJson(const nlohmann::json& j, Curve& out);
nlohmann::json curveKeyToJson(const CurveKey& key);
CurveKey curveKeyFromJson(const nlohmann::json& j);

// Curves in components. A component is plain memory of a fixed size and a curve has any number of keys, so the field holds a
// number that stands for the curve and this table holds the keys: equal curves have equal numbers and a curve never changes
// (as with text that is interned). Numbers are of this process only: scenes, saved games and the network carry the keys.
// Curves stay in the table until the process ends. Any thread.
using CurveId = uint64_t;  // 0: no keys
CurveId internCurve(Curve curve);
// The curve of a number; an empty one for 0 and for numbers that are none. Valid until the process ends.
const Curve& curveOf(CurveId id);

}  // namespace me
