#include "GameBuild.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <unordered_map>

#include "DotNetSdk.h"
#include "GameIcon.h"
#include "LibraryImports.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/PrefabInstances.h"
#include "me/assets/Scene.h"
#include "me/core/ContentPackage.h"
#include "me/core/EngineVersion.h"
#include "me/editor/Git.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"
#include "me/netcode/NetworkSettings.h"
#include "me/runtime/GameContent.h"
#include "me/runtime/GameRuntime.h"
#if ME_WITH_DOTNET
#include "me/scripting/DotNetHost.h"
#endif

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

// One C# assembly and its companions (.pdb, .xml, .deps.json) - exactly this name: copying by
// prefix would take MultiEngine.Rendering.Universal along with MultiEngine.Rendering.
int copyAssembly(const fs::path& dir, const std::string& name, const fs::path& to, std::string* error) {
    int count = 0;
    std::error_code ec;
    for (const char* ext : {".dll", ".pdb", ".xml", ".deps.json"}) {
        const fs::path file = dir / pathFromUtf8(name + ext);
        if (!fs::is_regular_file(file, ec)) continue;
        if (!copyFile(file, to / file.filename(), error)) return -1;
        ++count;
    }
    return count;
}

// The .NET runtime the editor runs on, into <side>/dotnet (host/fxr/<v> and shared/Microsoft.NETCore.App/<v>,
// with Microsoft's license files): a player needs no .NET installed (DotNetHost looks there first).
// Returns the runtime version copied, empty when there is none to copy (the build still works where .NET 11+
// is installed). Unchanged files are not copied again.
std::string copyDotnetRuntime(const fs::path& to, std::string* error) {
#if ME_WITH_DOTNET
    std::error_code ec;
    const fs::path fxr = findHostFxr(nullptr);
    if (fxr.empty()) return {};
    const fs::path root = fxr.parent_path().parent_path().parent_path().parent_path();
    if (fs::equivalent(root, to, ec)) return {};
    // the newest Microsoft.NETCore.App of major 11 or newer (Engine.Managed asks for 11.0, rolling forward)
    fs::path framework;
    std::vector<int> best;
    for (const auto& entry : fs::directory_iterator(root / "shared" / "Microsoft.NETCore.App", ec)) {
        if (!entry.is_directory()) continue;
        std::vector<int> v;
        std::stringstream s(pathToUtf8(entry.path().filename()));
        for (std::string part; std::getline(s, part, '.');) v.push_back(std::atoi(part.c_str()));  // "10.0.1-rc.2" -> 10, 0, 1
        if (v.empty() || v[0] < kDotNetSdkMajor || pathToUtf8(entry.path().filename()).find('-') != std::string::npos) continue;  // no previews
        if (v > best) best = v, framework = entry.path();
    }
    if (framework.empty()) return {};
    const auto copyTree = [&](const fs::path& from, const fs::path& dest) {
        fs::create_directories(dest, ec);
        fs::copy(from, dest, fs::copy_options::recursive | fs::copy_options::update_existing, ec);
        if (ec && error) *error = "copy " + pathToUtf8(from) + ": " + ec.message();
        return !ec;
    };
    const fs::path out = to / "dotnet";
    if (!copyTree(fxr.parent_path(), out / "host" / "fxr" / fxr.parent_path().filename())) return {};
    if (!copyTree(framework, out / "shared" / "Microsoft.NETCore.App" / framework.filename())) return {};
    for (const char* license : {"LICENSE.txt", "ThirdPartyNotices.txt"})
        if (fs::is_regular_file(root / license, ec)) fs::copy_file(root / license, out / license, fs::copy_options::update_existing, ec);
    return pathToUtf8(framework.filename());
#else
    (void)to;
    (void)error;
    return {};
#endif
}

// System32 of this computer; empty on other systems.
fs::path windowsSystemFolder() {
#ifdef _WIN32
    const wchar_t* root = _wgetenv(L"SystemRoot");
    return fs::path(root ? root : L"C:\\Windows") / "System32";
#else
    return {};
#endif
}

// The Microsoft C++ runtime (msvcp140.dll, vcruntime140.dll, ...) next to a Windows game's executable (app-local,
// as Microsoft's redistribution terms allow): players need no Visual C++ Redistributable. Taken from the engine's folder
// (a released engine brings the runtime its libraries were compiled for), else from the Windows folder of this machine,
// where Visual Studio installed it: that one may be older than the engine's compiler, and then the game crashes in
// its first std::mutex. Returns how many files were copied.
int copyMsvcRuntime(const fs::path& binDir, const fs::path& to) {
#ifdef _WIN32
    std::error_code ec;
    const fs::path system = windowsSystemFolder();
    int count = 0;
    for (const char* name : {"msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
                             "msvcp140_codecvt_ids.dll", "vcruntime140.dll", "vcruntime140_1.dll", "vcruntime140_threads.dll", "concrt140.dll"}) {
        fs::path from = binDir / name;
        if (!fs::is_regular_file(from, ec)) from = system / name;
        if (!fs::is_regular_file(from, ec)) continue;
        fs::copy_file(from, to / name, fs::copy_options::overwrite_existing, ec);
        if (!ec) ++count;
    }
    return count;
#else
    (void)binDir;
    (void)to;
    return 0;
#endif
}

// Assets the game needs at run time: everything except model and texture sources (converted to
// .mesh / .tex), scripts (compiled), Slang node libraries (compiled into shaders) and terrain edit
// data (.terrainmasks: generator masks, baked into the terrain). Terrain graphs (.terraingraph) come along: games
// generate terrains from them (TerrainWorld). .meta files come along: they hold the asset ids.
// navMeshes: also the navigation meshes (<map>.navmesh/ folders of package me.navigation); clients that run no
// server and do not ask for them (Project Settings > Navigation > Navigation mesh on clients) do not need them.
// light: also the baked light of the maps (<map>.light/ folders, me.lightbaking); a dedicated server shows nothing.
bool copyContent(const fs::path& project, const fs::path& to, int& files, std::string* error, bool navMeshes = true, bool light = true) {
    const fs::path assets = project / "Assets";
    std::error_code ec;
    // Prefab instances in scenes, cells and prefabs follow their prefabs (also changes the editor did not see, such
    // as a prefab from git): the copies are brought up to date with the prefab files (me/assets/PrefabInstances.h).
    std::unordered_map<AssetId, fs::path> prefabFiles;
    for (auto it = fs::recursive_directory_iterator(assets, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".prefab") continue;
        std::ifstream meta(fs::path(it->path()) += ".meta");
        const nlohmann::json j = nlohmann::json::parse(meta, nullptr, false);
        if (j.is_object() && j.contains("guid") && j["guid"].is_string()) prefabFiles[AssetDatabase::idFromString(j["guid"].get<std::string>())] = it->path();
    }
    ec.clear();
    scene::PrefabLibrary prefabs([&](AssetId id) {
        auto found = prefabFiles.find(id);
        return found == prefabFiles.end() ? fs::path() : found->second;
    });
    for (auto it = fs::recursive_directory_iterator(assets, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        fs::path file = it->path();
        fs::path source = file;
        if (file.extension() == ".meta") source = fs::path(file).replace_extension();  // the meta's asset
        AssetType type = fs::is_directory(source, ec) ? AssetType::Folder : AssetDatabase::typeFromExtension(source);
        const fs::path ext = source.extension();
        if (type == AssetType::Model || type == AssetType::Texture || ext == ".cs" || ext == ".slang" || ext == ".terrainmasks") continue;
        if (!navMeshes || !light) {
            bool left = false;
            for (const fs::path& part : file.lexically_relative(assets)) left |= (!navMeshes && part.extension() == ".navmesh") || (!light && part.extension() == ".light");
            if (left) continue;
        }
        if (file == source && (ext == ".scene" || ext == ".prefab" || ext == ".cell")) {
            nlohmann::json data;
            if (scene::readJson(file, data) && !scene::linkedPrefabs(data).empty()) {
                const scene::PrefabSyncResult r = scene::syncPrefabInstances(data, prefabs.source(), {.partial = ext == ".cell"});
                if (r.changed) {
                    if (!scene::writeJson(to / "Assets" / file.lexically_relative(assets), data, error)) return false;
                    ++files;
                    continue;
                }
            }
        }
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
        case GamePlatform::Web: return 0;  // no native SQLite in the browser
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

// File name of a shared library on a platform ("me.physics" -> me.physics.dll / libme.physics.so).
std::string libraryFile(const std::string& base, GamePlatform platform) {
    switch (platform) {
        case GamePlatform::Windows: return base + ".dll";
        case GamePlatform::MacOS: return "lib" + base + ".dylib";
        default: return "lib" + base + ".so";
    }
}

const char* pluginFolder(GamePlatform platform) {
    switch (platform) {
        case GamePlatform::Windows: return "windows-x64";
        case GamePlatform::MacOS: return "macos-arm64";
        default: return "linux-x64";
    }
}

// The platform as package.json's "platforms" names it.
const char* platformFamily(GamePlatform platform) {
    switch (platform) {
        case GamePlatform::Windows: return "windows";
        case GamePlatform::MacOS: return "macos";
        case GamePlatform::Web: return "web";
        default: return "linux";
    }
}

// Copies a shared library from `dir` (Linux: with its versioned names, libSDL3.so.0, ...).
// Returns the number of files, 0 if there is none.
int copyLibrary(const fs::path& dir, const std::string& base, GamePlatform platform, const fs::path& to, std::string* error) {
    const std::string file = libraryFile(base, platform);
    int count = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string name = pathToUtf8(entry.path().filename());
        // versioned names next to the plain one: libSDL3.so.0 (Linux), libSDL3.0.dylib (macOS)
        const std::string macBase = "lib" + base + ".";
        const bool match = name == file || (platform == GamePlatform::Linux && name.rfind(file + ".", 0) == 0) ||
                           (platform == GamePlatform::MacOS && name.rfind(macBase, 0) == 0 && name.ends_with(".dylib") &&
                            name.find_first_not_of("0123456789.", macBase.size()) == name.size() - 5);
        if (!match || entry.is_directory()) continue;
        if (entry.is_symlink()) {
            fs::create_directories(to, ec);
            fs::copy_symlink(entry.path(), to / entry.path().filename(), ec);
            if (ec) fs::copy_file(entry.path(), to / entry.path().filename(), fs::copy_options::overwrite_existing, ec);
        } else if (!copyFile(entry.path(), to / entry.path().filename(), error)) {
            return -1;
        }
        ++count;
    }
    return count;
}

// The native libraries and C# assemblies of the game's packages for one side (server / client).
bool copyPackages(const GameBuildInput& in, const fs::path& binDir, const std::vector<std::string>& enabled, uint32_t context,
                  const fs::path& to, const std::function<void(const std::string&)>& log, std::string* error) {
    if (copyLibrary(binDir, "me.core", in.platform, to, error) < 1) {
        if (error && error->empty()) *error = "the engine core (" + libraryFile("me.core", in.platform) + ") is not in " + pathToUtf8(binDir);
        return false;
    }
    int libraries = 0, assemblies = 0;
    std::error_code ec;
    for (const std::string& id : enabled) {
        const PackageManifest* m = PackageCatalog::instance().find(id);
        if (!m || !(m->contexts & context)) continue;
        if (m->nativeRuntime) {
            const std::string file = libraryFile(m->runtimeLibrary(), in.platform);
            fs::path from = binDir / file;
            if (m->source == PackageSource::Project) {
                // built by the editor (this platform) or shipped prebuilt (Plugins/<platform>)
                from = m->folder / "Plugins" / pluginFolder(in.platform) / file;
                if (!fs::exists(from, ec) && in.platform == hostPlatform()) from = PackageCatalog::instance().findLibrary(*m, m->runtimeLibrary());
            }
            if (!fs::exists(from, ec)) {
                if (error) *error = "package " + id + ": " + file + " not found (" + pathToUtf8(from) + ")";
                return false;
            }
            if (!copyFile(from, to / file, error)) return false;
            ++libraries;
        }
        for (const std::string& lib : m->libraries) {
            const int n = copyLibrary(binDir, lib, in.platform, to, error);
            if (n < 0) return false;
            if (n == 0) log("build:   warning: " + libraryFile(lib, in.platform) + " (needed by " + id + ") not found in " + pathToUtf8(binDir));
        }
        // a graphics card vendor's libraries (DLSS, FSR, XeSS), with their licenses: Vendor/<id> next to the game
        if (!m->vendorFiles.empty() && m->vendorFiles.runsOn(platformFamily(in.platform))) {
            const std::vector<std::string> files = m->vendorFiles.fileNames();
            const fs::path folder = findVendorFiles(id, m->vendorFiles.version, files);
            if (folder.empty()) {
                log("build:   warning: " + m->displayName + " is not in the build: its files are not on this computer (Package Manager > " + m->displayName +
                    " > Vendor files)");
            } else {
                for (const std::string& name : files)
                    if (!copyFile(folder / pathFromUtf8(name), to / "Vendor" / pathFromUtf8(id) / pathFromUtf8(name), error)) return false;
            }
        }
        // Vulkan on macOS: MoltenVK next to the game (players need no Vulkan SDK)
        if (id == "me.graphics" && in.platform == GamePlatform::MacOS && copyLibrary(binDir, "MoltenVK", in.platform, to, error) < 1) {
            if (error && error->empty()) *error = "libMoltenVK.dylib (Vulkan on macOS) is not in " + pathToUtf8(binDir);
            return false;
        }
        for (const std::string& name : m->managed) {
            fs::path from = in.engineManagedDir / (name + ".dll");
            if (m->source == PackageSource::Project) from = m->folder / "Plugins" / "Managed" / (name + ".dll");
            if (!fs::exists(from, ec)) {
                if (error) *error = "package " + id + ": C# assembly " + name + ".dll not found (" + pathToUtf8(from) + ")";
                return false;
            }
            if (copyAssembly(from.parent_path(), name, to / "Managed", error) < 0) return false;
            ++assemblies;
        }
    }
    log("build:   core + " + std::to_string(libraries) + " package libraries, " + std::to_string(assemblies) + " package C# assemblies");
    return true;
}

}  // namespace

// ---------------------------------------------------------------- platforms

const std::vector<PlatformInfo>& gamePlatforms() {
    static const std::vector<PlatformInfo> list = {
        {GamePlatform::Windows, "Windows", "Windows", ".exe"},
        {GamePlatform::Linux, "Linux", "Linux", ""},
        {GamePlatform::MacOS, "macOS", "macOS", ""},
        {GamePlatform::Web, "Web", "Web", ""},
    };
    return list;
}

const PlatformInfo& platformInfo(GamePlatform platform) {
    for (const PlatformInfo& p : gamePlatforms())
        if (p.id == platform) return p;
    return gamePlatforms().front();
}

int hostPlatformIndex() {
    const auto& list = gamePlatforms();
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].id == hostPlatform()) return static_cast<int>(i);
    return 0;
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

// A command line run with the emsdk's environment (EMSDK, EMSDK_NODE, emcc in PATH), as emsdk_env sets it.
std::string withEmsdk(const fs::path& emsdk, const std::string& command) {
#ifdef _WIN32
    return "cmd.exe /d /s /c \"call " + quoted(emsdk / "emsdk_env.bat") + " >nul 2>nul && " + command + "\"";
#else
    return "bash -c '. " + quoted(emsdk / "emsdk_env.sh") + " >/dev/null 2>&1 && " + command + "'";
#endif
}

// Web: the .NET SDK, and when the engine's sources have no engine for the browser yet, also what builds it: Emscripten
// (emsdk) and the wasm-tools workload.
ToolchainStatus checkWebToolchain(const fs::path& engineDir) {
    ToolchainStatus s;
    s.checked = true;
    std::error_code ec;
    std::string out;
    if (GitClient::exec("dotnet --version", out) != 0 || std::atoi(out.c_str()) < kDotNetSdkMajor) {
        s.summary = "the .NET 11 SDK not found";
        s.help = "Web builds need the .NET 11 SDK. Then press Check again.";
        return s;
    }
    if (webEngine(engineDir, false).ready()) {
        s.available = true;
        s.summary = ".NET 11 and the engine for the browser. The first web build downloads .NET for browsers (about 30 MB).";
    }
    if (!installedEngineDir().empty()) {
        if (!s.available) {
            s.summary = "this copy of the engine has no engine for the browser (the folder web)";
            s.help = "Install the engine again: releases have it.";
        }
        return s;
    }
    // the sources: also wanted for the build with threads, which may not be there yet
    const char* emsdk = std::getenv("EMSDK");
    const bool emscripten = emsdk && *emsdk && fs::exists(pathFromUtf8(emsdk) / "upstream" / "emscripten" / "emcc.py", ec);
    if (emscripten) s.emsdk = pathFromUtf8(emsdk);
    if (s.available) return s;
    const char* help =
        "The engine's sources build the engine for the browser once. That needs emsdk with Emscripten 6.0.2 (emsdk install 6.0.2 && emsdk activate "
        "6.0.2, then set EMSDK to the emsdk folder) and .NET's WebAssembly tools (dotnet workload install wasm-tools). Then press Check again. "
        "An engine installed from a release needs neither.";
    if (!emscripten) {
        s.summary = "Emscripten not found (the EMSDK variable)";
        s.help = help;
        return s;
    }
    std::string emVersion;
    if (std::ifstream file(s.emsdk / "upstream" / "emscripten" / "emscripten-version.txt"); file) std::getline(file, emVersion);
    emVersion.erase(std::remove(emVersion.begin(), emVersion.end(), '"'), emVersion.end());
    out.clear();
    if (GitClient::exec("dotnet workload list", out) != 0 || out.find("wasm-tools") == std::string::npos) {
        s.summary = "Emscripten " + emVersion + "; .NET without the wasm-tools workload";
        s.help = help;
        return s;
    }
    s.available = true;
    s.summary = "Emscripten " + emVersion + ", .NET 11 (wasm-tools): the first web build also builds the engine for the browser";
    if (emVersion.rfind("6.0.2", 0) != 0) s.summary += "; the engine is tested with Emscripten 6.0.2";
    return s;
}

}  // namespace

bool WebEngine::ready() const {
    std::error_code ec;
    return fs::exists(module / "dotnet.native.wasm", ec) && fs::exists(module / "MeWebModule.props", ec);
}

WebEngine webEngine(const fs::path& engineDir, bool threads) {
    const WebEngine released{threads ? engineDir / "web" / "threads" : engineDir / "web", engineDir / "web" / "shaders"};
    if (released.ready()) return released;
    return {engineDir / "build" / (threads ? "web-threads" : "web") / "module", engineDir / "build" / "web" / "shaders"};
}

ToolchainStatus checkToolchain(GamePlatform platform, const fs::path& engineDir) {
    ToolchainStatus s;
    s.checked = true;
    if (platform == hostPlatform()) {
        s.available = true;
        s.summary = "This machine (the editor's own engine build)";
        return s;
    }
    if (platform == GamePlatform::Web) return checkWebToolchain(engineDir);
    if (platform == GamePlatform::MacOS) {
        s.summary = "Only on a Mac";
        s.help = "macOS games are built by the editor running on a Mac (Apple's tools do not run on other systems).";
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
    out.folder = base;
    if (platform == GamePlatform::Web) {  // a site; the server of a multiplayer game is a Windows or Linux build
        out.clientExe = base / pathFromUtf8(project.name) / "index.html";
        return out;
    }
    if (project.settings.player.hasDedicatedServer())
        out.serverExe = base / pathFromUtf8(project.name + "Server") / pathFromUtf8(project.name + "Server" + info.exeSuffix);
    out.clientExe = base / pathFromUtf8(project.name) / pathFromUtf8(project.name + info.exeSuffix);
    return out;
}

bool clientContainsServerCode(const Project& project) { return project.settings.player.hasLocalServer(); }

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

// Web: makes the engine for the browser from the engine's sources when it is not there yet: build.bat web /
// ./build.sh web, with threads web-threads (it takes a while, once per engine version).
bool buildEngineForWeb(const GameBuildInput& in, bool threads, const std::function<void(const std::string&)>& log, std::string* error) {
    std::error_code ec;
    if (webEngine(in.engineDir, threads).ready()) return true;
    const std::string target = threads ? "web-threads" : "web";
#ifdef _WIN32
    const fs::path script = in.engineDir / "build.bat";
    const std::string command = "cd /d " + quoted(in.engineDir) + " && build.bat " + target;
#else
    const fs::path script = in.engineDir / "build.sh";
    const std::string command = "cd " + quoted(in.engineDir) + " && ./build.sh " + target;
#endif
    const std::string missing = pathToUtf8(webEngine(in.engineDir, threads).module / "dotnet.native.wasm");
    if (!fs::exists(script, ec)) {
        if (error) *error = "this copy of the engine has no engine for the browser (" + missing + "): install the engine again";
        return false;
    }
    if (in.toolchain.emsdk.empty()) {
        if (error) *error = "the engine for the browser is not built (" + missing + "): build it with " + pathToUtf8(script.filename()) + " " + target + " (needs Emscripten: EMSDK)";
        return false;
    }
    log("build: the engine for the browser (" + pathToUtf8(script.filename()) + " " + target + "; once per engine version)");
    const int rc = runCaptured(withEmsdk(in.toolchain.emsdk, command), [&](std::string_view line) {
        if (!line.empty()) log("[web] " + std::string(line));
    });
    if (rc != 0 || !webEngine(in.engineDir, threads).ready()) {
        if (error) *error = "the engine's web build failed (see the console)";
        return false;
    }
    return true;
}

// Web: the game's client folder (gameDir) made into a site: templates/web published with dotnet (the page, the engine's
// module and the game's C#). Returns its wwwroot.
bool publishWebProject(const GameBuildInput& in, bool threads, const fs::path& gameDir, fs::path& wwwroot, const std::function<void(const std::string&)>& log,
                    std::string* error) {
    std::error_code ec;
    const fs::path work = in.project.libraryDir() / "WebBuild";
    const fs::path project = work / (threads ? "project-threads" : "project"), publish = work / (threads ? "publish-threads" : "publish");
    const fs::path templ = in.engineDir / "templates" / "web";
    if (!fs::exists(templ / "Game.Web.csproj", ec)) {
        if (error) *error = "the web project template is missing (" + pathToUtf8(templ) + ")";
        return false;
    }
    // the template over the last build's copy: obj/ stays, so what did not change is not made again
    fs::create_directories(project, ec);
    fs::copy(templ, project, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (error) *error = "cannot copy " + pathToUtf8(templ) + ": " + ec.message();
        return false;
    }
    fs::remove_all(publish, ec);
    const std::string command = "dotnet publish " + quoted(project / "Game.Web.csproj") + " -c Release -nologo -o " + quoted(publish) +
                                " -p:MeGame=" + quoted(gameDir) + " -p:MeEngineWeb=" + quoted(webEngine(in.engineDir, threads).module) + (threads ? " -p:MeThreads=true" : "");
    log(std::string("build: the page with the engine and the game's C#") + (threads ? ", with threads" : "") + " (dotnet publish; the first time it downloads .NET for browsers)");
    const int rc = runCaptured(command, [&](std::string_view line) {
        if (line.find("error") != std::string_view::npos || line.find("warning") != std::string_view::npos) log("[web] " + std::string(line));
    });
    if (rc != 0 || !fs::exists(publish / "wwwroot" / "index.html", ec)) {
        if (error) *error = "the web project did not build (dotnet publish " + std::to_string(rc) + ", see the console)";
        return false;
    }
    wwwroot = publish / "wwwroot";
    return true;
}

// The game's site: the published page, with the build with threads beside it when the project wants one
// (threads/_framework; main.js takes it on pages that may use threads).
// icon: the game's (Player > Icon), empty: none.
bool publishWebGame(const GameBuildInput& in, const fs::path& gameDir, const fs::path& site, const IconPicture& icon,
                    const std::function<void(const std::string&)>& log, std::string* error) {
    std::error_code ec;
    const bool threads = in.project.settings.player.webThreads;
    fs::path page, threaded;
    if (!publishWebProject(in, false, gameDir, page, log, error)) return false;
    if (threads && !publishWebProject(in, true, gameDir, threaded, log, error)) return false;
    fs::create_directories(site, ec);
    fs::remove_all(site / "threads", ec);
    fs::remove(site / "_headers", ec);
    fs::copy(page, site, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (!ec && threads) {
        fs::create_directories(site / "threads", ec);
        fs::copy(threaded / "_framework", site / "threads" / "_framework", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        // Netlify and Cloudflare Pages read the headers from this file; other servers need them in their configuration
        std::ofstream(site / "_headers", std::ios::binary) << "/*\n  Cross-Origin-Opener-Policy: same-origin\n  Cross-Origin-Embedder-Policy: require-corp\n";
    }
    if (ec) {
        if (error) *error = "cannot copy the site to " + pathToUtf8(site) + ": " + ec.message();
        return false;
    }
    // the page's title
    std::string html;
    if (std::ifstream file(site / "index.html", std::ios::binary); file) html.assign(std::istreambuf_iterator<char>(file), {});
    const std::string& product = in.project.settings.player.productName.empty() ? in.project.name : in.project.settings.player.productName;
    std::string escaped;
    for (char c : product) escaped += c == '<' ? std::string("&lt;") : c == '&' ? std::string("&amp;") : std::string(1, c);
    for (size_t at; (at = html.find("{{PRODUCT_NAME}}")) != std::string::npos;) html.replace(at, 16, escaped);
    if (std::string why; icon.size > 0 && !writeIconPng(scaledIcon(icon, kGameIconFullSize), site / kGameIconFile, &why)) {
        log("build:   warning: the page has no icon: " + why);
    } else if (const size_t head = html.find("</head>"); icon.size > 0 && head != std::string::npos) {
        html.insert(head, std::format("  <link rel=\"icon\" type=\"image/png\" href=\"{0}\">\n  <link rel=\"apple-touch-icon\" href=\"{0}\">\n", kGameIconFile));
    }
    std::ofstream(site / "index.html", std::ios::binary) << html;
    uint64_t bytes = 0;
    for (auto it = fs::recursive_directory_iterator(site, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) bytes += it->file_size(ec);
    log(std::format("build:   site: {:.1f} MB (serve the folder over HTTP; the page needs a browser with WebGPU)", static_cast<double>(bytes) / (1024.0 * 1024.0)));
    return true;
}

}  // namespace

bool buildGame(const GameBuildInput& in, GameBuildOutput& out, const std::function<void(const std::string&)>& log,
               std::string* error) {
    const Project& p = in.project;
    const PlatformInfo& platform = platformInfo(in.platform);
    const std::string kExe = platform.exeSuffix;
    out = gameBuildPaths(p, in.outputDir, in.platform);
    // Web: a site; its client folder is assembled in the Library and linked with the engine at the end
    const bool web = in.platform == GamePlatform::Web;
    // Player > Game type: a dedicated server folder, a local server in the client, or both.
    const bool dedicated = p.settings.player.hasDedicatedServer() && !web;
    const bool localServer = p.settings.player.hasLocalServer();
    const fs::path serverDir = out.serverExe.parent_path();  // empty without a dedicated server
    const fs::path clientDir = web ? p.libraryDir() / "WebBuild" / "game" : out.clientExe.parent_path();
    const fs::path scripts = p.managedDir();
    std::error_code ec;
    if (in.serverOnly && web) {
        if (error) *error = "a web build has no server: build the dedicated server for Windows or Linux";
        return false;
    }
    if (in.serverOnly && !dedicated) {
        if (error) *error = "a singleplayer game has no dedicated server (Project Settings > Player > Game type)";
        return false;
    }

    if (!fs::exists(scripts / "Game.Shared.dll", ec)) {
        if (error) *error = "scripts are not built (Library/Managed/Game.Shared.dll missing)";
        return false;
    }
    if (in.startScene.empty() || !fs::exists(p.root / pathFromUtf8(in.startScene), ec)) {
        if (error) *error = "the project has no default map with a scene (Project Settings > Maps, or File > Set as Startup Scene)";
        return false;
    }
    // Native executables: the editor's own for its platform, a separate engine build otherwise.
    fs::path binDir = in.runtimeBinDir;
    if (in.platform != hostPlatform()) {
        if (!in.toolchain.available) {
            if (error) *error = platform.name + std::string(" builds are not available on this machine: ") + in.toolchain.summary;
            return false;
        }
        if (web) {
            if (!buildEngineForWeb(in, false, log, error)) return false;
            if (p.settings.player.webThreads && !buildEngineForWeb(in, true, log, error)) return false;
        } else if (!buildRuntimesInWsl(in, binDir, log, error)) {
            return false;
        }
    }
#if defined(_WIN32) && defined(_DEBUG)
    // A Debug editor's own executables need Visual Studio's debug runtime (MSVCP140D.dll, ucrtbased.dll), which
    // players do not have and may not be given: a Release build of the engine goes into the game instead (E24).
    bool debugRuntime = in.platform == hostPlatform();
    if (debugRuntime) {
        const fs::path release = in.engineDir / "build" / "Release" / "bin";
        if (fs::exists(release / ("GameClient" + kExe), ec) && fs::exists(release / libraryFile("me.core", in.platform), ec)) {
            if (fs::last_write_time(release / libraryFile("me.core", in.platform), ec) <
                fs::last_write_time(binDir / libraryFile("me.core", in.platform), ec))
                log("build: warning: the engine's Release build is older than this editor (build.bat release brings it up to date)");
            log("build: engine executables and libraries from " + pathToUtf8(release) + " (this editor is a Debug build)");
            binDir = release;
            debugRuntime = false;
        } else {
            log("build: warning: this editor is a Debug build and there is no Release build of the engine (build.bat release): "
                "the game needs MSVCP140D.dll and runs only on machines with Visual Studio");
        }
    }
#else
    const bool debugRuntime = false;
#endif
    const fs::path serverBin = binDir / ("GameServer" + kExe);
    const fs::path clientBin = binDir / ("GameClient" + kExe);
    if (!web && ((dedicated && !fs::exists(serverBin, ec)) || (!in.serverOnly && !fs::exists(clientBin, ec)))) {
        if (error) *error = "GameServer/GameClient not found in " + pathToUtf8(binDir) + ": build the engine";
        return false;
    }
    if (localServer && !in.serverOnly && !fs::exists(scripts / "Game.Server.dll", ec)) {
        if (error) *error = "scripts are not built (Library/Managed/Game.Server.dll missing)";
        return false;
    }

    // Fresh folders: no files from older builds (removed assets, renamed scripts). A singleplayer
    // build also removes the server folder an earlier multiplayer build left.
    std::vector<fs::path> dirs;
    if (dedicated) dirs.push_back(serverDir);
    if (!in.serverOnly) dirs.push_back(clientDir);
    if (!dedicated && !web) fs::remove_all(out.folder / pathFromUtf8(p.name + "Server"), ec);
    if (web) {
        dirs.push_back(out.clientExe.parent_path());  // the site
        if (p.settings.player.hasDedicatedServer()) {
            log("build: Web: the browser client of a multiplayer game; its server is a Windows or Linux build (players connect over WebSocket)");
            if (!p.settings.get<NetworkSettings>().webSocket.enabled)
                log("build: warning: the server does not listen for browsers: turn on Project Settings > Network > WebSocket (or start it "
                    "with --websocket-port)");
        }
    }
    // client.json / server.json (the server to join, where to listen) may have been edited by hand: kept, and so is
    // the server's identity key (clients may have been given its public key)
    std::map<fs::path, std::string> kept;
    for (const fs::path& dir : dirs)
        for (const char* name : {kClientConnectionFile, kServerListenFile, kServerKeyFile, kServerPublicKeyFile})
            if (std::ifstream file(dir / name); file) kept[dir / name] = std::string(std::istreambuf_iterator<char>(file), {});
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
    config.startupScene = p.startupScene;  // projects from before maps (no Maps section): their default map
    config.engineVersion = kEngineVersion;
    config.settings = p.settings;  // network, physics, enabled modules, ...
    // a browser draws with WebGPU and nothing else: its package is part of every web build, whatever the project enabled
    if (web) config.settings.packages.enabled["me.graphics.webgpu"] = true;

    struct Side {
        const char* label;
        fs::path dir;
        fs::path exe;
        fs::path bin;
        const char* scripts;
    } sides[] = {{"server", serverDir, out.serverExe, serverBin, "Game.Server."}, {"client", clientDir, out.clientExe, clientBin, "Game.Client."}};

    const std::vector<std::string> modules = resolveEnabledPackages(PackageCatalog::instance(), config.settings);
    const bool database = std::find(modules.begin(), modules.end(), "me.database") != modules.end();
    // game.json lists the packages (their manifests): the build loads them from its own folder
    for (const std::string& id : modules)
        if (const PackageManifest* m = PackageCatalog::instance().find(id)) {
            PackageManifest copy = *m;
            copy.folder.clear();
            config.packages.push_back(std::move(copy));
        }

    // the game's icon: a build without it (its file is gone, or is no picture) still works, with the system's icon
    IconPicture icon;
    if (p.settings.player.icon) {
        std::string why = "its file is not in Assets";
        if (in.icon.empty() || !readIcon(in.icon, icon, &why)) {
            icon = {};
            log("build: warning: the game has no icon (Project Settings > Player > Icon): " + why);
        } else {
            log("build: icon " + pathToUtf8(in.icon.filename()));
            if (icon.size < kGameIconFullSize)
                log(std::format("build: warning: the icon has {0} x {0} pixels and looks coarse where the system shows it large: {1} x {1} or more is best", icon.size,
                                kGameIconFullSize));
        }
    }

    if (!in.serverOnly && !p.settings.player.startScreen.engineLogo)
        log("build: the start screen with the engine's logo is off (Project Settings > Player > Start screen): the engine's license wants the logo in the game's main menu then");

    for (const Side& side : sides) {
        const bool client = std::string_view(side.label) == "client";
        if (in.serverOnly && client) continue;
        if (!client && !dedicated) continue;
        // A client with a local server runs the server's code too (and so does what the server needs).
        const bool runsServer = !client || localServer;
        log(std::string("build: ") + side.label + " -> " + pathToUtf8(side.dir));
        if (client && localServer) log("build:   with a local server: the server's code (Game.Server.dll) goes to the players");
        if (!web && !copyFile(side.bin, side.exe, error)) return false;
        if (icon.size > 0 && !web) {
            // Windows: in the executable, where its window takes it from too; elsewhere the client loads icon.png for the window
            std::string why;
            bool ok = in.platform != hostPlatform() || setExecutableIcon(side.exe, icon, &why);
            if (client && in.platform != GamePlatform::Windows)
                ok = writeIconPng(scaledIcon(icon, in.platform == GamePlatform::MacOS ? 1024 : kGameIconFullSize), side.dir / kGameIconFile, &why) && ok;
            if (!ok) log("build:   warning: the icon is not set: " + why);
        }
        if (in.platform == hostPlatform()) {  // the editor's own runtime fits only its platform
            if (in.platform == GamePlatform::Windows && !debugRuntime) {
                const int crt = copyMsvcRuntime(binDir, side.dir);
                if (crt > 0) log("build:   Microsoft C++ runtime (" + std::to_string(crt) + " files): players need no Visual C++ Redistributable");
                else log("build:   warning: Microsoft C++ runtime not found: players need the Visual C++ Redistributable (x64)");
            }
            std::string runtimeError;
            const std::string version = copyDotnetRuntime(side.dir, &runtimeError);
            if (!version.empty()) log("build:   .NET runtime " + version + " (dotnet/): players need no .NET installed");
            else log("build:   warning: no .NET runtime to carry along" + (runtimeError.empty() ? std::string() : ": " + runtimeError) +
                     ": the game starts only where .NET 11 or newer is installed");
        } else if (!web) {
            log(std::string("build:   warning: a ") + platform.name + " build made on another system brings no .NET: the game starts only where .NET 11 or newer is installed");
        }
        const fs::path managed = side.dir / "Managed";
        if (copyMatching(in.engineManagedDir, "Engine.Managed.", managed, error) < 1) {
            if (error && error->empty()) *error = "Engine.Managed not found in " + pathToUtf8(in.engineManagedDir);
            return false;
        }
        const uint32_t context = client ? (localServer ? kContextServer | kContextClient : kContextClient) : kContextServer;
        if (web) {  // the native part is linked into the page: only the packages' C#, also of those that do nothing in a
                    // browser (me.steam), because the game's code may name their types
            int assemblies = 0;
            for (const std::string& id : modules) {
                const PackageManifest* m = PackageCatalog::instance().find(id);
                if (!m || !(m->contexts & context)) continue;
                for (const std::string& name : m->managed) {
                    const int n = copyAssembly(m->source == PackageSource::Project ? m->folder / "Plugins" / "Managed" : in.engineManagedDir, name, managed, error);
                    if (n < 0) return false;
                    assemblies += n > 0;
                }
            }
            log("build:   " + std::to_string(assemblies) + " package C# assemblies");
        } else if (!copyPackages(in, binDir, modules, context, side.dir, log, error)) {
            return false;
        }
        if (copyMatching(scripts, "Game.Shared.", managed, error) < 0) return false;
        if (copyMatching(scripts, side.scripts, managed, error) < 0) return false;
        if (client && localServer && copyMatching(scripts, "Game.Server.", managed, error) < 1) {
            if (error && error->empty()) *error = "Game.Server.dll not found in " + pathToUtf8(scripts);
            return false;
        }
        if (database && runsServer && web) log("build:   warning: no database drivers in a browser (the local server's Db cannot open a database)");
        if (database && runsServer && !web) {  // clients of multiplayer games never get database drivers
            int drivers = copyDatabaseDrivers(in.engineManagedDir / "Database", managed / "Database", in.platform, error);
            if (drivers < 0) return false;
            if (drivers == 0) {
                if (error) *error = "database drivers not found in " + pathToUtf8(in.engineManagedDir / "Database") + ": build the engine (build.bat)";
                return false;
            }
            log("build:   database drivers (" + std::to_string(drivers) + " files)");
        }
        int files = 0;
        // navigation meshes: the server; a client only with "Navigation mesh on clients" (package me.navigation)
        const nlohmann::json* navigation = p.settings.findSection("Navigation");
        const bool clientNavMesh = navigation && navigation->contains("runtime") && (*navigation)["runtime"].value("clientNavMesh", false);
        if (!copyContent(p.root, side.dir / "Content", files, error, runsServer || clientNavMesh, client)) return false;
        // what packages own of the content (me.audio: the Audio/ folder of the client, sounds compressed)
        if (in.packageContent && !in.packageContent(side.dir / "Content", client, runsServer, files, error)) return false;
        // animation clips: the server reads their metadata (lengths) too, clients the keys; skeletons: clients pose
        // models, the server poses bones on demand (hit capsules); collision meshes (Mesh colliders) and terrain
        // height fields (.hcol): both simulate them
        for (const auto& entry : fs::directory_iterator(p.libraryDir() / "Imported", ec)) {
            const fs::path ext = entry.path().extension();
            if (ext != ".anim" && ext != ".skel" && ext != ".col" && ext != ".hcol" && ext != ".action" && ext != ".softbody")
                continue;  // .action: package me.actions, .softbody: package me.softbody
            if (!copyFile(entry.path(), side.dir / "Content" / "Library" / "Imported" / entry.path().filename(), error)) return false;
            ++files;
        }
        // Package me.auth decides per side: the client's settings lose the server's secrets (API keys,
        // the session key), and providers may need files next to the game (the Steam library).
        GameConfig sideConfig = config;
        if (in.packageRequest && std::find(modules.begin(), modules.end(), "me.auth") != modules.end()) {
            const nlohmann::json answer = nlohmann::json::parse(
                in.packageRequest("me.auth", nlohmann::json{{"op", "build.side"}, {"side", side.label}, {"platform", platformInfo(in.platform).folder}}.dump()),
                nullptr, false);
            if (!answer.is_object() || !answer.value("ok", false)) {
                if (error) *error = "sign-in (me.auth): " + (answer.is_object() ? answer.value("error", std::string("no answer")) : std::string("no answer"));
                return false;
            }
            if (answer.contains("auth")) sideConfig.settings.section("Auth") = answer["auth"];
            for (const nlohmann::json& f : answer.value("files", nlohmann::json::array())) {
                if (!copyFile(pathFromUtf8(f.value("from", std::string())), side.dir / pathFromUtf8(f.value("to", std::string())), error)) return false;
                log("build:   " + f.value("to", std::string()) + " (" + f.value("why", std::string("sign-in")) + ")");
            }
        }
        // Other packages may do the same (HandleRequest in C#, op "build.side"): files beside the game (me.steam: Steam's
        // library), their settings as this side gets them, warnings. An answer without "build.side": not about a build.
        if (in.packageRequest) {
            for (const std::string& id : modules) {
                const PackageManifest* m = PackageCatalog::instance().find(id);
                if (id == "me.auth" || !m || m->managed.empty() || !m->runsOn(platformFamily(in.platform))) continue;
                const nlohmann::json answer = nlohmann::json::parse(
                    in.packageRequest(id, nlohmann::json{{"op", "build.side"}, {"side", side.label}, {"platform", platformInfo(in.platform).folder}}.dump()),
                    nullptr, false);
                if (!answer.is_object() || !answer.contains("build.side")) continue;
                if (!answer.value("ok", true)) {
                    if (error) *error = m->displayName + ": " + answer.value("error", std::string("no answer"));
                    return false;
                }
                if (answer.contains("sections") && answer["sections"].is_object())
                    for (const auto& [name, section] : answer["sections"].items()) sideConfig.settings.section(name) = section;
                for (const nlohmann::json& f : answer.value("files", nlohmann::json::array())) {
                    const fs::path to = pathFromUtf8(f.value("to", std::string()));
                    if (!copyFile(pathFromUtf8(f.value("from", std::string())), side.dir / to, error)) return false;
                    log("build:   " + pathToUtf8(to) + " (" + f.value("why", m->displayName) + ")");
                }
                for (const nlohmann::json& w : answer.value("warnings", nlohmann::json::array()))
                    if (w.is_string()) log("build:   warning: " + w.get<std::string>());
            }
        }
        // Settings pages of the game's C# editor code (ProjectSettingsPage): the client's copy of their sections without
        // the keys a page marks as server-only.
        if (in.packageRequest && client && !localServer) {  // a client with a local server runs the server's code too
            const nlohmann::json answer =
                nlohmann::json::parse(in.packageRequest("me.editor.ui", nlohmann::json{{"op", "build.side"}, {"side", side.label}}.dump()), nullptr, false);
            if (answer.is_object() && answer.value("ok", false) && answer.contains("sections") && answer["sections"].is_object())
                for (const auto& [name, section] : answer["sections"].items()) {
                    sideConfig.settings.section(name) = section;
                    log("build:   settings " + name + ": server-only keys left out of the client");
                }
        }
        if (!sideConfig.save(side.dir / "game.json", error)) return false;
        // the server address (client) and the listening port (server), for people to edit: see NetworkSettings.h
        if (p.settings.player.hasDedicatedServer()) {  // (a web client of a multiplayer game too: no server folder of its own)
            const fs::path file = side.dir / (client ? kClientConnectionFile : kServerListenFile);
            std::string text;
            if (auto it = kept.find(file); it != kept.end()) {
                text = it->second;
            } else {
                const uint16_t port = p.settings.get<NetworkSettings>().port;
                text = (client ? clientConnectionJson({"127.0.0.1", port}) : serverListenJson({port, ""})).dump(2) + "\n";
            }
            if (std::ofstream stream(file); !(stream << text)) {
                if (error) *error = "cannot write " + pathToUtf8(file);
                return false;
            }
            log(std::string("build:   ") + (client ? kClientConnectionFile : kServerListenFile) + (kept.count(file) ? " (kept)" : ""));
        }
        for (const char* name : {kServerKeyFile, kServerPublicKeyFile})  // the server's identity, from an earlier start
            if (auto it = kept.find(side.dir / name); it != kept.end()) {
                std::ofstream(side.dir / name, std::ios::binary) << it->second;
                log(std::string("build:   ") + name + " (kept)");
            }
        log("build:   " + std::to_string(files) + " content files");
        // a library one of them needs and nobody copied: the game would run here and not start for the players
        if (in.platform == GamePlatform::Windows && in.platform == hostPlatform()) {
            std::vector<fs::path> sources{binDir};
            for (const std::string& id : modules)
                if (const PackageManifest* m = PackageCatalog::instance().find(id); m && m->source == PackageSource::Project)
                    sources.push_back(m->folder / "Plugins" / pluginFolder(in.platform));
            for (const std::string& lib : completeLibraries(side.dir, sources, windowsSystemFolder(), [&](const std::string& line) { log("build:   " + line); }))
                log("build:   warning: " + lib + " is not in the build and not a part of Windows: the game does not start on other computers without it");
        }
        // debug symbols of the engine's executable and libraries in this side: not for players, beside the build
        // (Symbols/<side>/), so a crash report (Crashes/crash-*.dmp) of exactly this build can be read later
        if (in.platform == hostPlatform() && in.platform == GamePlatform::Windows) {
            const fs::path symbols = out.folder / "Symbols" / side.dir.filename();
            fs::remove_all(symbols, ec);
            int pdbs = 0;
            const fs::path exePdb = fs::path(side.bin).replace_extension(".pdb");  // GameClient.pdb: the name the exe asks for
            if (fs::is_regular_file(exePdb, ec) && copyFile(exePdb, symbols / exePdb.filename(), nullptr)) ++pdbs;
            for (const auto& entry : fs::directory_iterator(side.dir, ec)) {
                if (entry.path().extension() != ".dll") continue;
                const fs::path pdb = binDir / fs::path(entry.path().filename()).replace_extension(".pdb");
                if (fs::is_regular_file(pdb, ec) && copyFile(pdb, symbols / pdb.filename(), nullptr)) ++pdbs;
            }
            if (pdbs > 0) log("build:   " + std::to_string(pdbs) + " debug symbol files -> " + pathToUtf8(symbols) + " (keep them, do not ship them)");
        }
    }

    // last: the finished content of every side into packages (Player > Pack content)
    const auto packSides = [&] {
        if (!p.settings.player.packContent) return true;
        for (const fs::path& dir : dirs) {
            if (web && dir != clientDir) continue;  // (the site, still empty)
            log("build: packing the content of " + pathToUtf8(dir.filename()));
            // (a web game's players download it: what only one map needs comes with that map)
            if (!packGameContent(dir, {.level = p.settings.player.contentCompression, .perMap = web}, log, error)) return false;
        }
        return true;
    };
    if (in.serverOnly) return packSides();
    // Client only: converted meshes, textures, compiled shader graphs and visual effects (.vfxc, package me.vfx), and
    // the engine's shaders.
    int meshes = 0, textures = 0, materials = 0, effects = 0;
    for (const auto& entry : fs::directory_iterator(p.libraryDir() / "Imported", ec)) {
        const fs::path ext = entry.path().extension();
        if (ext == ".vfxc") {
            if (!copyFile(entry.path(), clientDir / "Content" / "Library" / "Imported" / entry.path().filename(), error)) return false;
            ++effects;
            continue;
        }
        if (ext != ".mesh" && ext != ".tex" && ext != ".shader") continue;
        if (!copyFile(entry.path(), clientDir / "Content" / "Library" / "Imported" / entry.path().filename(), error)) return false;
        ++(ext == ".mesh" ? meshes : ext == ".tex" ? textures : materials);
    }
    // engine shaders: SPIR-V (Vulkan, both tiers), and WGSL when the game has the WebGPU backend (me.graphics.webgpu)
    // (Web: only WGSL, from the engine for the browser; an installed engine has those of its desktop games there too)
    const bool webgpu = std::find(modules.begin(), modules.end(), "me.graphics.webgpu") != modules.end();
    const fs::path webShaders = webEngine(in.engineDir, false).shaders;
    int shaders = 0;
    auto copyShaders = [&](const fs::path& folder, const char* extension) {  // how many; -1: failed
        int copied = 0;
        for (const auto& entry : fs::directory_iterator(folder, ec)) {
            if (entry.path().extension() != extension) continue;
            if (!copyFile(entry.path(), clientDir / "shaders" / entry.path().filename(), error)) return -1;
            ++copied;
        }
        shaders += copied;
        return copied;
    };
    if (!web && copyShaders(in.shaderDir, ".spv") < 0) return false;
    if (web || webgpu) {
        int wgsl = web ? 0 : copyShaders(in.shaderDir, ".wgsl");
        if (wgsl == 0) wgsl = copyShaders(webShaders, ".wgsl");
        if (wgsl < 0) return false;
        if (wgsl == 0 && !web) log("build:   warning: no shaders for WebGPU (" + pathToUtf8(in.shaderDir) + "): the game draws with Vulkan only");
    }
    if (shaders == 0) {
        if (error) *error = "no compiled shaders in " + pathToUtf8(web ? webShaders : in.shaderDir);
        return false;
    }
    log("build:   " + std::to_string(meshes) + " meshes, " + std::to_string(textures) + " textures, " + std::to_string(materials) +
        " shader graphs, " + std::to_string(effects) + " visual effects, " + std::to_string(shaders) + " engine shaders");
    // the pipelines recorded in Play: the shader warm-up of the build replays them (docs/design/pipeline-cache.md)
    if (const fs::path keys = p.settingsDir() / "PipelineKeys.txt"; fs::exists(keys, ec)) {
        if (!copyFile(keys, clientDir / "Content" / "PipelineKeys.txt", error)) return false;
        log("build:   recorded pipeline keys (ProjectSettings/PipelineKeys.txt)");
    }
    // the prefabs the game spawned in Play, per map: a map's warm-up prepares their materials and effects
    if (const fs::path spawned = p.settingsDir() / "SpawnedPrefabs.txt"; fs::exists(spawned, ec)) {
        if (!copyFile(spawned, clientDir / "Content" / "SpawnedPrefabs.txt", error)) return false;
        log("build:   prefabs spawned from code (ProjectSettings/SpawnedPrefabs.txt)");
    }
    if (web) return packSides() && publishWebGame(in, clientDir, out.clientExe.parent_path(), icon, log, error);
    return packSides();
}

}  // namespace me::editor
