#include "me/navigation/NavigationSettings.h"

#include <algorithm>

#include <nlohmann/json.hpp>

#include "me/core/Hash.h"
#include "me/core/Json.h"

namespace me {
using nlohmann::json;

std::vector<NavArea> NavigationSettings::defaultAreas() {
    return {{"Walkable", 1.0f, 0xFF7FC44Au}, {"NotWalkable", 1.0f, 0xFF3030C0u}, {"Water", 2.0f, 0xFFE0A040u}, {"Jump", 2.0f, 0xFF30C0E0u}};
}

std::string NavigationSettings::areaName(uint32_t area) const {
    if (area < areas.size() && !areas[area].name.empty()) return areas[area].name;
    return "Area " + std::to_string(area);
}

uint32_t NavigationSettings::areaColor(uint32_t area) const {
    if (area < areas.size() && areas[area].color) return areas[area].color;
    // a distinct color per index (golden angle hue)
    const float hue = static_cast<float>(area) * 0.618034f - static_cast<float>(static_cast<int>(static_cast<float>(area) * 0.618034f));
    const float r = std::clamp(std::abs(hue * 6.0f - 3.0f) - 1.0f, 0.0f, 1.0f), g = std::clamp(2.0f - std::abs(hue * 6.0f - 2.0f), 0.0f, 1.0f),
                b = std::clamp(2.0f - std::abs(hue * 6.0f - 4.0f), 0.0f, 1.0f);
    return 0xFF000000u | static_cast<uint32_t>(b * 200 + 40) << 16 | static_cast<uint32_t>(g * 200 + 40) << 8 | static_cast<uint32_t>(r * 200 + 40);
}

int32_t NavigationSettings::findAgentType(const std::string& name) const {
    for (size_t i = 0; i < agentTypes.size(); ++i)
        if (agentTypes[i].name == name) return static_cast<int32_t>(i);
    return -1;
}

uint64_t NavigationSettings::bakeHash(uint32_t agent) const {
    const NavAgentType a = agent < agentTypes.size() ? agentTypes[agent] : NavAgentType{};
    const NavBakeSettings& b = bake;
    const float values[] = {a.radius, a.height, a.maxClimb, a.maxSlope, a.swim ? 1.0f : 0.0f, b.cellSize, b.cellHeight, b.tileSize,
                            b.minRegionArea, b.mergeRegionArea, b.maxEdgeLength, b.maxSimplificationError, b.detailSampleDistance,
                            b.detailSampleMaxError};
    uint64_t h = fnv1a64(std::string_view(reinterpret_cast<const char*>(values), sizeof(values)));
    return hashCombine(h, b.physicsLayers);
}

json NavigationSettings::write() const {
    json agents = json::array();
    for (const NavAgentType& a : agentTypes)
        agents.push_back({{"name", a.name}, {"radius", a.radius}, {"height", a.height}, {"maxClimb", a.maxClimb}, {"maxSlope", a.maxSlope}, {"swim", a.swim}});
    json areaList = json::array();
    for (const NavArea& a : areas) areaList.push_back({{"name", a.name}, {"cost", a.cost}, {"color", a.color}});
    const NavBakeSettings& b = bake;
    const NavRuntimeSettings& r = runtime;
    return {{"agentTypes", std::move(agents)},
            {"areas", std::move(areaList)},
            {"bake",
             {{"cellSize", b.cellSize},
              {"cellHeight", b.cellHeight},
              {"tileSize", b.tileSize},
              {"minRegionArea", b.minRegionArea},
              {"mergeRegionArea", b.mergeRegionArea},
              {"maxEdgeLength", b.maxEdgeLength},
              {"maxSimplificationError", b.maxSimplificationError},
              {"detailSampleDistance", b.detailSampleDistance},
              {"detailSampleMaxError", b.detailSampleMaxError},
              {"physicsLayers", b.physicsLayers},
              {"autoBake", b.autoBake}}},
            {"runtime",
             {{"nodesPerTick", r.nodesPerTick},
              {"querySlots", r.querySlots},
              {"maxSearchNodes", r.maxSearchNodes},
              {"tileRebuildsPerTick", r.tileRebuildsPerTick},
              {"sharedTargetAgents", r.sharedTargetAgents},
              {"flowFieldRadius", r.flowFieldRadius},
              {"longPathDistance", r.longPathDistance},
              {"liveTiles", r.liveTiles},
              {"liveDistance", r.liveDistance},
              {"clientNavMesh", r.clientNavMesh}}}};
}

void NavigationSettings::read(const json& j) {
    if (!j.is_object()) return;
    if (const auto it = j.find("agentTypes"); it != j.end() && it->is_array() && !it->empty()) {
        agentTypes.clear();
        for (const json& a : *it) {
            if (agentTypes.size() >= kMaxAgentTypes) break;
            NavAgentType t;
            jsonRead(a, "name", t.name);
            jsonRead(a, "radius", t.radius);
            jsonRead(a, "height", t.height);
            jsonRead(a, "maxClimb", t.maxClimb);
            jsonRead(a, "maxSlope", t.maxSlope);
            jsonRead(a, "swim", t.swim);
            t.radius = std::max(t.radius, 0.01f);
            t.height = std::max(t.height, 0.02f);
            t.maxClimb = std::clamp(t.maxClimb, 0.0f, t.height);
            t.maxSlope = std::clamp(t.maxSlope, 0.0f, 1.55f);
            agentTypes.push_back(std::move(t));
        }
    }
    if (const auto it = j.find("areas"); it != j.end() && it->is_array()) {
        std::vector<NavArea> list = defaultAreas();
        for (size_t i = 0; i < it->size() && i < kMaxAreas; ++i) {
            const json& a = (*it)[i];
            if (i >= list.size()) list.push_back(NavArea{});
            if (i >= 4) jsonRead(a, "name", list[i].name);  // built-in names stay
            jsonRead(a, "cost", list[i].cost);
            jsonRead(a, "color", list[i].color);
            list[i].cost = std::max(list[i].cost, 0.01f);
        }
        areas = std::move(list);
    }
    if (const auto it = j.find("bake"); it != j.end() && it->is_object()) {
        NavBakeSettings& b = bake;
        jsonRead(*it, "cellSize", b.cellSize);
        jsonRead(*it, "cellHeight", b.cellHeight);
        jsonRead(*it, "tileSize", b.tileSize);
        jsonRead(*it, "minRegionArea", b.minRegionArea);
        jsonRead(*it, "mergeRegionArea", b.mergeRegionArea);
        jsonRead(*it, "maxEdgeLength", b.maxEdgeLength);
        jsonRead(*it, "maxSimplificationError", b.maxSimplificationError);
        jsonRead(*it, "detailSampleDistance", b.detailSampleDistance);
        jsonRead(*it, "detailSampleMaxError", b.detailSampleMaxError);
        jsonRead(*it, "physicsLayers", b.physicsLayers);
        jsonRead(*it, "autoBake", b.autoBake);
        b.cellSize = std::max(b.cellSize, 0.01f);
        b.cellHeight = std::max(b.cellHeight, 0.01f);
        b.tileSize = std::clamp(b.tileSize, b.cellSize * 16.0f, b.cellSize * 8000.0f);  // Recast counts a tile's cells in 16 bits
        b.maxSimplificationError = std::max(b.maxSimplificationError, 0.1f);
    }
    if (const auto it = j.find("runtime"); it != j.end() && it->is_object()) {
        NavRuntimeSettings& r = runtime;
        jsonRead(*it, "nodesPerTick", r.nodesPerTick);
        jsonRead(*it, "querySlots", r.querySlots);
        jsonRead(*it, "maxSearchNodes", r.maxSearchNodes);
        jsonRead(*it, "tileRebuildsPerTick", r.tileRebuildsPerTick);
        jsonRead(*it, "sharedTargetAgents", r.sharedTargetAgents);
        jsonRead(*it, "flowFieldRadius", r.flowFieldRadius);
        jsonRead(*it, "longPathDistance", r.longPathDistance);
        jsonRead(*it, "liveTiles", r.liveTiles);
        jsonRead(*it, "liveDistance", r.liveDistance);
        jsonRead(*it, "clientNavMesh", r.clientNavMesh);
        r.liveDistance = std::max(r.liveDistance, 0.0f);
        r.nodesPerTick = std::max<uint32_t>(r.nodesPerTick, 64);
        r.querySlots = std::max<uint32_t>(r.querySlots, 1);
        r.maxSearchNodes = std::clamp<uint32_t>(r.maxSearchNodes, 128, 65535);  // Detour numbers a search's nodes with 16 bits
        r.tileRebuildsPerTick = std::max<uint32_t>(r.tileRebuildsPerTick, 1);
    }
}

}  // namespace me
