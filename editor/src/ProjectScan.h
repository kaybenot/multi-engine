#pragma once
// Files changed outside the editor (Explorer, a code editor, git, ...), found without holding up the editor. When the
// window gets focus back, a worker reads the names, sizes and times of the project's files (and of the engine's shader
// sources, which compiled graphs and effects depend on). Nothing changed since the last look: nothing else happens.
// Something changed: the worker also reads the asset index, and the main thread only takes it over and imports what
// is out of date (EditorApp::pollProjectScan).
#include <cstdint>
#include <filesystem>
#include <vector>

#include "me/assets/AssetDatabase.h"

namespace me::editor {

struct ProjectScan {
    uint64_t stamp = 0;            // of the files, taken before the index was read (never 0)
    AssetDatabase::Scan assets;    // only when the stamp is not the known one
    uint64_t assetsRevision = 0;   // AssetDatabase::revision() when the scan started
};

// One number for the names, sizes and times of every file of the project and of `alsoWatched` (folders outside it).
// What the engine or the game writes is left out: Library/, Builds/ and Saved/, bin/ and obj/ outside Assets/ and
// Audio/, and folders whose name starts with a dot.
uint64_t projectFilesStamp(const std::filesystem::path& root, const std::vector<std::filesystem::path>& alsoWatched = {});

// For a worker: the stamp and, when it is not `known`, the asset index.
ProjectScan scanProject(const std::filesystem::path& root, const std::vector<std::filesystem::path>& alsoWatched, uint64_t known,
                        uint64_t assetsRevision);

}  // namespace me::editor
