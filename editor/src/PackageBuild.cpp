// Building the native (C++) code of project packages: Packages/<id>/Native/CMakeLists.txt is
// compiled against the engine's SDK (find_package(MultiEngine), see cmake/Sdk.cmake) into
// Library/PackageBuilds/<id>/, where the package system loads it from. No engine source and no
// editor rebuild are needed, only the same compiler as the engine.
//
// A library that is already loaded cannot be replaced while the editor runs (Windows locks it,
// and objects from it may be alive): a rebuilt package is picked up after a restart.
#include <format>

#include "EditorApp.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

#ifdef NDEBUG
constexpr const char* kEngineConfig = "Release";
#else
constexpr const char* kEngineConfig = "Debug";
#endif

}  // namespace

fs::path EditorApp::sdkCmakeDir() const {
    // An installed engine is its own SDK; a source checkout gets one from `build.bat` (cmake --install).
    std::error_code ec;
    if (fs::exists(options_.engineDir / "cmake" / "MultiEngineConfig.cmake", ec)) return options_.engineDir / "cmake";
    const fs::path built = options_.binDir.parent_path() / "sdk" / "cmake";
    if (fs::exists(built / "MultiEngineConfig.cmake", ec)) return built;
    return {};
}

bool EditorApp::hasNativeSource(const PackageManifest& m) {
    std::error_code ec;
    return m.source == PackageSource::Project && fs::exists(m.folder / "Native" / "CMakeLists.txt", ec);
}

bool EditorApp::nativePackageOutdated(const PackageManifest& m) const {
    if (!hasNativeSource(m)) return false;
    std::error_code ec;
    const fs::path out = project_.libraryDir() / "PackageBuilds" / m.folder.filename();
    fs::file_time_type built{};
    bool any = false;
    for (const std::string& base : {m.runtimeLibrary(), m.editorLibrary()}) {
        const bool wanted = base == m.runtimeLibrary() ? m.nativeRuntime : m.nativeEditor;
        if (!wanted) continue;
        const fs::path lib = out / native::libraryFileName(base);
        if (!fs::exists(lib, ec)) return true;
        const auto t = fs::last_write_time(lib, ec);
        if (!any || t < built) built = t;
        any = true;
    }
    for (auto it = fs::recursive_directory_iterator(m.folder / "Native", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file() && fs::last_write_time(it->path(), ec) > built) return true;
    return fs::last_write_time(m.folder / "package.json", ec) > built;
}

void EditorApp::startPackageBuild(const std::vector<std::string>& ids) {
    if (!projectOpen_ || packageBuildState_ == 1 || ids.empty()) return;
    const fs::path sdk = sdkCmakeDir();
    if (sdk.empty()) {
        logError("{}", tr("Native packages need the engine's SDK: run build.bat (it installs it into build\\<Config>\\sdk)."));
        return;
    }
    struct Job {
        std::string id;
        fs::path source, build, output;
        bool loaded = false;
    };
    std::vector<Job> jobs;
    for (const std::string& id : ids) {
        const PackageManifest* m = PackageCatalog::instance().find(id);
        if (!m || !hasNativeSource(*m)) continue;
        Job j;
        j.id = id;
        j.source = m->folder / "Native";
        j.output = project_.libraryDir() / "PackageBuilds" / m->folder.filename();
        j.build = j.output / "obj";
        j.loaded = PackageCatalog::instance().isLoaded(*m);
        jobs.push_back(std::move(j));
    }
    if (jobs.empty()) return;
    if (packageBuildThread_.joinable()) packageBuildThread_.join();
    packageBuildState_ = 1;
    packageBuildNeedsRestart_ = false;
#ifdef _WIN32
    const fs::path script = options_.engineDir / "scripts" / "build-package.bat";
#else
    const fs::path script = options_.engineDir / "scripts" / "build-package.sh";
#endif
    packageBuildThread_ = std::thread([this, jobs, sdk, script] {
        bool ok = true;
        bool restart = false;
        for (const Job& j : jobs) {
            logInfo("{}", trf("Building package {} (C++)...", j.id));
            // The output folder keeps the libraries in use; a loaded library is locked on Windows,
            // so a package in use is built next to it and swapped in at the next start.
            std::error_code ec;
            fs::create_directories(j.output, ec);
#ifdef _WIN32
            const std::string cmd = "cmd.exe /d /s /c \"" + quoted(script) + " " + quoted(j.source) + " " + quoted(j.build) + " " +
                                    quoted(j.loaded ? j.output / "next" : j.output) + " " + kEngineConfig + " " + quoted(sdk) + "\"";
#else
            const std::string cmd = "bash " + quoted(script) + " " + quoted(j.source) + " " + quoted(j.build) + " " +
                                    quoted(j.loaded ? j.output / "next" : j.output) + " " + kEngineConfig + " " + quoted(sdk);
#endif
            int rc = runCaptured(cmd, [](std::string_view line) {
                if (line.empty()) return;
                if (line.find(": error") != std::string_view::npos || line.find("CMake Error") != std::string_view::npos) logError("{}", line);
                else if (line.find(": warning") != std::string_view::npos) logWarn("{}", line);
                else logInfo("[package] {}", line);
            });
            if (rc != 0) {
                logError("{}", trf("Package {}: the C++ build failed (see above).", j.id));
                ok = false;
                continue;
            }
            if (j.loaded) restart = true;
            logInfo("{}", trf("Package {} built.", j.id));
        }
        packageBuildNeedsRestart_ = restart;
        packageBuildState_ = ok ? 2 : 3;
    });
}

void EditorApp::buildOutdatedPackages() {
    std::vector<std::string> ids;
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (nativePackageOutdated(m)) ids.push_back(m.id);
    startPackageBuild(ids);
}

void EditorApp::onPackageBuildFinished(bool ok) {
    if (packageBuildThread_.joinable()) packageBuildThread_.join();
    if (packageBuildNeedsRestart_) {
        logWarn("{}", tr("A package that is in use was rebuilt: restart the editor to load the new version."));
    } else if (ok) {
        reloadPackages();
    }
}

// Called at start: libraries built while a previous editor had the package loaded wait in
// PackageBuilds/<id>/next; move them into place before anything loads them.
void EditorApp::swapInRebuiltPackages() {
    std::error_code ec;
    const fs::path builds = project_.libraryDir() / "PackageBuilds";
    for (const auto& entry : fs::directory_iterator(builds, ec)) {
        const fs::path next = entry.path() / "next";
        if (!fs::is_directory(next, ec)) continue;
        for (const auto& f : fs::directory_iterator(next, ec))
            if (f.is_regular_file()) fs::rename(f.path(), entry.path() / f.path().filename(), ec);
        fs::remove_all(next, ec);
    }
}

}  // namespace me::editor
