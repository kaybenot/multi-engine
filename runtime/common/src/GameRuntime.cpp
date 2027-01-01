#include "me/runtime/GameRuntime.h"

#include <iterator>
#include <string_view>

#include <nlohmann/json.hpp>

#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/core/UserFolders.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/netcode/NetworkSettings.h"
#include "me/scripting/ManagedModule.h"
#include "me/world/Builtins.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace me {
namespace fs = std::filesystem;

bool GameConfig::load(const fs::path& file, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(file, j, error)) return false;
    if (!j.is_object()) {
        if (error) *error = file.string() + ": not an object";
        return false;
    }
    name = j.value("name", name);
    startupScene = j.value("startupScene", startupScene);
    engineVersion = j.value("engineVersion", engineVersion);
    if (auto it = j.find("settings"); it != j.end()) settings.fromJson(*it);
    // builds made by engine 0.2
    nlohmann::json legacy = nlohmann::json::object();
    for (const char* key : {"port", "tickRate", "interestRadius"})
        if (j.contains(key)) legacy[key] = j[key];
    if (!legacy.empty()) settings.fromJson(nlohmann::json{{"Network", legacy}});
    packages.clear();
    if (auto it = j.find("packages"); it != j.end() && it->is_array())
        for (const auto& pj : *it) {
            PackageManifest m;
            std::string err;
            if (PackageManifest::fromJson(pj, m, &err)) packages.push_back(std::move(m));
            else if (error) *error = err;
        }
    return true;
}

bool GameConfig::save(const fs::path& file, std::string* error) const {
    nlohmann::json j;
    j["name"] = name;
    j["startupScene"] = startupScene;
    j["engineVersion"] = engineVersion;
    j["settings"] = settings.toJson();
    nlohmann::json list = nlohmann::json::array();
    for (const PackageManifest& m : packages) list.push_back(m.toJson());
    j["packages"] = list;
    return scene::writeJson(file, j, error);
}

GameRuntime::GameRuntime() = default;
GameRuntime::~GameRuntime() {
    if (loaded_) AssetManager::instance().setHotReload(hotReloadBefore_);
    if (activeAssets() == &assets_) setActiveAssets(nullptr);
    if (mountedPackages_) vfs::unmountAll();
}

namespace {
struct ManagedOption {
    const char* flag;
    const char* key;
    bool takesValue = true;  // false: a switch (C# gets "true")
};
constexpr ManagedOption kManagedOptions[] = {
    {"--db", "db"},
    {"--db-provider", "dbProvider"},
    {"--user-data", "userData"},
    // package me.auth: who may play on a dedicated server (overrides Project Settings > Auth > Build)
    {"--auth-providers", "authProviders"},
    {"--allow-dev", "allowDev", false},
    {"--allow-guest", "allowGuest", false},
    // the debug HUD (C# DebugHud) even when Project Settings > Player > Debug HUD in builds is off
    {"--debug-hud", "debugHud", false},
};
}  // namespace

nlohmann::json GameRuntime::managedArgs(int argc, char** argv) {
    nlohmann::json args = nlohmann::json::object();
    for (int i = 1; i < argc; ++i) {
        for (const ManagedOption& o : kManagedOptions) {
            if (std::string_view(argv[i]) != o.flag) continue;
            if (!o.takesValue) args[o.key] = "true";
            else if (i + 1 < argc) args[o.key] = argv[++i];
            break;
        }
    }
    return args;
}

int GameRuntime::managedArgCount(int argc, char** argv, int i) {
    for (const ManagedOption& o : kManagedOptions) {
        if (std::string_view(argv[i]) != o.flag) continue;
        if (!o.takesValue) return 1;
        return i + 1 < argc ? 2 : 0;
    }
    return 0;
}

bool GameRuntime::load(const fs::path& gameDir, uint32_t context, std::string* error, const nlohmann::json& managedArgs) {
    dir_ = gameDir;
    if (!config_.load(gameDir / "game.json", error)) return false;
    logInfo("{} {} made with Multi Engine {}", config_.productName(), config_.settings.player.version, config_.engineVersion);
    // A build: its files do not change while it runs, so nothing checks them again (me/assets/AssetManager.h).
    if (!loaded_) hotReloadBefore_ = AssetManager::instance().hotReload();
    loaded_ = true;
    AssetManager::instance().setHotReload(false);
    // A client of a game with a local server (gameType singleplayer / both) runs the server too: the
    // packages' server parts and Game.Server.dll (in the build's Managed/) are loaded as well.
    if ((context & kContextClient) && config_.settings.player.hasLocalServer()) context |= kContextServer;
    context_ = context;
    // content packages (Content.mepak, Audio.mepak, Shaders.mepak, patches after them): mounted over the folders
    // they replace, so everything below reads the same paths as in a build with loose files
    if (!mountedPackages_) {
        const int packages = vfs::mountAll(gameDir, error);
        if (packages < 0) return false;
        mountedPackages_ = packages > 0;
    }
    if (!assets_.open(gameDir / "Content", error)) return false;
    setActiveAssets(&assets_);
    {  // what is made while playing: the player's cache folder, or the game's own where there is none
        std::filesystem::path cache = config_.settings.player.prefsInGameFolder ? std::filesystem::path() : userCacheFolder(config_.settings.player.company, config_.productName());
        if (cache.empty()) cache = gameDir / "Saved";
        GeneratedAssets::instance().setFolder(cache / "Generated");
    }

    // The game's packages (game.json), their libraries next to the executable.
    PackageCatalog& catalog = PackageCatalog::instance();
    for (const PackageManifest& m : config_.packages) catalog.add(m, executableDirectory());
    std::vector<std::string> warnings;
    packages_.load(config_.settings, context, &warnings);
    for (const auto& w : warnings) logWarn("packages: {}", w);
    // what the C# code misses when it cannot start below: a package that did not load is the usual reason
    const auto failed = [&](const std::string& why) {
        if (!error) return false;
        *error = why;
        for (const auto& w : warnings) *error += "\n" + w;
        return false;
    };
    std::string list;
    for (const auto& id : packages_.enabledIds()) list += (list.empty() ? "" : ", ") + id;
    logInfo("packages: {}", list);

    const fs::path managed = gameDir / "Managed";
    module_ = ManagedModule::load(managed, managed, error, ManagedModule::packageAssemblies(packages_, managed, context));
    if (!module_) return failed(error ? *error : std::string());
    module_->configure(context & kContextClient ? "client" : "server", gameDir, config_.name, config_.settings, packages_.enabledIds(),
                       managedArgs);
    registerBuiltins(components_, positionEncoding(config_.settings));
    packages_.registerComponents(components_);
    if (!module_->registerTypes(components_, rpcs_)) return failed("registering C# types failed (the log says which)");
    components_.finalize();
    logInfo("{}: {} components, {} messages", config_.name, components_.count(), rpcs_.count());
    std::vector<std::string> mapWarnings;
    maps_.load(config_.settings, assets_, config_.startupScene, &mapWarnings);
    for (const auto& w : mapWarnings) logWarn("maps: {}", w);
    return true;
}

fs::path executableDirectory() { return native::executableDirectory(); }

std::string executableName() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    const fs::path file(std::wstring(buffer, GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)))));
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    const fs::path file = _NSGetExecutablePath(buffer, &size) == 0 ? fs::path(buffer) : fs::path();
#elif defined(__EMSCRIPTEN__)
    const fs::path file;
#else
    std::error_code ec;
    const fs::path file = fs::read_symlink("/proc/self/exe", ec);
#endif
    const std::u8string name = file.stem().u8string();
    return name.empty() ? std::string("Game") : std::string(name.begin(), name.end());
}

}  // namespace me
