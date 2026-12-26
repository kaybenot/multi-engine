#include "me/maps/Preload.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/maps/MapFiles.h"
#include "me/maps/Maps.h"

namespace me {

namespace {

struct Preload {
    AssetSet files;                // what the loaders make of them, kept in memory
    std::vector<AssetId> prepare;  // what the preparers have not finished
    size_t total = 0;
    bool client = false;
    std::string map;               // a map's whose files are not all here yet ("": started)
    const void* owner = nullptr;
};

std::mutex g_mutex;
std::map<uint64_t, Preload> g_preloads;
std::vector<AssetPreparer*> g_preparers;
uint64_t g_next = 1;

constexpr std::initializer_list<AssetType> kEveryType = {
    AssetType::Model,        AssetType::Texture,       AssetType::Material,        AssetType::ShaderGraph,  AssetType::Animation,
    AssetType::AudioEvent,   AssetType::Prefab,        AssetType::Action,          AssetType::UiDocument,   AssetType::UiStyleSheet,
    AssetType::Foliage,      AssetType::VolumeProfile, AssetType::Terrain,         AssetType::TerrainMaterial, AssetType::VisualEffect,
    AssetType::Vegetation,   AssetType::VegetationMap, AssetType::SoftBody,        AssetType::ReflectionProbe, AssetType::LightProbes};

void start(Preload& p, const std::vector<AssetId>& assets) {
    const AssetDatabase* database = activeAssets();
    std::vector<AssetId> all = assets;
    if (database)  // prefabs bring what they refer to
        for (const AssetId id : prefabAssetReferences(assets, *database, kEveryType))
            if (std::find(all.begin(), all.end(), id) == all.end()) all.push_back(id);
    p.files = AssetManager::instance().preloadSet(all);
    p.prepare = std::move(all);
    p.total = p.prepare.size();
}

}  // namespace

void addAssetPreparer(AssetPreparer* preparer) {
    const std::lock_guard lock(g_mutex);
    if (preparer && std::find(g_preparers.begin(), g_preparers.end(), preparer) == g_preparers.end()) g_preparers.push_back(preparer);
}

void removeAssetPreparer(AssetPreparer* preparer) {
    const std::lock_guard lock(g_mutex);
    std::erase(g_preparers, preparer);
}

uint64_t beginPreload(std::span<const AssetId> assets, bool client) {
    const std::lock_guard lock(g_mutex);
    Preload& p = g_preloads[g_next];
    p.client = client;
    start(p, {assets.begin(), assets.end()});
    return g_next++;
}

uint64_t beginMapPreload(std::string map) {
    const std::lock_guard lock(g_mutex);
    Preload& p = g_preloads[g_next];
    p.client = true;
    p.map = std::move(map);
    return g_next++;
}

float preloadProgress(uint64_t preload) {
    constexpr float kDownload = 0.5f;  // a map's files, where they have to come first
    constexpr float kReading = 0.6f;   // of the rest
    const std::lock_guard lock(g_mutex);
    const auto it = g_preloads.find(preload);
    if (it == g_preloads.end()) return 1.0f;
    Preload& p = it->second;
    if (!p.map.empty()) {
        const float files = mapFiles() ? mapFiles()->prepare(p.map) : 1.0f;
        if (files < 1.0f) return files * kDownload;
        bool found = true;
        for (AssetPreparer* preparer : g_preparers) found = preparer->findMapAssets(p.map) && found;
        if (!found) return files * kDownload * 0.99f;
        std::vector<AssetId> assets;
        if (std::none_of(g_preparers.begin(), g_preparers.end(), [&](AssetPreparer* a) { return a->mapAssets(p.map, assets); }))
            logWarn("preload: the map {} is not known here", p.map);
        start(p, assets);
        p.map.clear();
    }
    if (!p.files.ready()) return std::min(kReading * static_cast<float>(p.files.done()) / static_cast<float>(p.files.size()), 0.99f);
    // Preparing uses the caller's thread: a few milliseconds a frame.
    const AssetDatabase* database = activeAssets();
    const auto began = std::chrono::steady_clock::now();
    std::vector<AssetId> waiting;
    for (size_t i = 0; i < p.prepare.size(); ++i) {
        if (std::chrono::steady_clock::now() - began > std::chrono::milliseconds(4)) {
            waiting.insert(waiting.end(), p.prepare.begin() + static_cast<std::ptrdiff_t>(i), p.prepare.end());
            break;
        }
        const AssetInfo* info = database ? database->find(p.prepare[i]) : nullptr;
        if (!info) continue;
        bool done = true;
        for (AssetPreparer* preparer : g_preparers) done = preparer->prepare(*info, p.client) && done;
        if (!done) waiting.push_back(p.prepare[i]);
    }
    p.prepare = std::move(waiting);
    if (p.prepare.empty()) return 1.0f;
    return std::min(kReading + (1.0f - kReading) * static_cast<float>(p.total - p.prepare.size()) / static_cast<float>(std::max<size_t>(p.total, 1)), 0.99f);
}

void endPreload(uint64_t preload) {
    const std::lock_guard lock(g_mutex);
    g_preloads.erase(preload);
}

void setPreloadOwner(uint64_t preload, const void* owner) {
    const std::lock_guard lock(g_mutex);
    if (const auto it = g_preloads.find(preload); it != g_preloads.end()) it->second.owner = owner;
}

void endPreloadsOf(const void* owner) {
    const std::lock_guard lock(g_mutex);
    std::erase_if(g_preloads, [&](const auto& entry) { return entry.second.owner == owner; });
}

}  // namespace me
