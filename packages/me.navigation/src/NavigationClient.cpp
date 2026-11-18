#include "me/navigation/NavigationClient.h"

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/replication/ClientHost.h"

namespace me {

NavigationClient::NavigationClient(ClientHost& client, const NavigationSettings& settings) : client_(client), settings_(settings) {}
NavigationClient::~NavigationClient() = default;

void NavigationClient::preUpdate(World&, float) {
    if (!loaded_ || client_.map() != map_) load(client_.map());
}

void NavigationClient::load(const std::string& map) {
    map_ = map;
    loaded_ = true;
    meshes_.reset();
    queries_.clear();
    byAgentType_.assign(settings_.agentTypes.size(), nullptr);
    error_.clear();
    if (map.empty()) {
        error_ = "the client is not in a map yet";
        return;
    }
    const MapDefinition* def = client_.maps() ? client_.maps()->find(map) : nullptr;
    const AssetDatabase* assets = activeAssets();
    if (!def || !assets) {
        error_ = "the client does not know the files of map " + map;
        return;
    }
    const std::filesystem::path folder = nav::navMeshFolder(*def, *assets);
    meshes_ = nav::NavMeshLibrary::instance().acquire(folder, &error_);  // shared with the server in the same process
    if (!meshes_) return;
    for (size_t i = 0; i < settings_.agentTypes.size(); ++i) byAgentType_[i] = meshes_->find(settings_.agentTypes[i].name);
}

const nav::LoadedAgentMesh* NavigationClient::agentMesh(uint32_t agentType) const {
    return agentType < byAgentType_.size() ? byAgentType_[agentType] : nullptr;
}

nav::NavQuery* NavigationClient::query(uint32_t agentType) {
    const nav::LoadedAgentMesh* mesh = agentMesh(agentType);
    if (!mesh) return nullptr;
    if (queries_.size() < byAgentType_.size()) queries_.resize(byAgentType_.size());
    auto& q = queries_[agentType];
    if (!q) {
        q = std::make_unique<nav::NavQuery>();
        q->init(mesh->mesh.get(), settings_.runtime.maxSearchNodes);
    }
    return q.get();
}

nav::AreaFilter NavigationClient::filter(uint32_t areaMask) const {
    nav::AreaFilter f;
    f.setAreas(settings_, areaMask);
    return f;
}

std::string NavigationClient::error(uint32_t agentType) const {
    if (agentType >= settings_.agentTypes.size()) return "no agent type " + std::to_string(agentType) + " (Project Settings > Navigation)";
    if (!error_.empty()) return error_;
    if (!agentMesh(agentType)) return "map " + map_ + " has no navigation mesh for agent type " + settings_.agentTypes[agentType].name + " (bake it again)";
    return {};
}

}  // namespace me
