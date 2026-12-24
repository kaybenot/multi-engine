#include "me/replication/ServerAdmin.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <random>
#include <sstream>

#include "me/core/Log.h"
#include "me/core/Performance.h"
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
        for (ClientId c : i->clients()) {
            json p{{"id", c}, {"entity", i->viewerOf(c)}};
            if (const PlayerAccount* a = server.accountOf(c))  // package me.auth: who the player is
                p.update({{"accountId", a->accountId}, {"displayName", a->displayName}, {"provider", a->provider}});
            players.push_back(std::move(p));
        }
        instances.push_back({{"id", i->id()},
                             {"map", i->map()},
                             {"name", i->name()},
                             {"players", std::move(players)},
                             {"locked", server.locked(i->id())},
                             {"entities", i->world().entityCount()},
                             {"awakeCells", i->simulation().awakeCount()},
                             {"tickMs", i->stats().tickMsAverage},
                             {"bytes", i->world().approximateBytes()}});
        json systems = json::object();
        i->describeSystems(systems);  // packages' systems (navigation: agents, ms per tick, ...)
        if (!systems.empty()) instances.back()["systems"] = std::move(systems);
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
        {"sessions", "sessions", "Who plays as which account (package me.auth)."},
        {"ban", "ban <player | account> [30m | 12h | 7d] [reason]", "Bans an account (forever without a duration) and kicks it where it plays (package me.auth)."},
        {"unban", "unban <account>", "Lifts a ban (package me.auth)."},
        {"bans", "bans", "Every ban (package me.auth)."},
        {"performance", "perf", "Performance statistics: tick time and rate, entities, players, memory (the last 5 seconds)."},
        {"help", "help", "This list."},
        {"quit", "quit", "Stops the server (console only)."},
    };
    return list;
}

json runAdminCommand(ServerHost& server, const json& command) {
    if (!command.is_object()) return fail("a command is a JSON object: {\"command\": \"status\"}");
    const std::string name = stringArgument(command, "command");
    if (name == "status" || name == "list_instances") return status(server);
    if (name == "performance") {
        const uint32_t frames = perf::framesIn(5.0);
        json stats = json::object();
        for (uint32_t i = 0; i < perf::count(); ++i) {
            perf::Stats s;
            const perf::MetricInfo& info = perf::info(static_cast<perf::MetricId>(i));
            if (!perf::stats(static_cast<perf::MetricId>(i), frames, s) || (s.max == 0 && s.min == 0)) continue;
            stats[info.name] = {{"unit", perf::unitName(info.unit)}, {"group", info.group}, {"average", s.average}, {"p95", s.p95},
                                {"p99", s.p99}, {"max", s.max}};
        }
        return {{"ok", true}, {"summary", perf::summary(frames)}, {"stats", std::move(stats)}};
    }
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
    if (name == "sessions" || name == "ban" || name == "unban" || name == "bans") {
        // Accounts and bans are the authenticator's (package me.auth).
        IServerAuthenticator* auth = server.authenticator();
        const std::string answer = auth ? auth->adminCommand(command.dump()) : std::string();
        if (answer.empty()) return fail("this server has no sign-in (package me.auth is not enabled)");
        json parsed = json::parse(answer, nullptr, false);
        return parsed.is_object() ? parsed : fail("a broken answer from the authenticator");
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
    if (verb == "perf" || verb == "performance") return json{{"command", "performance"}};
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
    if (verb == "sessions" || verb == "bans") return json{{"command", verb}};
    if (verb == "unban") {
        if (words.size() < 2) return usage("unban");
        return json{{"command", "unban"}, {"account", words[1]}};
    }
    if (verb == "ban") {
        if (words.size() < 2) return usage("ban");
        // A number (or #3) is a connected player; anything else an account id ("steam:7656...").
        const std::string& who = words[1];
        const bool player = who.size() > (who[0] == '#' ? 1u : 0u) &&
                            std::all_of(who.begin() + (who[0] == '#' ? 1 : 0), who.end(), [](char c) { return c >= '0' && c <= '9'; });
        json c{{"command", "ban"}, {player ? "player" : "account", player && who[0] == '#' ? who.substr(1) : who}, {"by", "console"}};
        size_t next = 2;
        if (words.size() > 2 && words[2].size() >= 2 && words[2][0] >= '0' && words[2][0] <= '9' &&
            std::string_view("smhdw").find(words[2].back()) != std::string_view::npos) {
            c["duration"] = words[2];
            next = 3;
        }
        std::string reason;
        for (size_t i = next; i < words.size(); ++i) reason += (reason.empty() ? "" : " ") + words[i];
        c["reason"] = reason;
        return c;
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
    if (name == "performance") {
        std::string out = answer.value("summary", std::string()) + "\n";
        for (const auto& [metric, s] : answer["stats"].items())
            out += std::format("  {:<28} avg {:>10.2f}  p95 {:>10.2f}  p99 {:>10.2f}  max {:>10.2f} {}\n", metric, s.value("average", 0.0),
                               s.value("p95", 0.0), s.value("p99", 0.0), s.value("max", 0.0), s.value("unit", std::string()));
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
            for (const auto& p : i["players"]) {
                const std::string account = p.value("accountId", std::string());
                players += std::format("{}{} (entity {}{})", players.empty() ? "" : ", ", p.value("id", 0u), p.value("entity", 0u),
                                       account.empty() ? std::string() : ", " + p.value("displayName", std::string()) + " " + account);
            }
            if (!players.empty()) out += "        players: " + players + "\n";
        }
        return out;
    }
    if (name == "create_instance") return "opened " + answer.value("name", std::string()) + "\n";
    if (name == "sessions") {
        std::string out = std::format("{} player(s) signed in, {} being verified; sign-in:", answer["sessions"].size(), answer.value("verifying", 0));
        for (const auto& p : answer["providers"]) out += " " + p.get<std::string>();
        out += "\n";
        for (const auto& s : answer["sessions"])
            out += std::format("  {:>5}  {:<40} {:<24} {}\n", s.value("player", 0u), s.value("accountId", std::string()), s.value("displayName", std::string()),
                               s.value("provider", std::string()));
        return out;
    }
    if (name == "bans") {
        std::string out = std::format("{} ban(s)\n", answer["bans"].size());
        for (const auto& b : answer["bans"])
            out += std::format("  {:<40} {:<26} {}{}\n", b.value("accountId", std::string()),
                               b["until"].is_string() ? "until " + b["until"].get<std::string>().substr(0, 16) : std::string("forever"),
                               b.value("reason", std::string()), b.value("active", true) ? "" : " (ended)");
        return out;
    }
    if (name == "ban") return "banned " + answer["ban"].value("accountId", std::string()) + "\n";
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
    {
        std::lock_guard lock(mutex_);
        stopping_ = false;
    }
    return http_.start(settings.port, [this](const HttpRequest& r, HttpConnection& c) { handle(r, c); }, error, settings.bindAddress);
}

void AdminChannel::stop() {
    {  // first the commands nobody will answer any more: http_.stop() waits for their connections
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& p : pending_) p->answer.set_value(fail("the server is stopping"));
        pending_.clear();
    }
    http_.stop();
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
        if (stopping_) return answer(503, fail("the server is stopping"));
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
