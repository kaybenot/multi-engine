#pragma once
// Small helpers for reading settings and package files written by hand: a missing key or a
// value of the wrong type keeps the default instead of throwing.
#include <nlohmann/json.hpp>

#include "me/core/Types.h"

namespace me {

template <class T>
void jsonRead(const nlohmann::json& j, const char* key, T& value) {
    if (!j.is_object()) return;
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return;
    try {
        value = it->get<T>();
    } catch (const nlohmann::json::exception&) {
        // wrong type in a hand-edited file: keep the default
    }
}

inline nlohmann::json jsonVec3(Vec3 v) { return nlohmann::json::array({v.x, v.y, v.z}); }

inline Vec3 jsonVec3(const nlohmann::json& j, Vec3 fallback) {
    if (!j.is_array() || j.size() != 3) return fallback;
    for (const auto& v : j)
        if (!v.is_number()) return fallback;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

}  // namespace me
