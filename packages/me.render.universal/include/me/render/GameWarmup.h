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
//   if (warmup.blocking()) warmup.drawScreen(ImGui::GetForegroundDrawList(), pos, size);
//   if (warmup.wantsWarmupFrame()) { rhi::AsyncPipelines async(device); render(); warmup.warmupFrameDone(); }
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/assets/Texture.h"
#include "me/render/ShaderWarmup.h"
#include "me/rendering/RenderingSettings.h"

struct ImDrawList;
struct ImVec2;

namespace me {
class AssetDatabase;
class ClientHost;
class MapRegistry;
}  // namespace me

namespace me::render {

class GameWarmup {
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
    ~GameWarmup();
    GameWarmup(const GameWarmup&) = delete;
    GameWarmup& operator=(const GameWarmup&) = delete;

    /// Starts the first-launch (or background) warm-up as the settings say and makes this the
    /// process's warm-up (ShaderWarmup::main, the C# API).
    void init(const Setup& setup);
    void shutdown();

    /// Once per frame before rendering: notices map changes (a map's warm-up), settings changes, works
    /// through the warm-ups and sets the device's pipeline phase (Gameplay once nothing blocks).
    void update(ClientHost* host, bool hasCamera, double budgetMs = 6.0);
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

    /// The engine's "Preparing shaders" screen (Shader Warmup > Built-in Screen): a progress bar over
    /// the whole view, in English or Polish (the system's language).
    void drawScreen(ImDrawList* draw, ImVec2 pos, ImVec2 size) const;
    bool builtInScreen() const { return setup_.settings.builtInScreen; }

    /// A warm-up of `scope` (ShaderWarmup::k*; kMaterials with `map`: that map's, "" the current one).
    uint64_t begin(uint32_t scope, const std::string& map, const std::string& label);

private:
    ShaderWarmup::Request mapRequest(const std::string& map) const;
    void preloadMap(const std::string& map);
    void alwaysWarm(ShaderWarmup::Request& r) const;
    std::vector<SceneRenderer::PipelineRecipe> recordedRecipes() const;

    Setup setup_;
    std::unique_ptr<ShaderWarmup> warmup_;
    std::vector<uint64_t> blocking_;  // warm-ups the game waits for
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
