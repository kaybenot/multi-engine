#pragma once
// Getting the files of a map ahead of time, for games that do not have all of them on the computer: a web game downloads
// what only one map uses when the player goes there (docs/design/web-builds.md, "Content per map"). The game's code can ask
// earlier (C#: MapFiles.Prepare). Everywhere else every map is there.
#include <string>

namespace me {

class IMapFiles {
public:
    virtual ~IMapFiles() = default;
    // Starts getting what is missing of the map. How much is there: 0 .. 1 (1: all of it).
    virtual float prepare(const std::string& map) = 0;
};

// The process's (the web game client sets it); null: every map is there.
IMapFiles* mapFiles();
void setMapFiles(IMapFiles* files);

}  // namespace me
