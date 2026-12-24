#pragma once
// Running a server from outside its game code: what instances run, who is where, moving players,
// opening and closing instances. The same commands (JSON in, JSON out) come from three places:
//
//   - the console of a dedicated server (stdin: "transfer 3 Dungeon_Crypt", parseAdminCommand),
//   - its admin channel (AdminChannel: HTTP on a port of its own, a token in every request),
//   - the editor (Instances window, MCP tools): its play mode server directly, a dedicated server
//     through the admin channel (adminRequest).
//
// A command is {"command": "<name>", ...arguments}; the answer {"ok": true, ...} or
// {"ok": false, "error": "..."}. adminCommands() lists them (help).
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/net/HttpServer.h"

namespace me {

class ServerHost;

struct AdminCommandInfo {
    const char* name;
    const char* usage;        // console form, e.g. "transfer <player> <map | #instance> [spawn]"
    const char* description;
};
const std::vector<AdminCommandInfo>& adminCommands();

// Runs a command on the server (on the server's thread, between ticks).
//   status | list_instances            -> {tick, players, maps: [{name, policy}], instances: [{id, map, name,
//                                          players: [{id, entity}], locked, entities, awakeCells, tickMs, bytes,
//                                          systems?: {name: {title, values: [[label, number]]}} (HostSystem::describe)}]}
//   transfer_player {player, map | instance, spawn?}
//   create_instance {map}              -> {instance}
//   close_instance {instance}
//   lock_instance {instance, locked}
//   kick {player, reason?}
nlohmann::json runAdminCommand(ServerHost& server, const nlohmann::json& command);

// A console line ("transfer 3 #2", "open Arena", "help") as a command; nullopt and `error` when it
// is not one. "help" and "quit" are commands too (the console handles them).
std::optional<nlohmann::json> parseAdminCommand(std::string_view line, std::string* error);
// An answer as console text (tables for the lists).
std::string formatAdminAnswer(const nlohmann::json& command, const nlohmann::json& answer);

// The admin channel of a dedicated server: HTTP on its own port, every request with the header
// "Authorization: Bearer <token>".
//   POST /admin   body: a command  -> the answer
//   GET  /admin   -> the status
// Requests wait for the server's thread: poll() runs them between ticks.
class AdminChannel {
public:
    struct Settings {
        uint16_t port = 7780;
        std::string bindAddress = "127.0.0.1";  // this computer only; "0.0.0.0": every network
        std::string token;                      // required (loadAdminToken)
    };
    AdminChannel() = default;
    ~AdminChannel();
    AdminChannel(const AdminChannel&) = delete;
    AdminChannel& operator=(const AdminChannel&) = delete;

    bool start(const Settings& settings, std::string* error);
    void stop();
    uint16_t port() const { return http_.port(); }
    void poll(ServerHost& server);  // on the server's thread

private:
    struct Pending {
        nlohmann::json command;
        std::promise<nlohmann::json> answer;
    };
    void handle(const HttpRequest& request, HttpConnection& connection);

    HttpServer http_;
    std::string token_;
    std::mutex mutex_;
    std::deque<std::shared_ptr<Pending>> pending_;
    bool stopping_ = false;  // commands are refused at once (under mutex_)
};

// The admin token: the environment variable ME_ADMIN_TOKEN, else the first line of `file`; when
// there is neither, a new random one is written to `file` (*created = true). Empty and `error`
// when the file cannot be written.
std::string loadAdminToken(const std::filesystem::path& file, bool* created, std::string* error);

// The editor's side: one command to a dedicated server's admin channel. The answer, or
// {"ok": false, "error": "..."} when the server cannot be reached or refuses the token.
nlohmann::json adminRequest(const std::string& host, uint16_t port, const std::string& token, const nlohmann::json& command,
                            int timeoutMs = 3000);

}  // namespace me
