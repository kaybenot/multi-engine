#include "me/navigation/NavigationSystem.h"

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/replication/MapInstance.h"

namespace me {

NavigationSystem::NavigationSystem(MapInstance& instance, const NavigationSettings& settings)
    : world_(instance.world()), instance_(&instance), cells_(&instance.simulation()), settings_(settings) {
    const MapDefinition* map = instance.host().mapDefinition(instance.map());
    const AssetDatabase* assets = activeAssets();
    if (!map || !assets) {
        loadError_ = map ? "no asset database in this process" : "map " + instance.map() + " is not known to the server";
    } else {
        const std::filesystem::path folder = nav::navMeshFolder(*map, *assets);
        if (folder.empty()) loadError_ = "map " + map->name + " has no file to keep a navigation mesh next to";
        else meshes_ = nav::NavMeshLibrary::instance().acquire(folder, &loadError_);
    }
    if (meshes_) {
        logInfo("{}: navigation mesh {} ({} agent types, {:.1f} MB, shared by the instances of the map)", instance.name(),
                meshes_->folder.filename().string(), meshes_->agents.size(), static_cast<double>(meshes_->bytes()) / (1024.0 * 1024.0));
    }
    bindMeshes();
}

NavigationSystem::NavigationSystem(World& world, const NavigationSettings& settings, std::shared_ptr<const nav::NavMeshSet> meshes,
                                   const SimulationCells* cells)
    : world_(world), cells_(cells), settings_(settings), meshes_(std::move(meshes)) {
    if (!meshes_) loadError_ = "no navigation mesh";
    bindMeshes();
}

NavigationSystem::~NavigationSystem() = default;

void NavigationSystem::bindMeshes() {
    byAgentType_.assign(settings_.agentTypes.size(), nullptr);
    if (!meshes_) return;
    for (size_t i = 0; i < settings_.agentTypes.size(); ++i) {
        const nav::LoadedAgentMesh* mesh = meshes_->find(settings_.agentTypes[i].name);
        byAgentType_[i] = mesh;
        if (!mesh && loadError_.empty())
            loadError_ = "agent type " + settings_.agentTypes[i].name + " has no navigation mesh in this map (bake it again)";
    }
}

const nav::LoadedAgentMesh* NavigationSystem::agentMesh(uint32_t agentType) const {
    return agentType < byAgentType_.size() ? byAgentType_[agentType] : nullptr;
}

void NavigationSystem::update(World& /*world*/, float /*dt*/) {}

}  // namespace me

namespace me {

nav::NavQuery* NavigationSystem::gameplayQuery(uint32_t agentType) {
    const nav::LoadedAgentMesh* mesh = agentMesh(agentType);
    if (!mesh) return nullptr;
    if (gameplayQueries_.size() < byAgentType_.size()) gameplayQueries_.resize(byAgentType_.size());
    auto& q = gameplayQueries_[agentType];
    if (!q) {
        q = std::make_unique<nav::NavQuery>();
        q->init(mesh->mesh.get(), settings_.runtime.maxSearchNodes);
    }
    return q.get();
}

nav::AreaFilter NavigationSystem::filter(uint32_t areaMask) const {
    nav::AreaFilter f;
    f.setAreas(settings_, areaMask);
    f.setDisabled(&disabledPolys_);
    return f;
}

}  // namespace me
