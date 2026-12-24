#pragma once
// The content packages of a web game (docs/design/web-builds.md, "Content per map"). The page (templates/web/wwwroot/main.js)
// downloads them: all but those of single maps before the engine starts, a map's when the engine asks for them. Here they
// move from the page into the engine's memory and are mounted (me/core/VirtualFiles.h). Only in the web build.
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "me/maps/MapFiles.h"

namespace me {

class WebMaps final : public IMapFiles {
public:
    ~WebMaps() override;
    // Mounts what the page downloaded before the start and reads which package belongs to which map. False: a package is
    // damaged.
    bool start(const std::filesystem::path& gameDir, std::string* error);
    // Everything of the map is mounted; false starts the download (ClientHost::MapGate, GameSession::Setup::mapReady).
    bool ready(const std::string& map) { return prepare(map) >= 1.0f; }
    float prepare(const std::string& map) override;
    // Every frame, before the session: mounts what has arrived.
    void update();

private:
    bool mountDownloaded(const std::string& package, std::string* error);
    void missing(const std::filesystem::path& file);

    std::filesystem::path dir_;
    std::map<std::string, std::vector<std::string>> packagesOf_;  // map -> its packages that are not mounted yet
    std::set<std::string> requested_;
    std::map<std::string, std::string> packageOfFile_;  // Content/MapFiles.txt
};

}  // namespace me
