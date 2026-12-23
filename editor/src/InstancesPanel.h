#pragma once
// Window > Server > Instances: the map instances of a running server, their players and accounts: play mode's server, or a
// dedicated one through its admin channel (ServerAdmin.h).
#include <chrono>
#include <future>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "PanelContext.h"

namespace me::editor {

class InstancesPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    // A command for a server (ServerAdmin.h): the play mode server, else the dedicated server the window is connected to;
    // {"ok": false, "error"} when there is neither.
    nlohmann::json runCommand(const nlohmann::json& command);

private:
    // Draws a server's status; `local`: the play mode server (View buttons). The command of a clicked button, or null.
    nlohmann::json drawStatus(const nlohmann::json& status, bool local);

    // A dedicated server: its admin channel (the token stays in memory)
    struct DedicatedServer {
        bool show = false;  // the window shows it instead of play mode
        bool connected = false;
        char host[128] = "127.0.0.1";
        int port = 7780;
        char token[128] = "";
        nlohmann::json status;  // the last answer to "status"
        std::string error;
        std::future<nlohmann::json> request;  // on its way (one at a time)
        bool requestIsStatus = false;
        std::vector<nlohmann::json> queued;   // commands from the window, sent one by one
        std::chrono::steady_clock::time_point nextPoll{};
    } dedicated_;
};

}  // namespace me::editor
