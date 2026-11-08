#include "GameBuild.h"

#include "Platform.h"
#include "me/assets/AssetDatabase.h"
#include "me/runtime/GameRuntime.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr const char* kExe = ".exe";
#else
constexpr const char* kExe = "";
#endif

bool copyFile(const fs::path& from, const fs::path& to, std::string* error) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec && error) *error = "copy " + pathToUtf8(from) + ": " + ec.message();
    return !ec;
}

// Copies files of `dir` whose name starts with `prefix` (e.g. "Game.Server." -> dll + pdb).
int copyMatching(const fs::path& dir, const std::string& prefix, const fs::path& to, std::string* error) {
    int count = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        std::string name = pathToUtf8(entry.path().filename());
        if (name.rfind(prefix, 0) != 0) continue;
        if (!copyFile(entry.path(), to / entry.path().filename(), error)) return -1;
        ++count;
    }
    return count;
}

// Assets the game needs at run time: everything except model sources (converted to .mesh)
// and scripts (compiled). .meta files come along: they hold the asset ids.
bool copyContent(const fs::path& project, const fs::path& to, int& files, std::string* error) {
    const fs::path assets = project / "Assets";
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(assets, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        fs::path file = it->path();
        fs::path source = file;
        if (file.extension() == ".meta") source = fs::path(file).replace_extension();  // the meta's asset
        AssetType type = fs::is_directory(source, ec) ? AssetType::Folder : AssetDatabase::typeFromExtension(source);
        if (type == AssetType::Model || source.extension() == ".cs") continue;
        if (!copyFile(file, to / "Assets" / file.lexically_relative(assets), error)) return false;
        ++files;
    }
    return !ec;
}

}  // namespace

const char* platformFolder() {
#ifdef _WIN32
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Linux";
#endif
}

GameBuildOutput gameBuildPaths(const Project& project, const fs::path& outputDir) {
    const fs::path base = outputDir / platformFolder();
    GameBuildOutput out;
    out.serverExe = base / (project.name + "Server") / (project.name + "Server" + kExe);
    out.clientExe = base / project.name / (project.name + kExe);
    return out;
}

bool buildGame(const GameBuildInput& in, GameBuildOutput& out, const std::function<void(const std::string&)>& log,
               std::string* error) {
    const Project& p = in.project;
    out = gameBuildPaths(p, in.outputDir);
    const fs::path serverDir = out.serverExe.parent_path();
    const fs::path clientDir = out.clientExe.parent_path();
    const fs::path scripts = p.managedDir();
    std::error_code ec;

    if (!fs::exists(scripts / "Game.Shared.dll", ec)) {
        if (error) *error = "scripts are not built (Library/Managed/Game.Shared.dll missing)";
        return false;
    }
    if (p.startupScene.empty() || !fs::exists(p.root / pathFromUtf8(p.startupScene), ec)) {
        if (error) *error = "the project has no startup scene (File > Set as startup scene)";
        return false;
    }
    const fs::path serverBin = in.runtimeBinDir / (std::string("GameServer") + kExe);
    const fs::path clientBin = in.runtimeBinDir / (std::string("GameClient") + kExe);
    if (!fs::exists(serverBin, ec) || !fs::exists(clientBin, ec)) {
        if (error) *error = "GameServer/GameClient not found next to the editor (" + pathToUtf8(in.runtimeBinDir) + "): build the engine";
        return false;
    }

    // Fresh folders: no files from older builds (removed assets, renamed scripts).
    for (const fs::path& dir : {serverDir, clientDir}) {
        fs::remove_all(dir, ec);
        if (ec) {
            if (error) *error = "cannot clean " + pathToUtf8(dir) + " (is the game still running?): " + ec.message();
            return false;
        }
        fs::create_directories(dir, ec);
    }

    GameConfig config;
    config.name = p.name;
    config.startupScene = p.startupScene;
    config.port = p.port;
    config.tickRate = p.tickRate;
    config.interestRadius = p.interestRadius;
    config.engineVersion = kEngineVersion;

    struct Side {
        const char* label;
        fs::path dir;
        fs::path exe;
        fs::path bin;
        const char* scripts;
    } sides[] = {{"server", serverDir, out.serverExe, serverBin, "Game.Server."}, {"client", clientDir, out.clientExe, clientBin, "Game.Client."}};

    for (const Side& side : sides) {
        log(std::string("build: ") + side.label + " -> " + pathToUtf8(side.dir));
        if (!copyFile(side.bin, side.exe, error)) return false;
        const fs::path managed = side.dir / "Managed";
        if (copyMatching(in.engineManagedDir, "Engine.Managed.", managed, error) < 1) {
            if (error && error->empty()) *error = "Engine.Managed not found in " + pathToUtf8(in.engineManagedDir);
            return false;
        }
        if (copyMatching(scripts, "Game.Shared.", managed, error) < 0) return false;
        if (copyMatching(scripts, side.scripts, managed, error) < 0) return false;
        int files = 0;
        if (!copyContent(p.root, side.dir / "Content", files, error)) return false;
        if (!config.save(side.dir / "game.json", error)) return false;
        log("build:   " + std::to_string(files) + " content files");
    }

    // Client only: converted meshes and shaders.
    int meshes = 0;
    for (const auto& entry : fs::directory_iterator(p.libraryDir() / "Imported", ec)) {
        if (entry.path().extension() != ".mesh") continue;
        if (!copyFile(entry.path(), clientDir / "Content" / "Library" / "Imported" / entry.path().filename(), error)) return false;
        ++meshes;
    }
    int shaders = 0;
    for (const auto& entry : fs::directory_iterator(in.shaderDir, ec)) {
        if (entry.path().extension() != ".spv") continue;
        if (!copyFile(entry.path(), clientDir / "shaders" / entry.path().filename(), error)) return false;
        ++shaders;
    }
    if (shaders == 0) {
        if (error) *error = "no compiled shaders in " + pathToUtf8(in.shaderDir);
        return false;
    }
    log("build:   " + std::to_string(meshes) + " meshes, " + std::to_string(shaders) + " shaders");
    return true;
}

}  // namespace me::editor
