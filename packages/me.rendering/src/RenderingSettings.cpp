#include "me/rendering/RenderingSettings.h"

#include <algorithm>

#include "me/core/Json.h"

namespace me {
using nlohmann::json;

const char* renderPathName(RenderPath path) {
    switch (path) {
        case RenderPath::ClusteredForward: return "clusteredForward";
    }
    return "clusteredForward";
}

const char* shadowFilterName(ShadowFilter filter) {
    switch (filter) {
        case ShadowFilter::HardwarePCF: return "hardwarePCF";
        case ShadowFilter::PCSS: return "pcss";
    }
    return "hardwarePCF";
}

namespace {

uint32_t powerOfTwoIn(uint32_t v, uint32_t lo, uint32_t hi) {
    v = std::clamp(v, lo, hi);
    uint32_t p = lo;
    while (p * 2 <= v) p *= 2;
    return p;
}

}  // namespace

json ShadowSettings::write() const {
    const ShadowSettings& s = *this;
    return {{"enabled", s.enabled},
            {"filter", shadowFilterName(s.filter)},
            {"pcfKernel", s.pcfKernel},
            {"precision", s.precision == ShadowPrecision::Depth16 ? 16 : 32},
            {"cascadeCount", s.cascadeCount},
            {"cascadeResolution", s.cascadeResolution},
            {"distance", s.distance},
            {"cascadeSplit", s.cascadeSplit},
            {"fadeRange", s.fadeRange},
            {"depthBias", s.depthBias},
            {"normalBias", s.normalBias},
            {"sunAngle", s.sunAngle},
            {"atlasSize", s.atlasSize},
            {"maxLocalShadows", s.maxLocalShadows},
            {"cacheLocalShadows", s.cacheLocalShadows}};
}
void ShadowSettings::read(const json& j) {
    ShadowSettings& s = *this;
    if (!j.is_object()) return;
    jsonRead(j, "enabled", s.enabled);
    std::string filterName = shadowFilterName(s.filter);
    jsonRead(j, "filter", filterName);
    s.filter = filterName == "pcss" ? ShadowFilter::PCSS : ShadowFilter::HardwarePCF;  // unknown names: the default
    jsonRead(j, "pcfKernel", s.pcfKernel);
    int bits = s.precision == ShadowPrecision::Depth16 ? 16 : 32;
    jsonRead(j, "precision", bits);
    s.precision = bits == 16 ? ShadowPrecision::Depth16 : ShadowPrecision::Depth32;
    jsonRead(j, "cascadeCount", s.cascadeCount);
    jsonRead(j, "cascadeResolution", s.cascadeResolution);
    jsonRead(j, "distance", s.distance);
    jsonRead(j, "cascadeSplit", s.cascadeSplit);
    jsonRead(j, "fadeRange", s.fadeRange);
    jsonRead(j, "depthBias", s.depthBias);
    jsonRead(j, "normalBias", s.normalBias);
    jsonRead(j, "sunAngle", s.sunAngle);
    jsonRead(j, "atlasSize", s.atlasSize);
    jsonRead(j, "maxLocalShadows", s.maxLocalShadows);
    jsonRead(j, "cacheLocalShadows", s.cacheLocalShadows);
    s.pcfKernel = s.pcfKernel <= 1 ? 1 : s.pcfKernel <= 3 ? 3 : s.pcfKernel <= 5 ? 5 : 7;
    s.cascadeCount = std::clamp<uint32_t>(s.cascadeCount, 1, 4);
    s.cascadeResolution = powerOfTwoIn(s.cascadeResolution, 256, 8192);
    s.distance = std::clamp(s.distance, 1.0f, 100000.0f);
    s.cascadeSplit = std::clamp(s.cascadeSplit, 0.0f, 1.0f);
    s.fadeRange = std::clamp(s.fadeRange, 0.0f, 1.0f);
    s.depthBias = std::clamp(s.depthBias, 0.0f, 20.0f);
    s.normalBias = std::clamp(s.normalBias, 0.0f, 20.0f);
    s.sunAngle = std::clamp(s.sunAngle, 0.01f, 20.0f);
    s.atlasSize = powerOfTwoIn(s.atlasSize, 512, 16384);
    s.maxLocalShadows = std::min<uint32_t>(s.maxLocalShadows, 256);
}

namespace {
json featuresJson(const std::vector<RendererFeatureEntry>& features) {
    json list = json::array();
    for (const RendererFeatureEntry& e : features)
        list.push_back({{"type", e.type}, {"name", e.name}, {"enabled", e.enabled}, {"injection", e.injection}, {"settings", e.settings}});
    return list;
}
}  // namespace

json RenderingSettings::write() const {
    const RenderingSettings& s = *this;
    return {{"fieldOfView", s.fieldOfView},
            {"clearColor", json::array({s.clearColor[0], s.clearColor[1], s.clearColor[2]})},
            {"renderPath", renderPathName(s.renderPath)},
            {"maxLights", s.maxLights},
            {"shadows", s.shadows.write()},
            {"features", featuresJson(s.features)}};
}
void RenderingSettings::read(const json& j) {
    RenderingSettings& s = *this;
    jsonRead(j, "fieldOfView", s.fieldOfView);
    jsonRead(j, "maxLights", s.maxLights);
    if (j.is_object() && j.contains("shadows")) s.shadows.read(j["shadows"]);
    s.features.clear();
    if (j.is_object() && j.contains("features") && j["features"].is_array())
        for (const json& f : j["features"]) {
            if (!f.is_object()) continue;
            RendererFeatureEntry e;
            jsonRead(f, "type", e.type);
            jsonRead(f, "name", e.name);
            jsonRead(f, "enabled", e.enabled);
            jsonRead(f, "injection", e.injection);
            if (f.contains("settings") && f["settings"].is_object()) e.settings = f["settings"];
            if (!e.type.empty()) s.features.push_back(std::move(e));
        }
    s.maxLights = std::clamp<uint32_t>(s.maxLights, 1, 65536);
    s.renderPath = RenderPath::ClusteredForward;  // the only path so far (unknown names fall back to it)
    s.fieldOfView = std::clamp(s.fieldOfView, 1.0f, 179.0f);
    if (j.is_object() && j.contains("clearColor")) {
        Vec3 c = jsonVec3(j["clearColor"], {s.clearColor[0], s.clearColor[1], s.clearColor[2]});
        s.clearColor[0] = std::clamp(c.x, 0.0f, 1.0f);
        s.clearColor[1] = std::clamp(c.y, 0.0f, 1.0f);
        s.clearColor[2] = std::clamp(c.z, 0.0f, 1.0f);
    }
}

}  // namespace me
