#pragma once
// Folders of the player on this computer.
#include <filesystem>
#include <string>

#include "me/core/Export.h"

namespace me {

// Where a game keeps what it can make again (compiled shaders, generated terrains): Windows
// %LOCALAPPDATA%\<company>\<game>, Linux $XDG_CACHE_HOME or ~/.cache/<company>/<game>, macOS
// ~/Library/Caches/<company>/<game>. Characters a file name cannot have become _. Empty: the system names no such
// folder (a server without a home).
ME_EXPORT std::filesystem::path userCacheFolder(const std::string& company, const std::string& product);

}  // namespace me
