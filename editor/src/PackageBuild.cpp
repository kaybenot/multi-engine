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

fs::path EditorApp::sdkCmakeDir() const {
    // An installed engine is its own SDK; a source checkout gets one from `build.bat` (cmake --install).
    std::error_code ec;
    if (fs::exists(options_.engineDir / "cmake" / "MultiEngineConfig.cmake", ec)) return options_.engineDir / "cmake";
    // binDir ends with a separator (SDL_GetBasePath), so its parent_path() is the same folder: take the folder itself
    // first. Ninja puts the binaries into build/<Config>/bin, the Visual Studio generator into build/<Config>/bin/<Config>.
    const fs::path bin = options_.binDir.has_filename() ? options_.binDir : options_.binDir.parent_path();
    for (const fs::path& build : {bin.parent_path(), bin.parent_path().parent_path()}) {
        const fs::path built = build / "sdk" / "cmake";
        if (fs::exists(built / "MultiEngineConfig.cmake", ec)) return built;
    }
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

bool EditorApp::startPackageBuild(const std::vector<std::string>& ids) {
    if (!projectOpen_ || build_.packages.job.running() || ids.empty()) return false;
    const fs::path sdk = sdkCmakeDir();
    if (sdk.empty()) {
        logError("{}", tr("Native packages need the engine's SDK: run build.bat (it installs it into build\\<Config>\\sdk)."));
        return false;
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
    if (jobs.empty()) return false;
    build_.packages.needsRestart = false;
    build_.packages.clearMessages();
    build_.packages.building.clear();
    for (const Job& j : jobs) build_.packages.building.push_back(j.id);
#ifdef _WIN32
    const fs::path script = options_.engineDir / "scripts" / "build-package.bat";
#else
    const fs::path script = options_.engineDir / "scripts" / "build-package.sh";
#endif
    build_.packages.job.start([this, jobs, sdk, script] {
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
                                    quoted(j.loaded ? j.output / "next" : j.output) + " " + buildConfig() + " " + quoted(sdk) + "\"";
#else
            const std::string cmd = "bash " + quoted(script) + " " + quoted(j.source) + " " + quoted(j.build) + " " +
                                    quoted(j.loaded ? j.output / "next" : j.output) + " " + buildConfig() + " " + quoted(sdk);
#endif
            int rc = runCaptured(cmd, [this](std::string_view line) {
                if (line.empty()) return;
                if (line.find(": error") != std::string_view::npos || line.find("CMake Error") != std::string_view::npos) {
                    build_.packages.addMessage(line);
                    logError("{}", line);
                } else if (line.find(": warning") != std::string_view::npos) {
                    build_.packages.addMessage(line);
                    logWarn("{}", line);
                } else {
                    logInfo("[package] {}", line);
                }
            });
            if (rc != 0) {
                logError("{}", trf("Package {}: the C++ build failed (see above).", j.id));
                ok = false;
                continue;
            }
            if (j.loaded) restart = true;
            logInfo("{}", trf("Package {} built.", j.id));
        }
        build_.packages.needsRestart = restart;
        return ok;
    });
    return true;
}

void EditorApp::buildOutdatedPackages() {
    std::vector<std::string> ids;
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (nativePackageOutdated(m)) ids.push_back(m.id);
    startPackageBuild(ids);
}

void EditorApp::onPackageBuildFinished(bool ok) {
    if (build_.packages.needsRestart) {
        logWarn("{}", tr("A package that is in use was rebuilt: restart the editor to load the new version."));
    } else if (ok) {
        reloadPackages();
    }
    build_.packages.notify(ok);  // packages_build answers now
}

// After another version of a package came into Packages/<folder>: its files keep the dates of their release, which may be
// older than the library built from the previous version, so neither the editor nor ninja would see a change.
void EditorApp::clearPackageBuild(const std::string& folder) {
    std::error_code ec;
    const fs::path out = project_.libraryDir() / "PackageBuilds" / pathFromUtf8(folder);
    fs::remove_all(out / "obj", ec);
    fs::remove_all(out / "next", ec);
    std::vector<fs::path> files;
    for (const auto& f : fs::directory_iterator(out, ec))
        if (f.is_regular_file()) files.push_back(f.path());
    for (const fs::path& file : files) {
        if (fs::remove(file, ec)) continue;
        fs::path old = file;  // Windows: a loaded library cannot be deleted, but it can be renamed
        old += ".old";
        fs::rename(file, old, ec);
        if (ec) logWarn("{}", trf("Cannot delete {}: {}", pathToUtf8(file), ec.message()));
    }
}

// Called at start: libraries built while a previous editor had the package loaded wait in
// PackageBuilds/<id>/next; move them into place before anything loads them.
void EditorApp::swapInRebuiltPackages() {
    std::error_code ec;
    const fs::path builds = project_.libraryDir() / "PackageBuilds";
    for (const auto& entry : fs::directory_iterator(builds, ec)) {
        std::vector<fs::path> old;  // clearPackageBuild
        for (const auto& f : fs::directory_iterator(entry.path(), ec))
            if (f.path().extension() == ".old") old.push_back(f.path());
        for (const fs::path& f : old) fs::remove(f, ec);
        const fs::path next = entry.path() / "next";
        if (!fs::is_directory(next, ec)) continue;
        for (const auto& f : fs::directory_iterator(next, ec))
            if (f.is_regular_file()) fs::rename(f.path(), entry.path() / f.path().filename(), ec);
        fs::remove_all(next, ec);
    }
}

}  // namespace me::editor
