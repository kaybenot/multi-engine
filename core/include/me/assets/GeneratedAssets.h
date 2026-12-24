#pragma once
// Assets that no file of the project holds: made while the game runs from a recipe (a terrain from a graph, a seed
// and a place). They have an id like every asset, worked out from the recipe, and files in a cache folder that are
// made by whoever reads one first. AssetDatabase::find() and importedPath() know them and AssetManager makes the
// files before it reads them, so whatever uses assets by id uses these too. The files may be deleted at any time:
// they are made again.
//
//   GeneratedAssets::instance().add(id, AssetType::Terrain, ".terrain", [recipe](const GeneratedFiles& files, std::string* error) {
//       return makeTerrain(recipe, files, error);
//   });
//
// Any thread. The maker runs on the thread that needs the file; one asset is made once however many ask, and
// several assets are made side by side. It must not wait for a job (JobSystem::wait): parallelFor is fine.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "me/assets/AssetDatabase.h"
#include "me/core/Export.h"

namespace me {

// Where a maker writes. Each file is written next to its place and moved there when all of them are complete, so
// another process that shares the folder never reads half a file.
class GeneratedFiles {
public:
    virtual ~GeneratedFiles() = default;
    // The path to write the file with this extension to (".terrain", ".1.tlod").
    virtual std::filesystem::path file(const char* extension) const = 0;
};

class ME_EXPORT GeneratedAssets {
public:
    using Maker = std::function<bool(const GeneratedFiles& files, std::string* error)>;

    static GeneratedAssets& instance();

    // Where the files are kept. Empty (nobody set one): a folder of this process under the system's temporary folder.
    void setFolder(const std::filesystem::path& folder);
    // The oldest files go when there are more bytes than this (0: no limit); those of assets that are known stay.
    void setLimit(uint64_t maxBytes);
    std::filesystem::path folder() const;

    // Makes an id known. extension: of the asset's own file (AssetInfo::path). Known already: nothing changes.
    void add(AssetId id, AssetType type, const char* extension, Maker maker);
    // Forgets an id. Its files stay for the next time; what was loaded from them stays loaded.
    void remove(AssetId id);
    bool contains(AssetId id) const;
    size_t count() const;

    // nullptr: not a generated asset. The object lives until the process ends.
    const AssetInfo* find(AssetId id) const;
    // The file of an id with an extension; "" when it is not a generated asset.
    std::filesystem::path file(AssetId id, const char* extension) const;

    // Makes the file when it belongs to a generated asset and is not there. True: it is there now, or it is not a
    // generated asset's. An asset that could not be made is not tried again until it is added anew.
    bool prepare(const std::filesystem::path& file, std::string* error = nullptr);

    // Deletes the oldest files beyond the limit (setFolder, setLimit and prepare do it when needed).
    void trim();

private:
    GeneratedAssets();
    ~GeneratedAssets();  // (in the source file: Impl is complete there)
    GeneratedAssets(const GeneratedAssets&) = delete;
    GeneratedAssets& operator=(const GeneratedAssets&) = delete;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me
