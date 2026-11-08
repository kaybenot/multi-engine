#include "me/runtime/GameRuntime.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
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
    port = static_cast<uint16_t>(j.value("port", static_cast<int>(port)));
    tickRate = j.value("tickRate", tickRate);
    interestRadius = j.value("interestRadius", interestRadius);
    engineVersion = j.value("engineVersion", engineVersion);
    return true;
}

bool GameConfig::save(const fs::path& file, std::string* error) const {
    nlohmann::json j;
    j["name"] = name;
    j["startupScene"] = startupScene;
    j["port"] = port;
    j["tickRate"] = tickRate;
    j["interestRadius"] = interestRadius;
    j["engineVersion"] = engineVersion;
    return scene::writeJson(file, j, error);
}

GameRuntime::GameRuntime() = default;
GameRuntime::~GameRuntime() {
    if (activeAssets() == &assets_) setActiveAssets(nullptr);
}

bool GameRuntime::load(const fs::path& gameDir, std::string* error) {
    dir_ = gameDir;
    if (!config_.load(gameDir / "game.json", error)) return false;
    if (!assets_.open(gameDir / "Content", error)) return false;
    setActiveAssets(&assets_);

    const fs::path managed = gameDir / "Managed";
    module_ = ManagedModule::load(managed, managed, error);
    if (!module_) return false;
    registerBuiltins(components_);
    if (!module_->registerTypes(components_, rpcs_)) {
        if (error) *error = "registering C# types failed";
        return false;
    }
    components_.finalize();
    logInfo("{}: {} components, {} messages", config_.name, components_.count(), rpcs_.count());
    return true;
}

fs::path executableDirectory() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return fs::path(std::wstring(buffer, n)).parent_path();
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0) return fs::current_path();
    return fs::weakly_canonical(buffer).parent_path();
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::current_path() : p.parent_path();
#endif
}

}  // namespace me
