#include "me/animation/BlendTree.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

nlohmann::json BlendTree::toJson() const {
    nlohmann::json motionsJson = nlohmann::json::array();
    for (const BlendMotion& m : motions) {
        nlohmann::json mj{{"model", AssetDatabase::idToString(m.model)}, {"clip", m.clip}, {"speed", m.speed}};
        if (type == BlendTreeType::Simple1D) mj["threshold"] = m.threshold;
        else mj["position"] = {m.x, m.y};
        motionsJson.push_back(std::move(mj));
    }
    nlohmann::json j{{"version", 1}, {"type", type == BlendTreeType::Simple1D ? "1d" : "2d"}, {"parameterX", parameterX}, {"motions", motionsJson}};
    if (type == BlendTreeType::Freeform2D) j["parameterY"] = parameterY;
    return j;
}

bool BlendTree::fromJson(const nlohmann::json& j, BlendTree& out, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a blend tree";
        return false;
    }
    out = BlendTree{};
    out.type = j.value("type", std::string("1d")) == "2d" ? BlendTreeType::Freeform2D : BlendTreeType::Simple1D;
    out.parameterX = j.value("parameterX", std::string("Speed"));
    out.parameterY = j.value("parameterY", std::string("Direction"));
    const nlohmann::json motions = j.value("motions", nlohmann::json::array());
    if (!motions.is_array()) return true;
    for (const nlohmann::json& mj : motions) {
        if (!mj.is_object()) continue;
        BlendMotion m;
        m.model = AssetDatabase::idFromString(mj.value("model", std::string()));
        m.clip = mj.value("clip", std::string());
        m.threshold = mj.value("threshold", 0.0f);
        const nlohmann::json p = mj.value("position", nlohmann::json::array());
        if (p.is_array() && p.size() == 2 && p[0].is_number() && p[1].is_number()) m.x = p[0].get<float>(), m.y = p[1].get<float>();
        m.speed = mj.value("speed", 1.0f);
        out.motions.push_back(std::move(m));
    }
    return true;
}

bool readBlendTree(const std::filesystem::path& path, BlendTree& out, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(path, j, error)) return false;
    try {
        return BlendTree::fromJson(j, out, error);
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
}

bool writeBlendTree(const std::filesystem::path& path, const BlendTree& tree, std::string* error) {
    return scene::writeJson(path, tree.toJson(), error);
}

void blendWeights(const BlendTree& tree, float x, float y, std::vector<float>& w) {
    const size_t n = tree.motions.size();
    w.assign(n, 0.0f);
    if (n == 0) return;
    if (n == 1) {
        w[0] = 1.0f;
        return;
    }
    if (tree.type == BlendTreeType::Simple1D) {
        // the two thresholds around x, linearly (clamped at both ends)
        std::vector<size_t> order(n);
        std::iota(order.begin(), order.end(), size_t{0});
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return tree.motions[a].threshold < tree.motions[b].threshold; });
        if (x <= tree.motions[order.front()].threshold) {
            w[order.front()] = 1.0f;
            return;
        }
        if (x >= tree.motions[order.back()].threshold) {
            w[order.back()] = 1.0f;
            return;
        }
        for (size_t k = 0; k + 1 < n; ++k) {
            const float a = tree.motions[order[k]].threshold, b = tree.motions[order[k + 1]].threshold;
            if (x >= a && x <= b) {
                const float t = b > a ? (x - a) / (b - a) : 0.0f;
                w[order[k]] = 1.0f - t;
                w[order[k + 1]] = t;
                return;
            }
        }
        return;
    }
    // 2D, gradient band interpolation: each motion's influence falls off towards every other one
    float total = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const float pix = tree.motions[i].x, piy = tree.motions[i].y;
        float h = 1.0f;
        for (size_t j = 0; j < n && h > 0.0f; ++j) {
            if (i == j) continue;
            const float ex = tree.motions[j].x - pix, ey = tree.motions[j].y - piy;
            const float len2 = ex * ex + ey * ey;
            if (len2 < 1e-10f) continue;  // two motions at one point share it
            const float t = 1.0f - ((x - pix) * ex + (y - piy) * ey) / len2;
            h = std::min(h, std::max(t, 0.0f));
        }
        w[i] = h;
        total += h;
    }
    if (total <= 1e-8f) {  // outside every band: the nearest motion
        size_t best = 0;
        float bestD = 1e30f;
        for (size_t i = 0; i < n; ++i) {
            const float dx = x - tree.motions[i].x, dy = y - tree.motions[i].y, d = dx * dx + dy * dy;
            if (d < bestD) bestD = d, best = i;
        }
        std::fill(w.begin(), w.end(), 0.0f);
        w[best] = 1.0f;
        return;
    }
    for (float& v : w) v /= total;
}

}  // namespace me::anim
