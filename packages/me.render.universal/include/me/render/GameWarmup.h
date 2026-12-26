#pragma once
// The shader warm-up of a game's view (docs/design/pipeline-cache.md), as Project Settings >
// Rendering > Shader Warmup asks for it: the first-launch warm-up (an empty or invalid pipeline cache),
// every map's under its loading screen, a background one, again after the settings changed (MSAA,
// effects). It also tells the device when the game is being played (rhi::PipelinePhase) and gives C#
// its ShaderWarmup API (me.rendering's ShaderWarmupBridge). The game client and the editor's Play
// mode use it; one per process is the C# API's.
//
//   GameWarmup warmup;
//   warmup.init({&renderer, &game.maps(), &game.assets(), content, content / "PipelineKeys.txt", rendering.shaderWarmup, false,
//                content / "SpawnedPrefabs.txt"});
//   // every frame, before rendering:
//   warmup.update(host, hasCamera);
//   (render::ClientFrame does this, and shows how far it is on the loading screen)
//   if (warmup.wantsWarmupFrame()) { rhi::AsyncPipelines async(device); render(); warmup.warmupFrameDone(); }
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/assets/Texture.h"
#include "me/maps/Preload.h"
#include "me/render/ShaderWarmup.h"
#include "me/rendering/RenderingSettings.h"

namespace me {
class AssetDatabase;
class ClientHost;
class MapRegistry;
}  // namespace me

namespace me::render {

class GameWarmup final : public AssetPreparer {
public:
    struct Setup {
        SceneRenderer* renderer = nullptr;
        const MapRegistry* maps = nullptr;
        const AssetDatabase* assets = nullptr;
        std::filesystem::path content;       ///< where the maps' scenes are (a build's Content, the project)
        std::filesystem::path recordedKeys;  ///< PipelineKeys.txt to replay (missing: none)
        ShaderWarmupSettings settings;
        bool editor = false;                 ///< the editor's Play mode: phase Editing outside play, no first-launch screen
        /// SpawnedPrefabs.txt: prefabs the game spawns from code, per map (missing: none). A map's
        /// warm-up prepares their materials and effects as well as those of the map's files.
        std::filesystem::path spawnedPrefabs;
    };
    GameWarmup() = default;
    ~GameWarmup() override;
    GameWarmup(const GameWarmup&) = delete;
    GameWarmup& operator=(const GameWarmup&) = delete;

    /// Starts the first-launch (or background) warm-up as the settings say and makes this the
    /// process's warm-up (ShaderWarmup::main, the C# API).
    void init(const Setup& setup);
    void shutdown();

    /// Once per frame before rendering: notices map changes (a map's warm-up), settings changes, works
    /// through the warm-ups and sets the device's pipeline phase (Gameplay once nothing blocks).
    /// behindScreen: a loading screen covers the game (the phase stays Loading).
    void update(ClientHost* host, bool hasCamera, double budgetMs = 6.0, bool behindScreen = false);
    /// A warm-up the game waits for (first launch, a map): show the preparing / loading screen.
    bool blocking() const;
    bool wantsWarmupFrame() const { return warmup_ && warmup_->wantsWarmupFrame(); }
    void warmupFrameDone() {
        if (warmup_) warmup_->warmupFrameDone();
    }
    float progress() const { return warmup_ ? warmup_->progress() : 1.0f; }
    /// What update() found: Gameplay once nothing blocks and the map is there. The game client's
    /// device follows it; the editor sets it around the Game view's render only (its other views
    /// are not the game).
    rhi::PipelinePhase phase() const { return phase_; }
    bool firstLaunch() const { return firstLaunch_; }
    ShaderWarmup* warmup() { return warmup_.get(); }
    SceneRenderer* renderer() const { return setup_.renderer; }
    /// One material, shader graph or visual effect (C#: ShaderWarmup.Prewarm).
    bool prewarmAsset(uint64_t asset);

    /// The map whose assets and shaders update() prepared last ("" none), and how far its assets are (0..1).
    const std::string& map() const { return map_; }
    float preloadProgress() const { return !preparing_.empty() ? 0.0f : preloaded_.empty() ? 1.0f : static_cast<float>(preloaded_.done()) / static_cast<float>(preloaded_.size()); }
    bool firstLaunchBlocking() const;  ///< the first launch's warm-up is what the game waits for
    /// Shader Warmup > Built-in Screen: the engine's loading screen waits for the warm-up and shows how far it is.
    bool builtInScreen() const { return setup_.settings.builtInScreen; }

    /// A warm-up of `scope` (ShaderWarmup::k*; kMaterials with `map`: that map's, "" the current one).
    uint64_t begin(uint32_t scope, const std::string& map, const std::string& label);

    // Assets game code loads ahead (C#: Assets.PreloadAsync, Maps.PreloadAsync): onto the graphics card, materials compiled.
    bool prepare(const AssetInfo& asset, bool client) override;
    bool findMapAssets(const std::string& map) override;
    bool mapAssets(const std::string& map, std::vector<AssetId>& out) override;

private:
    using Assets = std::vector<AssetId>;
    ShaderWarmup::Request mapRequest(const std::string& map, const Assets& assets) const;
    void preloadMap(const std::string& map, const Assets& assets);
    std::vector<AssetId> preloadable(const std::string& map, const Assets& assets) const;
    Assets takeMapAssets(const std::string& map);  // what findMapAssets() found, or looks now
    void alwaysWarm(ShaderWarmup::Request& r) const;
    std::vector<SceneRenderer::PipelineRecipe> recordedRecipes() const;

    Setup setup_;
    std::unique_ptr<ShaderWarmup> warmup_;
    std::vector<uint64_t> blocking_;  // warm-ups the game waits for
    // What maps refer to: their scenes and prefabs are read for it, away from the frame's thread in a game build (the
    // editor's assets may change under it).
    std::unordered_map<std::string, std::future<Assets>> found_;
    std::string preparing_;           // the map that was entered while its assets are looked up
    std::vector<AssetRef<TextureData>> preloadedTextures_;  // without texture streaming
    AssetSet preloaded_;              // the map's assets, kept in memory until the game is played
    uint64_t firstLaunchId_ = 0;
    bool firstLaunch_ = false;
    ClientHost* host_ = nullptr;
    std::string map_;
    uint32_t epoch_ = ~0u;
    uint64_t settingsHash_ = 0;
    double frameWait_ = 0;  // s the warm-up frame has waited for a camera
    rhi::PipelinePhase phase_ = rhi::PipelinePhase::Loading;
    std::chrono::steady_clock::time_point last_{};
};

/// The file of recorded pipeline keys (ProjectSettings/PipelineKeys.txt, Content/PipelineKeys.txt):
/// adds the recipes in `add` that are not there yet. Thread: the caller's.
bool appendPipelineKeys(const std::filesystem::path& file, const std::vector<SceneRenderer::PipelineRecipe>& add, std::string* error = nullptr);
std::vector<SceneRenderer::PipelineRecipe> readPipelineKeys(const std::filesystem::path& file);

/// A prefab the game spawned from code into a map (scene::instantiatePrefab while the editor plays it).
struct SpawnedPrefab {
    std::string map;
    uint64_t prefab = 0;
    bool operator==(const SpawnedPrefab&) const = default;
};
/// The file of spawned prefabs (ProjectSettings/SpawnedPrefabs.txt, Content/SpawnedPrefabs.txt), one
/// "<prefab asset> <map>" per line: adds the ones not there yet.
bool appendSpawnedPrefabs(const std::filesystem::path& file, const std::vector<SpawnedPrefab>& add, std::string* error = nullptr);
std::vector<SpawnedPrefab> readSpawnedPrefabs(const std::filesystem::path& file);

/// The persistent pipeline cache folder of a game: the player's cache folder (Windows
/// %LOCALAPPDATA%\<company>\<game>\ShaderCache, Linux $XDG_CACHE_HOME or ~/.cache/<company>/<game>/ShaderCache,
/// macOS ~/Library/Caches/<company>/<game>/ShaderCache), or <userData>/ShaderCache when given.
std::filesystem::path gameShaderCacheDir(const std::string& company, const std::string& product, const std::filesystem::path& userData = {});

}  // namespace me::render
