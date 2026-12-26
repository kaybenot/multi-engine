#pragma once
// The scenes of maps, read in the background (docs/design/loading-screens.md, "The engine's own stops"): a map's entities
// are taken from its files on a thread of their own, and the thread that runs the world only places them. A loading screen
// moves meanwhile, and a server goes on ticking for the players of its other maps.
//
//   if (const auto map = scenes.request("Arena", MapPart::Client)) map->place(world, false);   // null: still being read
//
// For one thread: the one whose worlds it fills.
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/Scene.h"
#include "me/maps/Maps.h"
#include "me/world/World.h"

namespace me {

enum class MapPart : uint8_t {
    Client,  // ClientOnly and Static entities, of a streaming map only the global part
    Server,  // everything a server runs, every cell of a streaming map
};

struct PreparedMap {
    std::vector<scene::PreparedScene> scenes;
    std::vector<std::string> warnings;

    size_t entities() const;
    // The entities of every scene (scene::PreparedScene::place).
    std::vector<EntityId> place(World& world, bool keepIds) const;
};

class MapScenes {
public:
    using SceneSink = std::function<void(const nlohmann::json& scene)>;
    // Gives the scenes of `map` to `scene`, in order. Runs on another thread: what it reads must not change while maps are
    // read, and must outlive this object.
    using Source = std::function<void(const std::string& map, MapPart part, const SceneSink& scene, std::vector<std::string>& warnings)>;
    // registry: finalized; outlives this.
    MapScenes(const ComponentRegistry& registry, Source source) : registry_(registry), source_(std::move(source)) {}
    MapScenes(const MapScenes&) = delete;  // (jobs read registry_ and source_; their futures are waited for)
    MapScenes& operator=(const MapScenes&) = delete;
    // The scenes of a build's (or project's) maps, from its Content folder.
    static Source files(const MapRegistry& maps, std::filesystem::path content);

    // The map's part, or null while it is read; the first call starts that. Without threads (a browser) it is read here.
    // Who gets it keeps it as long as they need it: it is not kept here.
    std::shared_ptr<const PreparedMap> request(const std::string& map, MapPart part);
    // The same, waiting for it.
    std::shared_ptr<const PreparedMap> get(const std::string& map, MapPart part);

private:
    struct Reading {
        std::string map;
        MapPart part;
        std::future<std::shared_ptr<const PreparedMap>> result;
    };
    std::shared_ptr<const PreparedMap> read(const std::string& map, MapPart part) const;
    std::shared_ptr<const PreparedMap> take(const std::string& map, MapPart part, bool wait);

    const ComponentRegistry& registry_;
    Source source_;
    std::vector<Reading> reading_;  // last: its futures end before what they read
};

}  // namespace me
