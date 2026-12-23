#include "ProjectScan.h"

#include "me/core/Hash.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

// Spreads the bits (the finalizer of splitmix64): the files' values are added up, so the order of a folder's entries,
// which the file system chooses, does not matter.
uint64_t spread(uint64_t v) {
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
    return v ^ (v >> 31);
}

enum class Area {
    Root,     // the project's own folder
    Content,  // Assets/, Audio/: every folder counts, links are followed (as AssetDatabase does)
    Other,    // scripts, settings, packages, ...
};

void addFolder(const fs::path& folder, Area area, uint64_t& sum) {
    std::error_code ec;
    for (auto it = fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const fs::path& path = it->path();
        const std::string name = pathToUtf8(path.filename());
        std::error_code entryError;
        uint64_t h = fnv1a64(pathToUtf8(path));
        if (it->is_directory(entryError)) {
            Area inside = area;
            if (area != Area::Content) {
                if (name.starts_with('.') || name == "bin" || name == "obj") continue;
                if (area == Area::Root && (name == "Library" || name == "Builds" || name == "Saved")) continue;
                inside = area == Area::Root && (name == "Assets" || name == "Audio") ? Area::Content : Area::Other;
                if (inside == Area::Other && it->is_symlink(entryError)) continue;
            }
            sum += spread(hashCombine(h, 1));
            addFolder(path, inside, sum);
            continue;
        }
        // asked for each file, not taken from the folder's listing: Windows updates that one late (hard links, open files)
        const auto time = fs::last_write_time(path, entryError);
        if (!entryError) h = hashCombine(h, static_cast<uint64_t>(time.time_since_epoch().count()));
        const auto size = fs::file_size(path, entryError);
        if (!entryError) h = hashCombine(h, static_cast<uint64_t>(size));
        sum += spread(h);
    }
}

}  // namespace

uint64_t projectFilesStamp(const fs::path& root, const std::vector<fs::path>& alsoWatched) {
    uint64_t sum = 0;
    addFolder(root, Area::Root, sum);
    for (const fs::path& folder : alsoWatched) addFolder(folder, Area::Other, sum);
    return sum ? sum : 1;
}

ProjectScan scanProject(const fs::path& root, const std::vector<fs::path>& alsoWatched, uint64_t known, uint64_t assetsRevision) {
    ProjectScan out;
    out.assetsRevision = assetsRevision;
    // the stamp first: a file that changes while the index is read gives another stamp the next time
    out.stamp = projectFilesStamp(root, alsoWatched);
    if (out.stamp != known) out.assets = AssetDatabase::scan(root);
    return out;
}

}  // namespace me::editor
