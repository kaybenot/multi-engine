#pragma once
// What the libraries of a Windows game build need, read from the files themselves: a game that lacks a .dll does not
// start on a player's computer, while it runs on the developer's, where the same file is found elsewhere (the engine's
// folder, System32 with Visual Studio's runtime). buildGame() completes every side with it and warns about the rest.
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace me::editor {

// The .dll files a 64-bit Windows executable or library loads when it starts (its import table; not those it loads by
// itself later). Empty for a file that is not one.
std::vector<std::string> importedLibraries(const std::filesystem::path& file);

// Every .exe and .dll directly in `dir` gets the libraries it needs: what is not there is copied from the first of
// `sources` that has it, and the copies are looked at too. log: a line per copy. Returns "<library> (needed by <file>)"
// for what is neither there, nor in `sources`, nor part of Windows (`system`: its System32). Microsoft's C++ runtime is
// never taken for a part of Windows: a developer's computer has it, a player's may not.
std::vector<std::string> completeLibraries(const std::filesystem::path& dir, const std::vector<std::filesystem::path>& sources,
                                           const std::filesystem::path& system, const std::function<void(const std::string&)>& log);

}  // namespace me::editor
