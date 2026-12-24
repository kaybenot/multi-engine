#pragma once
// The content of a finished game build put into content packages (me/core/ContentPackage.h, docs/design/content-packages.md):
// the last step of the editor's build, and of the tool me_pack_game (tests/web). It works on the folder of one side of a
// build (game.json, Content/, shaders/, Managed/) and needs nothing else.
//
// A web game downloads its content, so with GameContentOptions::perMap what only one map uses is kept apart
// (docs/design/web-builds.md, "Content per map"): the page starts with everything else, and gets a map's packages when the
// player goes there (runtime/client/WebMaps.h).
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace me {

struct GameContentOptions {
    int level = 9;        // zstd level (Player > Compression)
    bool perMap = false;  // meshes, textures and sounds only one map uses in packages of that map
};

// The packages of the maps, next to game.json: a line "<package file>\t<map>" for each.
inline constexpr const char* kMapPackagesFile = "MapPackages.txt";
// What is in them, in Content/: a line "<path in the game's folder>\t<package file>" for each file.
inline constexpr const char* kMapFilesFile = "MapFiles.txt";

// The files of a side's folder that only one map uses.
struct MapContent {
    // The map -> its files, relative to the folder ("Content/Library/Imported/<id>.mesh"), sorted. Never the default map
    // (its files are needed at once) and nothing that code names.
    std::map<std::string, std::vector<std::string>> files;
    // Meshes and textures that no file and no code refers to: part of what is downloaded at the start, as code may still
    // load them by a name it puts together. Sorted.
    std::vector<std::string> unreferenced;
};

// Finds out what each map uses, from the files themselves: every asset id in a file (as text or as 8 bytes) is a reference.
// A file belongs to a map when every way to it starts at that map's scenes. What counts as used by all maps: what game.json
// names, what the game's assemblies (Managed/Game.*.dll) name in a string (an id, a path, a file's name with or without
// its extension; a folder: everything in it) or as a number (new AssetRef(0x...)), and what nothing refers to. Only what the picture and the sound need is
// looked at (.mesh, .tex, sounds, .acoustics): a local server in the page simulates maps whose packages are not there.
// False: the folder could not be read. A game with one map has no files of its own maps.
bool findMapContent(const std::filesystem::path& sideDir, MapContent& out, std::string* error = nullptr);

// The strings in the code of a .NET assembly (its "user strings"), as UTF-8. Empty for something that is not one.
std::vector<std::string> assemblyStrings(std::string_view bytes);

// The side's content folders packed, the loose folders removed; `log` (may be null) gets a line for each. The game mounts the packages over the same folders
// (GameRuntime::load), so nothing reads differently:
//   Content/Audio/ -> Audio.mepak     sounds stored as they are (compressed by their format already, and a stored
//                                     file streams from the mapped package: music); events, mixer: zstd
//   Content/       -> Content.mepak   everything else of the content
//   shaders/       -> Shaders.mepak   the engine's compiled shaders (client)
//   perMap: Map.<Map>.mepak           the meshes, textures and sounds only that map uses
// Packages' build steps can split files off into packages of their own with Content/Packs.json (read and removed
// here): {"packs": [{"file": "Audio.Forest.mepak", "mount": "Content/Audio", "files": ["Sources/wind.wav", ...], "map": "Forest"}]}
// (files relative to the mount folder; me.audio puts the sounds only one map plays there, me/audio/SoundBanks.h). With
// "map" the package is one of that map's with perMap; files that turn out to be used elsewhere go to the common package.
bool packGameContent(const std::filesystem::path& sideDir, const GameContentOptions& options, const std::function<void(const std::string&)>& log,
                     std::string* error);

}  // namespace me
