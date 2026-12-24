#include "WebMaps.h"

#include <emscripten.h>

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include "me/assets/AssetManager.h"
#include "me/core/ContentPackage.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/runtime/GameContent.h"

namespace me {
namespace fs = std::filesystem;

namespace {

// (MAIN_THREAD_: the page has the packages; with threads the engine runs in a worker)

// "a<tab>b" on every line
std::vector<std::pair<std::string, std::string>> readPairs(const fs::path& file) {
    std::vector<std::pair<std::string, std::string>> out;
    std::string text;
    if (!vfs::exists(file) || !vfs::read(file, text)) return out;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);)
        if (const size_t tab = line.find('\t'); tab != std::string::npos) out.emplace_back(line.substr(0, tab), line.substr(tab + 1));
    return out;
}

// globalThis.meContent (main.js): the page's side
void request(const std::string& package) { MAIN_THREAD_EM_ASM({ globalThis.meContent.request(UTF8ToString($0)); }, package.c_str()); }
double downloaded(const std::string& package) { return MAIN_THREAD_EM_ASM_DOUBLE({ return globalThis.meContent.progress(UTF8ToString($0)); }, package.c_str()); }
double sizeOf(const std::string& package) { return MAIN_THREAD_EM_ASM_DOUBLE({ return globalThis.meContent.size(UTF8ToString($0)); }, package.c_str()); }

}  // namespace

WebMaps::~WebMaps() {
    if (mapFiles() == this) {
        setMapFiles(nullptr);
        vfs::setMissingHandler(nullptr);
    }
}

bool WebMaps::start(const fs::path& gameDir, std::string* error) {
    dir_ = gameDir;
    // sorted as vfs::mountAll does: a patch package after the one it changes
    const int count = MAIN_THREAD_EM_ASM_INT({ return globalThis.meContent.arrived().length; });
    std::vector<std::string> packages;
    for (int i = 0; i < count; ++i) {
        std::string& name = packages.emplace_back();
        name.resize(static_cast<size_t>(MAIN_THREAD_EM_ASM_INT({ return new TextEncoder().encode(globalThis.meContent.arrived()[$0]).length; }, i)));
        MAIN_THREAD_EM_ASM({ HEAPU8.set(new TextEncoder().encode(globalThis.meContent.arrived()[$0]), $1); }, i, name.data());
    }
    std::sort(packages.begin(), packages.end());
    for (const std::string& package : packages)
        if (!mountDownloaded(package, error)) return false;
    for (const auto& [package, map] : readPairs(dir_ / kMapPackagesFile)) packagesOf_[map].push_back(package);
    if (packagesOf_.empty()) return true;
    std::vector<fs::path> files;  // their assets are known from the start, the files come later
    for (auto& [path, package] : readPairs(dir_ / "Content" / kMapFilesFile)) {
        files.push_back(dir_ / fs::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())));
        packageOfFile_[ContentPackage::key(path)] = std::move(package);
    }
    vfs::expect(files);
    logInfo("maps: {} are downloaded when a player goes there", packagesOf_.size());
    setMapFiles(this);
    vfs::setMissingHandler([this](const fs::path& file) { missing(file); });
    return true;
}

bool WebMaps::mountDownloaded(const std::string& package, std::string* error) {
    const size_t size = static_cast<size_t>(sizeOf(package));
    void* bytes = std::malloc(std::max<size_t>(size, 1));
    if (!bytes) {
        if (error) *error = package + ": not enough memory";
        return false;
    }
    MAIN_THREAD_EM_ASM({ HEAPU8.set(globalThis.meContent.take(UTF8ToString($0)), $1); }, package.c_str(), bytes);
    auto opened = ContentPackage::openMemory(bytes, size, dir_ / package, error);
    return opened && vfs::mount(std::move(opened));
}

float WebMaps::prepare(const std::string& map) {
    const auto found = packagesOf_.find(map);
    if (found == packagesOf_.end() || found->second.empty()) return 1.0f;
    double have = 0, all = 0;
    for (const std::string& package : found->second) {
        if (requested_.insert(package).second) request(package);
        const double size = std::max(sizeOf(package), 1.0);
        have += size * downloaded(package);
        all += size;
    }
    return std::min(static_cast<float>(have / all), 0.999f);  // (all of it once update() has mounted it)
}

void WebMaps::update() {
    if (requested_.empty()) return;
    bool mounted = false;
    for (auto it = requested_.begin(); it != requested_.end();) {
        const std::string package = *it;
        if (MAIN_THREAD_EM_ASM_INT({ return globalThis.meContent.ready(UTF8ToString($0)) ? 1 : 0; }, package.c_str()) == 0) {
            ++it;
            continue;
        }
        it = requested_.erase(it);
        std::string error;
        if (mountDownloaded(package, &error)) mounted = true;
        else logError("content: {}", error);  // (the map opens without it)
        for (auto& [map, packages] : packagesOf_) std::erase(packages, package);
    }
    if (mounted) AssetManager::instance().retryFailed();
}

// A file nobody has: in a package of a map that was not downloaded? Then code of another map uses it in a way the build
// could not see. It comes late, but it comes.
void WebMaps::missing(const fs::path& file) {
    const std::string path = file.lexically_normal().generic_string(), root = dir_.lexically_normal().generic_string();
    if (path.size() <= root.size() + 1 || !path.starts_with(root)) return;
    const auto found = packageOfFile_.find(ContentPackage::key(path.substr(root.size() + 1)));
    if (found == packageOfFile_.end()) return;
    const std::string& package = found->second;
    const bool waiting = std::any_of(packagesOf_.begin(), packagesOf_.end(),
                                     [&](const auto& m) { return std::find(m.second.begin(), m.second.end(), package) != m.second.end(); });
    if (!waiting || !requested_.insert(package).second) return;
    logWarn("content: {} is used outside of its map: {} is downloaded for it now. Refer to it from a prefab, or name it in a script, "
            "to have it from the start",
            found->first, package);
    request(package);
}

}  // namespace me
