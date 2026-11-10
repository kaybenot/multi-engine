#include "me/runtime/ProjectSettings.h"

#include <algorithm>

#include "me/assets/Scene.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"

namespace me {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json vec3(Vec3 v) { return json::array({v.x, v.y, v.z}); }

Vec3 vec3(const json& j, Vec3 fallback) {
    if (!j.is_array() || j.size() != 3) return fallback;
    for (const auto& v : j)
        if (!v.is_number()) return fallback;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

template <class T>
void read(const json& j, const char* key, T& value) {
    if (!j.is_object()) return;
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return;
    try {
        value = it->get<T>();
    } catch (const json::exception&) {
        // wrong type in a hand-edited file: keep the default
    }
}

json playerJson(const PlayerSettings& s) {
    return {{"productName", s.productName}, {"company", s.company},       {"version", s.version},
            {"windowWidth", s.windowWidth}, {"windowHeight", s.windowHeight}, {"fullscreen", s.fullscreen},
            {"vsync", s.vsync}, {"prefsInGameFolder", s.prefsInGameFolder}};
}
void playerFrom(const json& j, PlayerSettings& s) {
    read(j, "productName", s.productName);
    read(j, "company", s.company);
    read(j, "version", s.version);
    read(j, "windowWidth", s.windowWidth);
    read(j, "windowHeight", s.windowHeight);
    read(j, "fullscreen", s.fullscreen);
    read(j, "vsync", s.vsync);
    read(j, "prefsInGameFolder", s.prefsInGameFolder);
    s.windowWidth = std::clamp(s.windowWidth, 320, 16384);
    s.windowHeight = std::clamp(s.windowHeight, 240, 16384);
}

json networkJson(const NetworkSettings& s) {
    return {{"port", s.port},
            {"tickRate", s.tickRate},
            {"interestRadius", s.interestRadius},
            {"maxClients", s.maxClients},
            {"snapshotBudgetBytes", s.snapshotBudgetBytes},
            {"interpolationDelay", s.interpolationDelay}};
}
void networkFrom(const json& j, NetworkSettings& s) {
    read(j, "port", s.port);
    read(j, "tickRate", s.tickRate);
    read(j, "interestRadius", s.interestRadius);
    read(j, "maxClients", s.maxClients);
    read(j, "snapshotBudgetBytes", s.snapshotBudgetBytes);
    read(j, "interpolationDelay", s.interpolationDelay);
    if (s.port == 0) s.port = 7777;
    s.tickRate = std::clamp<uint32_t>(s.tickRate, 1, 240);
    s.interestRadius = std::max(1.0f, s.interestRadius);
    s.maxClients = std::max<uint32_t>(1, s.maxClients);
    s.snapshotBudgetBytes = std::clamp<uint32_t>(s.snapshotBudgetBytes, 200, 60000);
    s.interpolationDelay = std::clamp(s.interpolationDelay, 0.0f, 1.0f);
}

json predictionJson(const PredictionSettings& s) {
    return {{"enabled", s.enabled},
            {"correctionThreshold", s.correctionThreshold},
            {"correctionSmoothing", s.correctionSmoothing},
            {"snapDistance", s.snapDistance}};
}
void predictionFrom(const json& j, PredictionSettings& s) {
    read(j, "enabled", s.enabled);
    read(j, "correctionThreshold", s.correctionThreshold);
    read(j, "correctionSmoothing", s.correctionSmoothing);
    read(j, "snapDistance", s.snapDistance);
    s.correctionThreshold = std::max(0.0f, s.correctionThreshold);
    s.correctionSmoothing = std::max(0.0f, s.correctionSmoothing);
    s.snapDistance = std::max(0.0f, s.snapDistance);
}

json physicsJson(const PhysicsSettings& s) {
    return {{"gravity", vec3(s.gravity)},
            {"simulationRate", s.simulationRate},
            {"maxBodies", s.maxBodies},
            {"characterPushStrength", s.characterPushStrength}};
}
void physicsFrom(const json& j, PhysicsSettings& s) {
    if (j.is_object() && j.contains("gravity")) s.gravity = vec3(j["gravity"], s.gravity);
    read(j, "simulationRate", s.simulationRate);
    read(j, "maxBodies", s.maxBodies);
    read(j, "characterPushStrength", s.characterPushStrength);
    s.simulationRate = std::clamp(s.simulationRate, 10.0f, 1000.0f);
    s.maxBodies = std::clamp<uint32_t>(s.maxBodies, 256, 1u << 22);
    s.characterPushStrength = std::max(0.0f, s.characterPushStrength);
}

}  // namespace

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

json shadowsJson(const ShadowSettings& s) {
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
void shadowsFrom(const json& j, ShadowSettings& s) {
    if (!j.is_object()) return;
    read(j, "enabled", s.enabled);
    std::string filter = shadowFilterName(s.filter);
    read(j, "filter", filter);
    s.filter = filter == "pcss" ? ShadowFilter::PCSS : ShadowFilter::HardwarePCF;  // unknown names: the default
    read(j, "pcfKernel", s.pcfKernel);
    int precision = s.precision == ShadowPrecision::Depth16 ? 16 : 32;
    read(j, "precision", precision);
    s.precision = precision == 16 ? ShadowPrecision::Depth16 : ShadowPrecision::Depth32;
    read(j, "cascadeCount", s.cascadeCount);
    read(j, "cascadeResolution", s.cascadeResolution);
    read(j, "distance", s.distance);
    read(j, "cascadeSplit", s.cascadeSplit);
    read(j, "fadeRange", s.fadeRange);
    read(j, "depthBias", s.depthBias);
    read(j, "normalBias", s.normalBias);
    read(j, "sunAngle", s.sunAngle);
    read(j, "atlasSize", s.atlasSize);
    read(j, "maxLocalShadows", s.maxLocalShadows);
    read(j, "cacheLocalShadows", s.cacheLocalShadows);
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

json renderingJson(const RenderingSettings& s) {
    return {{"fieldOfView", s.fieldOfView},
            {"clearColor", json::array({s.clearColor[0], s.clearColor[1], s.clearColor[2]})},
            {"renderPath", renderPathName(s.renderPath)},
            {"maxLights", s.maxLights},
            {"shadows", shadowsJson(s.shadows)}};
}
void renderingFrom(const json& j, RenderingSettings& s) {
    read(j, "fieldOfView", s.fieldOfView);
    read(j, "maxLights", s.maxLights);
    if (j.is_object() && j.contains("shadows")) shadowsFrom(j["shadows"], s.shadows);
    s.maxLights = std::clamp<uint32_t>(s.maxLights, 1, 65536);
    s.renderPath = RenderPath::ClusteredForward;  // the only path so far (unknown names fall back to it)
    s.fieldOfView = std::clamp(s.fieldOfView, 1.0f, 179.0f);
    if (j.is_object() && j.contains("clearColor")) {
        Vec3 c = vec3(j["clearColor"], {s.clearColor[0], s.clearColor[1], s.clearColor[2]});
        s.clearColor[0] = std::clamp(c.x, 0.0f, 1.0f);
        s.clearColor[1] = std::clamp(c.y, 0.0f, 1.0f);
        s.clearColor[2] = std::clamp(c.z, 0.0f, 1.0f);
    }
}

json packagesJson(const PackageSettings& s) {
    json modules = json::object();
    for (const auto& [id, on] : s.modules) modules[id] = on;
    json packages = json::array();
    for (const auto& p : s.packages) packages.push_back({{"id", p.id}, {"source", p.source}});
    return {{"modules", modules}, {"packages", packages}, {"registry", s.registry}};
}
void packagesFrom(const json& j, PackageSettings& s) {
    if (!j.is_object()) return;
    if (auto it = j.find("modules"); it != j.end() && it->is_object()) {
        s.modules.clear();
        for (const auto& [id, on] : it->items())
            if (on.is_boolean()) s.modules[id] = on.get<bool>();
    }
    if (auto it = j.find("packages"); it != j.end() && it->is_array()) {
        s.packages.clear();
        for (const auto& p : *it) {
            if (!p.is_object() || !p.contains("id")) continue;
            PackageRef ref;
            read(p, "id", ref.id);
            read(p, "source", ref.source);
            if (!ref.id.empty()) s.packages.push_back(ref);
        }
    }
    read(j, "registry", s.registry);
}

struct Section {
    const char* name;
    json (*save)(const ProjectSettings&);
    void (*load)(const json&, ProjectSettings&);
};

const Section kSections[] = {
    {"Player", [](const ProjectSettings& s) { return playerJson(s.player); }, [](const json& j, ProjectSettings& s) { playerFrom(j, s.player); }},
    {"Network", [](const ProjectSettings& s) { return networkJson(s.network); }, [](const json& j, ProjectSettings& s) { networkFrom(j, s.network); }},
    {"Prediction", [](const ProjectSettings& s) { return predictionJson(s.prediction); },
     [](const json& j, ProjectSettings& s) { predictionFrom(j, s.prediction); }},
    {"Physics", [](const ProjectSettings& s) { return physicsJson(s.physics); }, [](const json& j, ProjectSettings& s) { physicsFrom(j, s.physics); }},
    {"Rendering", [](const ProjectSettings& s) { return renderingJson(s.rendering); },
     [](const json& j, ProjectSettings& s) { renderingFrom(j, s.rendering); }},
    {"Packages", [](const ProjectSettings& s) { return packagesJson(s.packages); }, [](const json& j, ProjectSettings& s) { packagesFrom(j, s.packages); }},
};

const Section* knownSection(std::string_view name) {
    for (const Section& s : kSections)
        if (name == s.name) return &s;
    return nullptr;
}

}  // namespace

bool ProjectSettings::load(const fs::path& folder, std::string* error) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return true;  // nothing saved yet: defaults
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        json j;
        std::string err;
        if (!scene::readJson(entry.path(), j, &err)) {
            if (error) *error = err;  // keep going: one broken file should not lose the others
            continue;
        }
        const std::string name = entry.path().stem().string();
        if (const Section* s = knownSection(name)) s->load(j, *this);
        else sections[name] = j;
    }
    return true;
}

bool ProjectSettings::save(const fs::path& folder, std::string* error) const {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        if (error) *error = "cannot create " + folder.string() + ": " + ec.message();
        return false;
    }
    bool ok = true;
    for (const Section& s : kSections) ok &= scene::writeJson(folder / (std::string(s.name) + ".json"), s.save(*this), error);
    for (const auto& [name, j] : sections)
        if (!j.is_null()) ok &= scene::writeJson(folder / (name + ".json"), j, error);
    return ok;
}

json ProjectSettings::toJson() const {
    json all = json::object();
    for (const Section& s : kSections) all[s.name] = s.save(*this);
    for (const auto& [name, j] : sections)
        if (!j.is_null()) all[name] = j;
    return all;
}

void ProjectSettings::fromJson(const json& all) {
    if (!all.is_object()) return;
    for (const auto& [name, j] : all.items()) {
        if (const Section* s = knownSection(name)) s->load(j, *this);
        else sections[name] = j;
    }
}

const json* ProjectSettings::findSection(const std::string& name) const {
    auto it = sections.find(name);
    return it == sections.end() ? nullptr : &it->second;
}

ServerSettings ProjectSettings::serverSettings() const {
    ServerSettings s;
    s.tickRate = network.tickRate;
    s.interestRadius = network.interestRadius;
    s.maxClients = network.maxClients;
    s.snapshotBudgetBytes = network.snapshotBudgetBytes;
    return s;
}

ClientSettings ProjectSettings::clientSettings() const {
    ClientSettings c;
    c.interpolationDelay = network.interpolationDelay;
    c.predictCharacter = prediction.enabled;
    c.correctionThreshold = prediction.correctionThreshold;
    c.correctionSmoothing = prediction.correctionSmoothing;
    c.snapDistance = prediction.snapDistance;
    return c;
}

}  // namespace me
