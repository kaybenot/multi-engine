#include "GameBuild.h"

#include <algorithm>
#include <sstream>

#include "me/assets/AssetDatabase.h"
#include "me/editor/Git.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"
#include "me/runtime/GameRuntime.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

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

// Assets the game needs at run time: everything except model and texture sources (converted to
// .mesh / .tex), scripts (compiled) and Slang node libraries (compiled into shaders). .meta files
// come along: they hold the asset ids.
bool copyContent(const fs::path& project, const fs::path& to, int& files, std::string* error) {
    const fs::path assets = project / "Assets";
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(assets, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        fs::path file = it->path();
        fs::path source = file;
        if (file.extension() == ".meta") source = fs::path(file).replace_extension();  // the meta's asset
        AssetType type = fs::is_directory(source, ec) ? AssetType::Folder : AssetDatabase::typeFromExtension(source);
        if (type == AssetType::Model || type == AssetType::Texture || source.extension() == ".cs" || source.extension() == ".slang") continue;
        if (!copyFile(file, to / "Assets" / file.lexically_relative(assets), error)) return false;
        ++files;
    }
    return !ec;
}

// Database drivers (bin/managed/Database) for the server: the managed assemblies, their deps.json
// and the native SQLite library of the target platform only (runtimes/<rid>/...).
int copyDatabaseDrivers(const fs::path& from, const fs::path& to, GamePlatform platform, std::string* error) {
    std::vector<std::string> rids;
    switch (platform) {
        case GamePlatform::Windows: rids = {"win-x64", "win-arm64"}; break;
        case GamePlatform::Linux: rids = {"linux-x64", "linux-arm64"}; break;
        case GamePlatform::MacOS: rids = {"osx-x64", "osx-arm64"}; break;
    }
    int count = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const fs::path relative = it->path().lexically_relative(from);
        const std::string first = pathToUtf8(*relative.begin());
        if (first == "runtimes") {
            auto part = relative.begin();
            ++part;
            if (part == relative.end() || std::find(rids.begin(), rids.end(), pathToUtf8(*part)) == rids.end()) continue;
        }
        if (relative.extension() == ".pdb") continue;
        if (!copyFile(it->path(), to / relative, error)) return -1;
        ++count;
    }
    return count;
}

}  // namespace

// ---------------------------------------------------------------- platforms

const std::vector<PlatformInfo>& gamePlatforms() {
    static const std::vector<PlatformInfo> list = {
        {GamePlatform::Windows, "Windows", "Windows", ".exe"},
        {GamePlatform::Linux, "Linux", "Linux", ""},
        {GamePlatform::MacOS, "macOS", "macOS", ""},
    };
    return list;
}

const PlatformInfo& platformInfo(GamePlatform platform) {
    for (const PlatformInfo& p : gamePlatforms())
        if (p.id == platform) return p;
    return gamePlatforms().front();
}

GamePlatform hostPlatform() {
#ifdef _WIN32
    return GamePlatform::Windows;
#elif defined(__APPLE__)
    return GamePlatform::MacOS;
#else
    return GamePlatform::Linux;
#endif
}

namespace {

// `wsl -l -q` prints UTF-16; keep the ASCII bytes.
std::string narrow(const std::string& bytes) {
    std::string out;
    for (char c : bytes)
        if (c != 0 && c != '\r') out += c;
    return out;
}

// Windows path -> path inside WSL (/mnt/d/...)
std::string wslPath(const fs::path& path) {
    std::string p = pathToUtf8(fs::absolute(path).lexically_normal());
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p.size() >= 2 && p[1] == ':') p = "/mnt/" + std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(p[0])))) + p.substr(2);
    return p;
}

}  // namespace

ToolchainStatus checkToolchain(GamePlatform platform) {
    ToolchainStatus s;
    s.checked = true;
    if (platform == hostPlatform()) {
        s.available = true;
        s.summary = "This machine (the editor's own engine build)";
        return s;
    }
    if (platform == GamePlatform::MacOS) {
        s.summary = "Not supported yet";
        s.help = "macOS builds need a Mac with Xcode and MoltenVK (Vulkan on Metal). Build the engine on a Mac when this is supported.";
        return s;
    }
    if (platform == GamePlatform::Linux && hostPlatform() == GamePlatform::Windows) {
        // Linux on Windows: a WSL distribution with cmake, a C++20 compiler and ninja.
        std::string list;
        if (GitClient::exec("wsl.exe -l -q", list) != 0) {
            s.summary = "WSL is not installed";
            s.help = "Install WSL (wsl --install -d Ubuntu), then in Ubuntu: sudo apt install build-essential cmake ninja-build "
                     "libx11-dev libxext-dev libwayland-dev libxkbcommon-dev (the last ones only for the client).";
            return s;
        }
        std::istringstream lines(narrow(list));
        std::string distro, problems;
        while (std::getline(lines, distro)) {
            while (!distro.empty() && (distro.back() == ' ' || distro.back() == '\n')) distro.pop_back();
            if (distro.empty() || distro.rfind("docker-desktop", 0) == 0) continue;
            std::string out;
            int rc = GitClient::exec("wsl.exe -d " + distro + " -e sh -c \"command -v cmake && command -v c++ && command -v ninja\"", out);
            if (rc == 0) {
                s.available = true;
                s.wslDistro = distro;
                s.summary = "WSL: " + distro + " (cmake, c++, ninja)";
                return s;
            }
            problems += (problems.empty() ? "" : ", ") + distro;
        }
        s.summary = problems.empty() ? "WSL has no Linux distribution" : "WSL distributions without build tools (or not starting): " + problems;
        s.help = "In a WSL distribution (e.g. wsl --install -d Ubuntu): sudo apt install build-essential cmake ninja-build "
                 "libx11-dev libxext-dev libwayland-dev libxkbcommon-dev. Then press Check again.";
        return s;
    }
    s.summary = "Cross-compiling to this platform is not supported";
    s.help = "Build the engine on that platform and make the game build there.";
    return s;
}

GameBuildOutput gameBuildPaths(const Project& project, const fs::path& outputDir, GamePlatform platform) {
    const PlatformInfo& info = platformInfo(platform);
    const fs::path base = outputDir / info.folder;
    GameBuildOutput out;
    out.serverExe = base / (project.name + "Server") / (project.name + "Server" + info.exeSuffix);
    out.clientExe = base / project.name / (project.name + info.exeSuffix);
    return out;
}

namespace {

// Builds GameServer (+ GameClient) for Linux inside WSL with build.sh. Returns the bin folder.
bool buildRuntimesInWsl(const GameBuildInput& in, fs::path& binDir, const std::function<void(const std::string&)>& log, std::string* error) {
    const std::string engine = wslPath(in.engineDir);
    const std::string target = in.serverOnly ? "server" : "runtime";
    std::string cmd = "wsl.exe -d " + in.toolchain.wslDistro + " -e bash -lc \"cd '" + engine + "' && ./build.sh release " + target + "\"";
    log("build: Linux runtime in WSL (" + in.toolchain.wslDistro + "): ./build.sh release " + target);
    int rc = runCaptured(cmd, [&](std::string_view line) {
        if (!line.empty()) log("[linux] " + std::string(line));
    });
    if (rc != 0) {
        if (error) *error = "the Linux engine build failed (see the console)";
        return false;
    }
    binDir = in.engineDir / "build" / "linux-release" / "bin";
    return true;
}

}  // namespace

bool buildGame(const GameBuildInput& in, GameBuildOutput& out, const std::function<void(const std::string&)>& log,
               std::string* error) {
    const Project& p = in.project;
    const PlatformInfo& platform = platformInfo(in.platform);
    const std::string kExe = platform.exeSuffix;
    out = gameBuildPaths(p, in.outputDir, in.platform);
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
    // Native executables: the editor's own for its platform, a separate engine build otherwise.
    fs::path binDir = in.runtimeBinDir;
    if (in.platform != hostPlatform()) {
        if (!in.toolchain.available) {
            if (error) *error = platform.name + std::string(" builds are not available on this machine: ") + in.toolchain.summary;
            return false;
        }
        if (!buildRuntimesInWsl(in, binDir, log, error)) return false;
    }
    const fs::path serverBin = binDir / ("GameServer" + kExe);
    const fs::path clientBin = binDir / ("GameClient" + kExe);
    if (!fs::exists(serverBin, ec) || (!in.serverOnly && !fs::exists(clientBin, ec))) {
        if (error) *error = "GameServer/GameClient not found in " + pathToUtf8(binDir) + ": build the engine";
        return false;
    }

    // Fresh folders: no files from older builds (removed assets, renamed scripts).
    std::vector<fs::path> dirs = {serverDir};
    if (!in.serverOnly) dirs.push_back(clientDir);
    for (const fs::path& dir : dirs) {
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
    config.engineVersion = kEngineVersion;
    config.settings = p.settings;  // network, physics, enabled modules, ...

    struct Side {
        const char* label;
        fs::path dir;
        fs::path exe;
        fs::path bin;
        const char* scripts;
    } sides[] = {{"server", serverDir, out.serverExe, serverBin, "Game.Server."}, {"client", clientDir, out.clientExe, clientBin, "Game.Client."}};

    const std::vector<std::string> modules = resolveEnabledPackages(PackageCatalog::instance(), p.settings);
    const bool database = std::find(modules.begin(), modules.end(), "me.database") != modules.end();

    for (const Side& side : sides) {
        if (in.serverOnly && side.dir == clientDir) continue;
        log(std::string("build: ") + side.label + " -> " + pathToUtf8(side.dir));
        if (!copyFile(side.bin, side.exe, error)) return false;
        const fs::path managed = side.dir / "Managed";
        if (copyMatching(in.engineManagedDir, "Engine.Managed.", managed, error) < 1) {
            if (error && error->empty()) *error = "Engine.Managed not found in " + pathToUtf8(in.engineManagedDir);
            return false;
        }
        if (copyMatching(scripts, "Game.Shared.", managed, error) < 0) return false;
        if (copyMatching(scripts, side.scripts, managed, error) < 0) return false;
        if (database && side.dir == serverDir) {  // clients never get database drivers
            int drivers = copyDatabaseDrivers(in.engineManagedDir / "Database", managed / "Database", in.platform, error);
            if (drivers < 0) return false;
            if (drivers == 0) {
                if (error) *error = "database drivers not found in " + pathToUtf8(in.engineManagedDir / "Database") + ": build the engine (build.bat)";
                return false;
            }
            log("build:   database drivers (" + std::to_string(drivers) + " files)");
        }
        int files = 0;
        if (!copyContent(p.root, side.dir / "Content", files, error)) return false;
        if (!config.save(side.dir / "game.json", error)) return false;
        log("build:   " + std::to_string(files) + " content files");
    }

    if (in.serverOnly) return true;
    // Client only: converted meshes, textures, compiled shader graphs, and the engine's shaders.
    int meshes = 0, textures = 0, materials = 0;
    for (const auto& entry : fs::directory_iterator(p.libraryDir() / "Imported", ec)) {
        const fs::path ext = entry.path().extension();
        if (ext != ".mesh" && ext != ".tex" && ext != ".shader") continue;
        if (!copyFile(entry.path(), clientDir / "Content" / "Library" / "Imported" / entry.path().filename(), error)) return false;
        ++(ext == ".mesh" ? meshes : ext == ".tex" ? textures : materials);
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
    log("build:   " + std::to_string(meshes) + " meshes, " + std::to_string(textures) + " textures, " + std::to_string(materials) +
        " shader graphs, " + std::to_string(shaders) + " engine shaders");
    return true;
}

}  // namespace me::editor
