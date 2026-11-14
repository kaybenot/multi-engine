#include "me/replication/ServerAdmin.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <random>
#include <sstream>

#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/replication/ServerHost.h"

namespace me {
using nlohmann::json;

namespace {

json fail(std::string why) { return {{"ok", false}, {"error", std::move(why)}}; }

// An id from a command: a number, or "#3" / "3" as a string.
std::optional<uint32_t> idArgument(const json& command, const char* key) {
    auto it = command.find(key);
    if (it == command.end()) return std::nullopt;
    if (it->is_number_unsigned() || it->is_number_integer()) {
        const int64_t v = it->get<int64_t>();
        return v > 0 && v <= UINT32_MAX ? std::optional<uint32_t>(static_cast<uint32_t>(v)) : std::nullopt;
    }
    if (it->is_string()) {
        std::string s = it->get<std::string>();
        if (!s.empty() && s[0] == '#') s.erase(0, 1);
        if (s.empty() || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }) || s.size() > 9) return std::nullopt;
        const uint32_t v = static_cast<uint32_t>(std::stoul(s));
        return v > 0 ? std::optional<uint32_t>(v) : std::nullopt;
    }
    return std::nullopt;
}

std::string stringArgument(const json& command, const char* key) {
    auto it = command.find(key);
    return it != command.end() && it->is_string() ? it->get<std::string>() : std::string();
}

json status(ServerHost& server) {
    json maps = json::array();
    if (const MapRegistry* registry = server.maps())
        for (const MapDefinition& m : registry->maps()) maps.push_back({{"name", m.name}, {"policy", instancingPolicyName(m.policy)}});
    json instances = json::array();
    for (const auto& i : server.instances()) {
        json players = json::array();
        for (ClientId c : i->clients()) players.push_back({{"id", c}, {"entity", i->viewerOf(c)}});
        instances.push_back({{"id", i->id()},
                             {"map", i->map()},
                             {"name", i->name()},
                             {"players", std::move(players)},
                             {"locked", server.locked(i->id())},
                             {"entities", i->world().entityCount()},
                             {"awakeCells", i->simulation().awakeCount()},
                             {"tickMs", i->stats().tickMsAverage},
                             {"bytes", i->world().approximateBytes()}});
    }
    return {{"ok", true},
            {"tick", server.currentTick()},
            {"players", server.clients().size()},
            {"threads", server.tickThreads()},
            {"maps", std::move(maps)},
            {"instances", std::move(instances)}};
}

bool sameText(const std::string& a, const std::string& b) {  // the time does not tell how much of the token was right
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

}  // namespace

const std::vector<AdminCommandInfo>& adminCommands() {
    static const std::vector<AdminCommandInfo> list = {
        {"status", "status", "The server: tick, players, maps and every instance with its players."},
        {"list_instances", "instances", "The same as status."},
        {"transfer_player", "transfer <player> <map | #instance> [spawn]", "Moves a player to a map (its policy picks the instance) or to an instance."},
        {"create_instance", "open <map>", "Starts a new instance of a map."},
        {"close_instance", "close <#instance>", "Closes an instance; its players are disconnected."},
        {"lock_instance", "lock <#instance> | unlock <#instance>", "A locked instance takes no new players; its players stay."},
        {"kick", "kick <player> [reason]", "Disconnects a player."},
        {"help", "help", "This list."},
        {"quit", "quit", "Stops the server (console only)."},
    };
    return list;
}

json runAdminCommand(ServerHost& server, const json& command) {
    if (!command.is_object()) return fail("a command is a JSON object: {\"command\": \"status\"}");
    const std::string name = stringArgument(command, "command");
    if (name == "status" || name == "list_instances") return status(server);
    if (name == "help") {
        json list = json::array();
        for (const AdminCommandInfo& c : adminCommands()) list.push_back({{"command", c.name}, {"console", c.usage}, {"description", c.description}});
        return {{"ok", true}, {"commands", std::move(list)}};
    }
    if (name == "transfer_player") {
        const auto player = idArgument(command, "player");
        if (!player) return fail("transfer_player needs \"player\" (a player id)");
        const std::string spawn = stringArgument(command, "spawn");
        if (const auto instance = idArgument(command, "instance")) {
            if (!server.instance(*instance)) return fail(std::format("there is no instance #{}", *instance));
            return server.transferTo(*player, *instance, spawn) ? json{{"ok", true}} : fail(std::format("player {} could not be moved", *player));
        }
        const std::string map = stringArgument(command, "map");
        if (map.empty()) return fail("transfer_player needs \"map\" or \"instance\"");
        if (server.maps() && !server.maps()->find(map)) return fail("there is no map " + map);
        return server.transfer(*player, map, 0, spawn) ? json{{"ok", true}}
                                                       : fail(std::format("player {} could not go to {} (not connected, or a Manual map without an open instance)", *player, map));
    }
    if (name == "create_instance") {
        const std::string map = stringArgument(command, "map");
        if (map.empty()) return fail("create_instance needs \"map\"");
        const MapInstanceId id = server.openInstance(map);
        if (id == kNoMapInstance) return fail("there is no map " + map);
        const MapInstance* opened = server.instance(id);
        logInfo("admin: {} opened", opened ? opened->name() : map);
        return {{"ok", true}, {"instance", id}, {"name", opened ? opened->name() : map}};
    }
    if (name == "close_instance") {
        const auto id = idArgument(command, "instance");
        const MapInstance* instance = id ? server.instance(*id) : nullptr;
        if (!instance) return fail("close_instance needs \"instance\" (the id of a running instance)");
        logInfo("admin: {} closed", instance->name());
        server.closeInstance(*id);
        return {{"ok", true}};
    }
    if (name == "lock_instance") {
        const auto id = idArgument(command, "instance");
        if (!id || !server.instance(*id)) return fail("lock_instance needs \"instance\" (the id of a running instance)");
        auto locked = command.find("locked");
        server.setLocked(*id, locked == command.end() || !locked->is_boolean() || locked->get<bool>());
        return {{"ok", true}, {"locked", server.locked(*id)}};
    }
    if (name == "kick") {
        const auto player = idArgument(command, "player");
        if (!player) return fail("kick needs \"player\" (a player id)");
        const std::vector<ClientId> players = server.clients();
        if (std::find(players.begin(), players.end(), *player) == players.end()) return fail(std::format("there is no player {}", *player));
        const std::string reason = stringArgument(command, "reason");
        server.kick(*player, reason.empty() ? "kicked by the admin" : reason);
        return {{"ok", true}};
    }
    if (name == "quit") return fail("quit works on the server's console only");
    return fail(name.empty() ? std::string("no \"command\"") : "unknown command " + name + " (help lists them)");
}

std::optional<json> parseAdminCommand(std::string_view line, std::string* error) {
    std::vector<std::string> words;
    std::istringstream in{std::string(line)};
    for (std::string w; in >> w;) words.push_back(w);
    auto bad = [&](std::string why) -> std::optional<json> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    if (words.empty()) return bad("");
    const std::string verb = words[0];
    auto usage = [&](const char* name) -> std::optional<json> {
        for (const AdminCommandInfo& c : adminCommands())
            if (std::string_view(c.name) == name) return bad(std::string("usage: ") + c.usage);
        return bad("");
    };
    if (verb == "help" || verb == "?") return json{{"command", "help"}};
    if (verb == "quit" || verb == "exit" || verb == "stop") return json{{"command", "quit"}};
    if (verb == "status") return json{{"command", "status"}};
    if (verb == "instances" || verb == "list_instances") return json{{"command", "list_instances"}};
    if (verb == "transfer" || verb == "transfer_player") {
        if (words.size() < 3) return usage("transfer_player");
        json c{{"command", "transfer_player"}, {"player", words[1]}};
        if (words[2][0] == '#') c["instance"] = words[2];
        else c["map"] = words[2];
        if (words.size() > 3) c["spawn"] = words[3];
        return c;
    }
    if (verb == "open" || verb == "create_instance") {
        if (words.size() < 2) return usage("create_instance");
        return json{{"command", "create_instance"}, {"map", words[1]}};
    }
    if (verb == "close" || verb == "close_instance") {
        if (words.size() < 2) return usage("close_instance");
        return json{{"command", "close_instance"}, {"instance", words[1]}};
    }
    if (verb == "lock" || verb == "unlock") {
        if (words.size() < 2) return usage("lock_instance");
        return json{{"command", "lock_instance"}, {"instance", words[1]}, {"locked", verb == "lock"}};
    }
    if (verb == "kick") {
        if (words.size() < 2) return usage("kick");
        std::string reason;
        for (size_t i = 2; i < words.size(); ++i) reason += (reason.empty() ? "" : " ") + words[i];
        return json{{"command", "kick"}, {"player", words[1]}, {"reason", reason}};
    }
    return bad("unknown command " + verb + " (help lists them)");
}

std::string formatAdminAnswer(const json& command, const json& answer) {
    if (!answer.value("ok", false)) return "error: " + answer.value("error", std::string("unknown"));
    const std::string name = command.value("command", std::string());
    if (name == "help") {
        std::string out;
        for (const auto& c : answer["commands"])
            out += std::format("  {:<46} {}\n", c.value("console", std::string()), c.value("description", std::string()));
        return out;
    }
    if (name == "status" || name == "list_instances") {
        std::string out = std::format("tick {}, {} player(s), {} instance(s), {} thread(s)\n", answer.value("tick", 0u), answer.value("players", 0u),
                                      answer["instances"].size(), answer.value("threads", 1u));
        for (const auto& i : answer["instances"]) {
            out += std::format("  #{:<4} {:<24} {:>3} player(s) {:>7} entities {:>5} awake cells {:>7.2f} ms {:>8.1f} MB\n", i.value("id", 0u),
                               i.value("name", std::string()) + (i.value("locked", false) ? " (locked)" : ""), i["players"].size(),
                               i.value("entities", 0u), i.value("awakeCells", 0u), i.value("tickMs", 0.0),
                               static_cast<double>(i.value("bytes", uint64_t{0})) / (1024.0 * 1024.0));
            std::string players;
            for (const auto& p : i["players"]) players += std::format("{}{} (entity {})", players.empty() ? "" : ", ", p.value("id", 0u), p.value("entity", 0u));
            if (!players.empty()) out += "        players: " + players + "\n";
        }
        return out;
    }
    if (name == "create_instance") return "opened " + answer.value("name", std::string()) + "\n";
    return "done\n";
}

// ---------------------------------------------------------------- admin channel

AdminChannel::~AdminChannel() { stop(); }

bool AdminChannel::start(const Settings& settings, std::string* error) {
    if (settings.token.empty()) {
        if (error) *error = "the admin channel needs a token";
        return false;
    }
    token_ = settings.token;
    return http_.start(settings.port, [this](const HttpRequest& r, HttpConnection& c) { handle(r, c); }, error, settings.bindAddress);
}

void AdminChannel::stop() {
    http_.stop();
    std::lock_guard lock(mutex_);
    for (auto& p : pending_) p->answer.set_value(fail("the server is stopping"));
    pending_.clear();
}

void AdminChannel::handle(const HttpRequest& request, HttpConnection& connection) {
    auto answer = [&](int status, const json& body) { connection.respond({.status = status, .body = body.dump()}); };
    if (request.path != "/admin") return answer(404, fail("the admin channel is /admin"));
    const std::string auth = request.header("authorization");
    const std::string bearer = "Bearer ";
    if (auth.size() <= bearer.size() || auth.compare(0, bearer.size(), bearer) != 0 || !sameText(auth.substr(bearer.size()), token_))
        return answer(401, fail("wrong or missing admin token (header Authorization: Bearer <token>)"));
    json command;
    if (request.method == "GET") {
        command = {{"command", "status"}};
    } else if (request.method == "POST") {
        command = json::parse(request.body, nullptr, false);
        if (command.is_discarded() || !command.is_object()) return answer(400, fail("the body is not a JSON object"));
    } else {
        return answer(405, fail("GET (status) or POST (a command)"));
    }
    auto pending = std::make_shared<Pending>();
    pending->command = std::move(command);
    std::future<json> result = pending->answer.get_future();
    {
        std::lock_guard lock(mutex_);
        pending_.push_back(pending);
    }
    if (result.wait_for(std::chrono::seconds(10)) != std::future_status::ready) return answer(503, fail("the server did not answer in time"));
    answer(200, result.get());
}

void AdminChannel::poll(ServerHost& server) {
    std::deque<std::shared_ptr<Pending>> work;
    {
        std::lock_guard lock(mutex_);
        work.swap(pending_);
    }
    for (auto& p : work) {
        json answer;
        try {
            answer = runAdminCommand(server, p->command);
        } catch (const std::exception& e) {
            answer = fail(e.what());
        }
        p->answer.set_value(std::move(answer));
    }
}

std::string loadAdminToken(const std::filesystem::path& file, bool* created, std::string* error) {
    if (created) *created = false;
    if (const char* env = std::getenv("ME_ADMIN_TOKEN"); env && *env) return env;
    {
        std::ifstream in(file);
        std::string line;
        if (in && std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) return line;
        }
    }
    std::random_device random;
    std::string token;
    for (int i = 0; i < 32; ++i) token += "0123456789abcdef"[random() % 16];
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::trunc);
    if (!(out << token << "\n")) {
        if (error) *error = "cannot write the admin token to " + file.string();
        return {};
    }
    if (created) *created = true;
    return token;
}

json adminRequest(const std::string& host, uint16_t port, const std::string& token, const json& command, int timeoutMs) {
    HttpRequest request;
    request.method = "POST";
    request.path = "/admin";
    request.headers = {{"Authorization", "Bearer " + token}, {"Content-Type", "application/json"}};
    request.body = command.dump();
    HttpResponse response;
    std::string error;
    if (!httpRequest(host, port, request, response, timeoutMs, &error)) return fail(error);
    json body = json::parse(response.body, nullptr, false);
    if (response.status == 401) return fail("the server refused the admin token");
    if (body.is_discarded() || !body.is_object()) return fail(std::format("the server answered HTTP {} without JSON", response.status));
    return body;
}

}  // namespace me
