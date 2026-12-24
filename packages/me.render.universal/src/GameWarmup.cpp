// The shader warm-up of a game's view (me/render/GameWarmup.h, docs/design/pipeline-cache.md).
#include "me/render/GameWarmup.h"

#include <algorithm>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <unordered_set>

#include <imgui.h>

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/replication/ClientHost.h"
#include "me/rhi/PipelineCacheFile.h"
#include "me/world/World.h"
#include "me/core/VirtualFiles.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace me::render {

namespace fs = std::filesystem;

namespace {

GameWarmup* g_game = nullptr;  // the process's (the C# API's)

// The bridge me.rendering's C# exports call (ShaderWarmupBridge): this process's GameWarmup.
void bridgeStatus(ShaderWarmupStatus* out) {
    if (!g_game || !g_game->warmup()) return;
    ShaderWarmup& w = *g_game->warmup();
    out->running = w.running() ? 1 : 0;
    out->progress = w.progress();
    out->firstLaunch = g_game->firstLaunch() ? 1 : 0;
    rhi::Device* device = g_game->renderer() ? g_game->renderer()->devicePtr() : nullptr;
    if (!device) return;
    const rhi::PipelineStats st = device->pipelineStats();
    out->pending = st.pending;
    out->created = st.created;
    out->duringGameplay = st.duringGameplay;
    out->cacheHits = st.cacheHits;
    out->cacheMisses = st.cacheMisses;
    out->createdLastFrame = st.createdLastFrame;
    out->createdLastFrameMs = static_cast<float>(st.createdLastFrameMs);
    const rhi::PipelineCacheInfo cache = device->pipelineCacheInfo();
    out->cacheBytes = cache.savedBytes ? cache.savedBytes : cache.loadedBytes;
}
uint64_t bridgeBegin(uint32_t scope, const char* map) {
    // C#'s WarmupScope flags are ShaderWarmup's (1 engine, 2 map, 4 recorded, 8 Always Warm, 16 loaded)
    return g_game ? g_game->begin(scope & 31u, map ? map : "", "C#") : 0;
}
float bridgeProgress(uint64_t id) { return g_game && g_game->warmup() ? g_game->warmup()->progress(id) : 1.0f; }
void bridgeCancel(uint64_t id) {
    if (g_game && g_game->warmup()) g_game->warmup()->cancel(id);
}
int32_t bridgePrewarm(uint64_t asset) { return g_game && g_game->prewarmAsset(asset) ? 1 : 0; }
void bridgeClearCache() {
    if (g_game && g_game->renderer() && g_game->renderer()->devicePtr()) g_game->renderer()->devicePtr()->clearPipelineCache();
}
void bridgeSetPolicy(int32_t policy) {
    if (g_game && g_game->renderer())
        g_game->renderer()->setMissingPipelinePolicy(policy == 1 ? MissingPipelinePolicy::SkipUntilReady : MissingPipelinePolicy::Wait);
}
int32_t bridgePolicy() {
    return g_game && g_game->renderer() && g_game->renderer()->missingPipelinePolicy() == MissingPipelinePolicy::SkipUntilReady ? 1 : 0;
}
const ShaderWarmupBridge kBridge{bridgeStatus, bridgeBegin, bridgeProgress, bridgeCancel, bridgePrewarm, bridgeClearCache, bridgeSetPolicy, bridgePolicy};

}  // namespace

// ============================================================================== files

std::vector<SceneRenderer::PipelineRecipe> readPipelineKeys(const fs::path& file) {
    std::vector<SceneRenderer::PipelineRecipe> out;
    vfs::IStream in(file);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();  // written in text mode on Windows
        SceneRenderer::PipelineRecipe r;
        if (SceneRenderer::parseRecipe(line, r) && std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    }
    return out;
}

bool appendPipelineKeys(const fs::path& file, const std::vector<SceneRenderer::PipelineRecipe>& add, std::string* error) {
    std::vector<SceneRenderer::PipelineRecipe> have = readPipelineKeys(file);
    std::string text;
    for (const SceneRenderer::PipelineRecipe& r : add)
        if (std::find(have.begin(), have.end(), r) == have.end()) {
            have.push_back(r);
            text += SceneRenderer::recipeText(r) + "\n";
        }
    if (text.empty()) return true;
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    const bool fresh = !fs::exists(file, ec);
    std::ofstream out(file, std::ios::app);
    if (!out) {
        if (error) *error = "cannot write " + rhi::pipeline_cache::pathText(file);
        return false;
    }
    if (fresh)
        out << "# Pipelines made while the game was played in the editor (Project Settings > Rendering > Shader Warmup > Record Keys).\n"
               "# The shader warm-up of game builds replays them (docs/design/pipeline-cache.md). One per line:\n"
               "# <shader asset> main|variant|prepass|shadow <color format> <depth format> <depth test> <depth write> <cull> <samples>\n";
    out << text;
    return static_cast<bool>(out);
}

std::vector<SpawnedPrefab> readSpawnedPrefabs(const fs::path& file) {
    std::vector<SpawnedPrefab> out;
    vfs::IStream in(file);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t space = line.find(' ');
        if (space == std::string::npos || space + 1 >= line.size()) continue;
        SpawnedPrefab p;
        p.prefab = AssetDatabase::idFromString(line.substr(0, space));
        p.map = line.substr(space + 1);
        if (p.prefab && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(std::move(p));
    }
    return out;
}

bool appendSpawnedPrefabs(const fs::path& file, const std::vector<SpawnedPrefab>& add, std::string* error) {
    std::vector<SpawnedPrefab> have = readSpawnedPrefabs(file);
    std::string text;
    for (const SpawnedPrefab& p : add)
        if (p.prefab && !p.map.empty() && std::find(have.begin(), have.end(), p) == have.end()) {
            have.push_back(p);
            text += AssetDatabase::idToString(p.prefab) + " " + p.map + "\n";
        }
    if (text.empty()) return true;
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    const bool fresh = !fs::exists(file, ec);
    std::ofstream out(file, std::ios::app);
    if (!out) {
        if (error) *error = "cannot write " + rhi::pipeline_cache::pathText(file);
        return false;
    }
    if (fresh)
        out << "# Prefabs the game spawned from code while it was played in the editor (Project Settings > Rendering > Shader Warmup >\n"
               "# Record Keys). The warm-up of a map also prepares their materials and effects (docs/design/pipeline-cache.md).\n"
               "# One per line: <prefab asset> <map>. Lines can be added by hand.\n";
    out << text;
    return static_cast<bool>(out);
}

fs::path gameShaderCacheDir(const std::string& company, const std::string& product, const fs::path& userData) {
    if (!userData.empty()) return userData / "ShaderCache";
    auto safe = [](const std::string& name) {  // as the prefs folder's names (invalid characters become _)
        std::string out;
        for (unsigned char c : name) out += (c < 32 || std::strchr("<>:\"/\\|?*", c)) ? '_' : static_cast<char>(c);
        while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
        while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
        return out;
    };
    fs::path base;
#ifdef _WIN32
    if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA")) base = local;
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME")) base = fs::path(home) / "Library" / "Caches";
#else
    if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache && *cache) base = cache;
    else if (const char* home = std::getenv("HOME")) base = fs::path(home) / ".cache";
#endif
    if (base.empty()) return {};
    const std::string c = safe(company);
    std::string p = safe(product);
    if (p.empty()) p = "Game";
    auto u8 = [](const std::string& s) { return rhi::pipeline_cache::utf8Path(s); };
    return (c.empty() ? base / u8(p) : base / u8(c) / u8(p)) / "ShaderCache";
}

// ============================================================================== GameWarmup

GameWarmup::~GameWarmup() { shutdown(); }

void GameWarmup::init(const Setup& setup) {
    setup_ = setup;
    if (!setup_.renderer || !setup_.renderer->devicePtr()) return;
    warmup_ = std::make_unique<ShaderWarmup>(*setup_.renderer);
    rhi::Device& device = *setup_.renderer->devicePtr();
    setup_.renderer->setMissingPipelinePolicy(setup_.settings.missingPipeline);
    if (setup_.settings.threads) device.setPipelineThreads(setup_.settings.threads);
    device.setPipelinePhase(setup_.editor ? rhi::PipelinePhase::Editing : rhi::PipelinePhase::Loading);
    settingsHash_ = 0;  // taken at the first update(): the caller sets the quality level before it
    warmup_->setOnFinished([this](const ShaderWarmup::Finished& f) {
        std::erase(blocking_, f.id);
        if (host_) {  // the game's code hears of it (C#: ShaderWarmupCompleted)
            World& world = host_->world();
            const int32_t type = registerShaderWarmupEvent(world);
            ShaderWarmupCompleted e;
            e.pipelines = static_cast<uint32_t>(f.pipelines);
            e.seconds = static_cast<float>(f.seconds);
            e.firstLaunch = f.id == firstLaunchId_ ? 1 : 0;
            e.cancelled = f.cancelled ? 1 : 0;
            if (type >= 0) world.events().emit(static_cast<uint32_t>(type), &e, "Shader warm-up");
        }
    });
    ShaderWarmup::setMain(warmup_.get());
    g_game = this;
    setShaderWarmupBridge(&kBridge);

    const rhi::PipelineCacheInfo cache = device.pipelineCacheInfo();
    firstLaunch_ = cache.enabled && cache.firstLaunch;
    const ShaderWarmupSettings& s = setup_.settings;
    if (!setup_.editor && ((s.firstLaunch && firstLaunch_) || s.background)) {
        ShaderWarmup::Request r;
        r.scope = ShaderWarmup::kEngine | ShaderWarmup::kRecorded | ShaderWarmup::kAlwaysWarm;
        r.recipes = recordedRecipes();
        alwaysWarm(r);
        r.label = firstLaunch_ && s.firstLaunch ? "first launch" : "background";
        const uint64_t id = warmup_->begin(std::move(r));
        if (firstLaunch_ && s.firstLaunch) {
            firstLaunchId_ = id;
            blocking_.push_back(id);
        }
    }
}

void GameWarmup::shutdown() {
    if (g_game == this) {
        setShaderWarmupBridge(nullptr);
        g_game = nullptr;
        ShaderWarmup::setMain(nullptr);
    }
    warmup_.reset();
}

std::vector<SceneRenderer::PipelineRecipe> GameWarmup::recordedRecipes() const {
    return setup_.recordedKeys.empty() ? std::vector<SceneRenderer::PipelineRecipe>{} : readPipelineKeys(setup_.recordedKeys);
}

void GameWarmup::alwaysWarm(ShaderWarmup::Request& r) const {
    if (!setup_.assets || setup_.settings.alwaysWarm.empty()) return;
    for (const AssetInfo* a : setup_.assets->all()) {
        const bool listed = std::any_of(setup_.settings.alwaysWarm.begin(), setup_.settings.alwaysWarm.end(), [&](const std::string& entry) {
            std::string e = entry;
            while (!e.empty() && (e.back() == '/' || e.back() == '\\')) e.pop_back();
            return a->relative == e || (a->relative.size() > e.size() && a->relative.compare(0, e.size(), e) == 0 && a->relative[e.size()] == '/');
        });
        if (!listed) continue;
        if (a->type == AssetType::Material || a->type == AssetType::ShaderGraph) r.materials.push_back(a->id);
        else if (a->type == AssetType::VisualEffect) r.effects.push_back(a->id);
    }
}

ShaderWarmup::Request GameWarmup::mapRequest(const std::string& name) const {
    ShaderWarmup::Request r;
    r.scope = ShaderWarmup::kEngine | ShaderWarmup::kMaterials;
    r.label = "map " + name;
    if (!setup_.maps || !setup_.assets) return r;
    const MapDefinition* map = setup_.maps->find(name);
    if (!map) return r;
    const std::initializer_list<AssetType> types = {AssetType::Material, AssetType::ShaderGraph, AssetType::VisualEffect};
    std::vector<AssetId> assets = mapAssetReferences(*map, setup_.content, *setup_.assets, types);
    // what the game spawns into this map from code (recorded in the editor's Play mode)
    if (!setup_.spawnedPrefabs.empty()) {
        std::vector<AssetId> prefabs;
        for (const SpawnedPrefab& p : readSpawnedPrefabs(setup_.spawnedPrefabs))
            if (p.map == name) prefabs.push_back(p.prefab);
        for (const AssetId id : prefabAssetReferences(prefabs, *setup_.assets, types))
            if (std::find(assets.begin(), assets.end(), id) == assets.end()) assets.push_back(id);
    }
    for (AssetId id : assets) {
        const AssetInfo* info = setup_.assets->find(id);
        if (info && info->type == AssetType::VisualEffect) r.effects.push_back(id);
        else r.materials.push_back(id);
    }
    return r;
}

// The assets of a map start loading behind its loading screen, in the background (AssetManager::preloadSet:
// whatever the registered loaders make of them - meshes, textures, skeletons and clips, prefabs, audio events,
// UI documents...), instead of one by one when the first frame needs them. What neither this map nor the one
// before used is dropped. A streaming map loads what its cells bring: its files name far more than a client
// ever has in memory.
void GameWarmup::preloadMap(const std::string& name) {
    preloaded_.clear();
    AssetManager& manager = AssetManager::instance();
    manager.trim(1);
    if (!setup_.maps || !setup_.assets || setup_.assets != activeAssets()) return;
    const MapDefinition* map = setup_.maps->find(name);
    if (!map || map->streaming.enabled) return;
    const std::initializer_list<AssetType> types = {AssetType::Model,       AssetType::Texture,      AssetType::Material,      AssetType::ShaderGraph,
                                                    AssetType::Animation,   AssetType::AudioEvent,   AssetType::Prefab,        AssetType::Action,
                                                    AssetType::UiDocument,  AssetType::UiStyleSheet, AssetType::Foliage,       AssetType::VolumeProfile,
                                                    AssetType::Terrain,     AssetType::TerrainMaterial, AssetType::VisualEffect,
                                                    AssetType::Vegetation,  AssetType::VegetationMap,   AssetType::SoftBody};
    preloaded_ = manager.preloadSet(mapAssetReferences(*map, setup_.content, *setup_.assets, types));
}

uint64_t GameWarmup::begin(uint32_t scope, const std::string& map, const std::string& label) {
    if (!warmup_) return 0;
    ShaderWarmup::Request r;
    if (scope & ShaderWarmup::kMaterials) r = mapRequest(map.empty() ? map_ : map);
    r.scope |= scope;
    if (scope & ShaderWarmup::kRecorded) r.recipes = recordedRecipes();
    if (scope & ShaderWarmup::kAlwaysWarm) alwaysWarm(r);
    if (!label.empty()) r.label = label;
    return warmup_->begin(std::move(r));
}

bool GameWarmup::blocking() const { return !blocking_.empty(); }

bool GameWarmup::prewarmAsset(uint64_t asset) {
    if (!setup_.renderer) return false;
    const AssetInfo* info = setup_.assets ? setup_.assets->find(asset) : nullptr;
    if (info && info->type == AssetType::VisualEffect) return setup_.renderer->prewarmEffect(asset);
    return setup_.renderer->prewarmMaterial(asset);
}

void GameWarmup::update(ClientHost* host, bool hasCamera, double budgetMs) {
    if (!warmup_) return;
    const auto now = std::chrono::steady_clock::now();
    const double dt = last_.time_since_epoch().count() ? std::chrono::duration<double>(now - last_).count() : 0.0;
    last_ = now;
    SceneRenderer& renderer = *setup_.renderer;
    rhi::Device& device = *renderer.devicePtr();
    if (host != host_) {  // another session: its map is new
        host_ = host;
        map_.clear();
        epoch_ = ~0u;
    }
    // a new map: its materials and effects under the loading screen, then one warm-up frame
    if (host && !host->map().empty() && (host->map() != map_ || host->epoch() != epoch_)) {
        const bool sameMap = host->map() == map_;
        map_ = host->map();
        epoch_ = host->epoch();
        if (!sameMap) preloadMap(map_);
        if (setup_.settings.onMapLoad && !sameMap) {
            ShaderWarmup::Request r = mapRequest(map_);
            r.scope |= ShaderWarmup::kWarmupFrame;
            blocking_.push_back(warmup_->begin(std::move(r)));
            frameWait_ = 0;
        }
    }
    // other settings (MSAA, effects, shadows): their variants of everything loaded, in the background
    if (const uint64_t h = renderer.pipelineSettingsHash(); settingsHash_ == 0) {
        settingsHash_ = h;
    } else if (h != settingsHash_) {
        settingsHash_ = h;
        ShaderWarmup::Request r;
        r.scope = ShaderWarmup::kEngine | ShaderWarmup::kLoaded;
        r.label = "settings changed";
        warmup_->begin(std::move(r));
    }
    warmup_->update(budgetMs);
    // the warm-up frame needs the map's first state and a camera; without one for long, it is skipped
    if (warmup_->wantsWarmupFrame() && !(host && host->mapReady() && hasCamera)) {
        frameWait_ += dt;
        if (frameWait_ > 5.0 || !host) warmup_->warmupFrameDone();
    }
    // the phase: the game is played once nothing blocks and the map is there
    rhi::PipelinePhase phase = rhi::PipelinePhase::Loading;
    if (!blocking() && host && host->connected() && !host->map().empty() && host->mapReady() && hasCamera) phase = rhi::PipelinePhase::Gameplay;
    phase_ = phase;
    if (!setup_.editor && device.pipelinePhase() != phase) device.setPipelinePhase(phase);
    // the game is played: whoever needs the map's assets has them by now (meshes and textures are on the GPU)
    if (phase == rhi::PipelinePhase::Gameplay && !preloaded_.empty() && preloaded_.ready()) preloaded_.clear();
}

namespace {
bool systemPolish() {
#ifdef _WIN32
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_POLISH;
#else
    for (const char* var : {"LC_ALL", "LC_MESSAGES", "LANG"})
        if (const char* v = std::getenv(var); v && *v) return std::strncmp(v, "pl", 2) == 0;
    return false;
#endif
}
}  // namespace

void GameWarmup::drawScreen(ImDrawList* draw, ImVec2 pos, ImVec2 size) const {
    if (!draw) return;
    static const bool polish = systemPolish();
    draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(8, 10, 14, 245));
    const bool first = firstLaunch_ && std::find(blocking_.begin(), blocking_.end(), firstLaunchId_) != blocking_.end();
    const char* title = first ? (polish ? "Przygotowywanie shaderów..." : "Preparing shaders...")
                              : (polish ? "Wczytywanie..." : "Loading...");
    const char* note = first ? (polish ? "Tylko przy pierwszym uruchomieniu (oraz po zmianie karty graficznej lub sterownika)."
                                       : "Only at the first launch (and after a new graphics card or driver).")
                             : "";
    const float p = std::clamp(progress(), 0.0f, 1.0f);
    const ImVec2 t = ImGui::CalcTextSize(title);
    const float cx = pos.x + size.x * 0.5f, cy = pos.y + size.y * 0.5f;
    draw->AddText(ImVec2(cx - t.x * 0.5f, cy - 40.0f), IM_COL32(230, 230, 230, 255), title);
    const float w = std::min(size.x * 0.5f, 520.0f), h = 8.0f;
    draw->AddRectFilled(ImVec2(cx - w * 0.5f, cy - h * 0.5f), ImVec2(cx + w * 0.5f, cy + h * 0.5f), IM_COL32(40, 44, 52, 255), 4.0f);
    draw->AddRectFilled(ImVec2(cx - w * 0.5f, cy - h * 0.5f), ImVec2(cx - w * 0.5f + w * p, cy + h * 0.5f), IM_COL32(110, 170, 255, 255), 4.0f);
    const std::string percent = std::format("{:.0f}%", p * 100.0f);
    const ImVec2 ps = ImGui::CalcTextSize(percent.c_str());
    draw->AddText(ImVec2(cx - ps.x * 0.5f, cy + 14.0f), IM_COL32(170, 170, 170, 255), percent.c_str());
    if (*note) {
        const ImVec2 n = ImGui::CalcTextSize(note);
        draw->AddText(ImVec2(cx - n.x * 0.5f, cy + 40.0f), IM_COL32(130, 130, 130, 255), note);
    }
}

}  // namespace me::render
