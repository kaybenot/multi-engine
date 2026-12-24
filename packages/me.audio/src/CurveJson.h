#pragma once
// Reading the curves of events and sound graphs ("points").
#include <algorithm>
#include <cmath>
#include <string_view>

#include <nlohmann/json.hpp>

#include "me/core/Curve.h"

namespace me::audio {

// What curveToJson writes. Points alone ([[x, y], ...], in any order) go straight or, as files from before curves had keys
// say beside them and assistants may, in the `shape` "smooth" (eases in and out of every point) or "step" / "steps" (holds
// each value until the next point).
inline Curve curveOfPoints(const nlohmann::json& points, std::string_view shape = {}) {
    Curve curve;
    if (!curveFromJson(points, curve)) return curve;
    const bool smooth = shape == "smooth", steps = shape == "step" || shape == "steps";
    const bool plain = points.is_array() && std::all_of(points.begin(), points.end(), [](const nlohmann::json& p) { return p.is_array(); });
    if (!plain || (!smooth && !steps)) return curve;
    for (CurveKey& k : curve.keys) {
        k.interpolation = steps ? CurveInterpolation::Constant : CurveInterpolation::Cubic;
        if (!smooth) continue;
        k.tangent = CurveTangent::Free;
        k.inTangent = k.outTangent = 0.0f;
    }
    return curve;
}

}  // namespace me::audio
