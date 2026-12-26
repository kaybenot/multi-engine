#include "me/maps/MapScenes.h"

#include <algorithm>
#include <chrono>

#include <nlohmann/json.hpp>

#include "me/core/JobSystem.h"  // runAsync
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"

namespace me {

size_t PreparedMap::entities() const {
    size_t count = 0;
    for (const scene::PreparedScene& s : scenes) count += s.size();
    return count;
}

std::vector<EntityId> PreparedMap::place(World& world, bool keepIds) const {
    ME_PROFILE_SCOPE("Map: place entities");
    std::vector<EntityId> created;
    created.reserve(entities());
    for (const scene::PreparedScene& s : scenes) {
        const std::vector<EntityId> part = s.place(world, keepIds);
        created.insert(created.end(), part.begin(), part.end());
    }
    return created;
}

MapScenes::Source MapScenes::files(const MapRegistry& maps, std::filesystem::path content) {
    return [&maps, content = std::move(content)](const std::string& name, MapPart part, const SceneSink& scene, std::vector<std::string>& warnings) {
        const MapDefinition* map = maps.find(name);
        if (!map) return;
        for (const nlohmann::json& one : loadMapScenes(*map, content, &warnings, part == MapPart::Server)) scene(one);
    };
}

std::shared_ptr<const PreparedMap> MapScenes::read(const std::string& map, MapPart part) const {
    ME_PROFILE_SCOPE("Map: read scenes");
    auto out = std::make_shared<PreparedMap>();
    source_(
        map, part,
        [&](const nlohmann::json& scene) {
            out->scenes.push_back(part == MapPart::Server ? prepareServerPart(scene, registry_, &out->warnings)
                                                          : prepareClientPart(scene, registry_, &out->warnings));
        },
        out->warnings);
    return out;
}

std::shared_ptr<const PreparedMap> MapScenes::take(const std::string& map, MapPart part, bool wait) {
    auto it = std::find_if(reading_.begin(), reading_.end(), [&](const Reading& r) { return r.part == part && r.map == map; });
    if (it == reading_.end()) {
        if (wait) return read(map, part);  // nobody asked before: here is as good as elsewhere
        reading_.push_back({map, part, runAsync([this, map, part] { return read(map, part); })});
        it = reading_.end() - 1;
    }
    if (!wait && it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
    std::future<std::shared_ptr<const PreparedMap>> result = std::move(it->result);
    reading_.erase(it);
    return result.get();
}

std::shared_ptr<const PreparedMap> MapScenes::request(const std::string& map, MapPart part) { return take(map, part, false); }
std::shared_ptr<const PreparedMap> MapScenes::get(const std::string& map, MapPart part) { return take(map, part, true); }

}  // namespace me
