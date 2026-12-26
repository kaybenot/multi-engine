// Saved games: the files (me/runtime/SaveGames.h) and what a ServerHost puts into them.
#include "me/runtime/SaveGames.h"
#include "me/core/EngineVersion.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "me/assets/Scene.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Version.h"
#include "me/replication/ServerHost.h"

namespace me {
namespace fs = std::filesystem;
using nlohmann::json;

// ---------------------------------------------------------------- files

namespace {
fs::path& folderRef() {
    static fs::path folder;
    return folder;
}

uint64_t& schemaRef() {
    static uint64_t schema = 0;
    return schema;
}

fs::path bakPath(const fs::path& file) { return fs::path(file.native() + fs::path(".bak").native()); }

// Line 1: header, line 2: state. Only the header is parsed when state is null.
bool readFile(const fs::path& file, json* header, json* state, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    std::string line;
    if (!std::getline(in, line)) {
        if (error) *error = file.string() + ": empty";
        return false;
    }
    json h = json::parse(line, nullptr, false);
    if (!h.is_object() || h.value("format", std::string()) != "mesave") {
        if (error) *error = file.string() + ": not a saved game";
        return false;
    }
    if (state) {
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        json s = json::parse(body, nullptr, false);
        if (!s.is_object()) {
            if (error) *error = file.string() + ": the saved state is damaged";
            return false;
        }
        *state = std::move(s);
    }
    if (header) *header = std::move(h);
    return true;
}
}  // namespace

json SaveGameInfo::toJson() const {
    return {{"slot", slot},         {"title", title},           {"date", date},
            {"map", map},           {"engineVersion", engineVersion}, {"schemaHash", std::format("{:016x}", schemaHash)},
            {"simulationTime", simulationTime}, {"thumbnail", thumbnail}, {"sameVersion", sameVersion}, {"bytes", bytes}};
}

void setSaveGameSchema(uint64_t schemaHash) { schemaRef() = schemaHash; }
void setSaveGameFolder(const fs::path& folder) { folderRef() = folder; }
const fs::path& saveGameFolder() { return folderRef(); }

bool isValidSlotName(std::string_view slot) {
    if (slot.empty() || slot.size() > 64 || slot.front() == ' ' || slot.back() == ' ' || slot.front() == '.' || slot.back() == '.')
        return false;
    for (char ch : slot) {
        const auto c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == ' ')) return false;
    }
    return true;
}

fs::path saveGamePath(std::string_view slot) { return saveGameFolder() / (std::string(slot) + kSaveGameExtension); }

bool writeSaveGame(std::string_view slot, const json& header, const json& state, std::string* error) {
    if (!isValidSlotName(slot)) {
        if (error) *error = "invalid slot name '" + std::string(slot) + "' (letters, digits, - _ . and spaces)";
        return false;
    }
    if (saveGameFolder().empty()) {
        if (error) *error = "no folder for saved games";
        return false;
    }
    // One write at a time: every save of a slot goes through the same .tmp file.
    static std::mutex writing;
    std::lock_guard lock(writing);
    std::error_code ec;
    fs::create_directories(saveGameFolder(), ec);
    const fs::path file = saveGamePath(slot);
    const fs::path temp = fs::path(file.native() + fs::path(".tmp").native());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + temp.string();
            return false;
        }
        // (replace: a text field may hold bytes that are not UTF-8; the save must not fail because of it)
        const auto text = [](const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
        out << text(header) << '\n' << text(state) << '\n';
        out.flush();
        if (!out) {
            if (error) *error = "cannot write " + temp.string() + " (disk full?)";
            return false;
        }
    }
    // the previous version stays as .bak; the new one replaces the file in one step
    if (fs::exists(file, ec)) fs::copy_file(file, bakPath(file), fs::copy_options::overwrite_existing, ec);
    fs::rename(temp, file, ec);
    if (ec) {
        if (error) *error = "cannot replace " + file.string() + ": " + ec.message();
        fs::remove(temp, ec);
        return false;
    }
    return true;
}

bool readSaveGame(std::string_view slot, json* header, json* state, std::string* error) {
    if (!isValidSlotName(slot)) {
        if (error) *error = "invalid slot name '" + std::string(slot) + "'";
        return false;
    }
    const fs::path file = saveGamePath(slot);
    std::string why;
    if (readFile(file, header, state, &why)) return true;
    std::error_code ec;
    if (fs::exists(bakPath(file), ec) && readFile(bakPath(file), header, state, nullptr)) {
        logWarn("saved game {}: {}; the previous version (.bak) was loaded", slot, why);
        return true;
    }
    if (error) *error = fs::exists(file, ec) ? why : "no saved game '" + std::string(slot) + "'";
    return false;
}

bool saveGameExists(std::string_view slot) {
    std::error_code ec;
    return isValidSlotName(slot) && (fs::exists(saveGamePath(slot), ec) || fs::exists(bakPath(saveGamePath(slot)), ec));
}

bool deleteSaveGame(std::string_view slot) {
    if (!isValidSlotName(slot)) return false;
    std::error_code ec;
    const fs::path file = saveGamePath(slot);
    const bool removed = fs::remove(file, ec);
    fs::remove(bakPath(file), ec);
    return removed;
}

fs::path setAsideSaveGame(std::string_view slot) {
    if (!isValidSlotName(slot)) return {};
    std::error_code ec;
    fs::path kept;
    for (const fs::path& file : {saveGamePath(slot), bakPath(saveGamePath(slot))}) {
        if (!fs::exists(file, ec)) continue;
        fs::path aside = fs::path(file.native() + fs::path(".unreadable").native());
        for (int n = 2; fs::exists(aside, ec); ++n) aside = fs::path(file.native() + fs::path(".unreadable" + std::to_string(n)).native());
        fs::rename(file, aside, ec);
        if (!ec && kept.empty()) kept = aside;
    }
    return kept;
}

std::vector<SaveGameInfo> listSaveGames() {
    std::vector<SaveGameInfo> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(saveGameFolder(), ec)) {
        if (entry.path().extension() != kSaveGameExtension) continue;
        const std::string slot = entry.path().stem().string();
        if (!isValidSlotName(slot)) continue;
        json header;
        if (!readSaveGame(slot, &header, nullptr, nullptr)) continue;
        SaveGameInfo info;
        info.slot = slot;
        info.title = header.value("title", std::string());
        info.date = header.value("date", std::string());
        info.map = header.value("map", std::string());
        info.engineVersion = header.value("engineVersion", std::string());
        info.schemaHash = std::strtoull(header.value("schemaHash", std::string("0")).c_str(), nullptr, 16);
        info.simulationTime = header.value("simulationTime", 0.0);
        info.thumbnail = header.contains("thumbnail") && header["thumbnail"].is_string() && !header["thumbnail"].get<std::string>().empty();
        info.sameVersion = schemaRef() == 0 || info.schemaHash == schemaRef();
        info.bytes = static_cast<uint64_t>(entry.file_size(ec));
        out.push_back(std::move(info));
    }
    // newest first (ISO dates sort as text); the same date: by slot
    std::sort(out.begin(), out.end(), [](const SaveGameInfo& a, const SaveGameInfo& b) { return a.date != b.date ? a.date > b.date : a.slot < b.slot; });
    return out;
}

std::string latestSaveGame() {
    const auto list = listSaveGames();
    return list.empty() ? std::string() : list.front().slot;
}

std::string utcTimestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return text;
}

// ---------------------------------------------------------------- the state of a server

namespace {
// Another version of the game: what the saved worlds have that this one does not know. Loading skips it
// (components by name, fields by name, as in scenes); each difference is reported once.
void checkSavedComponents(const json& state, const ComponentRegistry& registry, std::vector<std::string>& notes) {
    std::set<std::string> seen;
    auto check = [&](const json& world) {
        if (!world.is_object() || !world.contains("entities") || !world["entities"].is_array()) return;
        for (const json& e : world["entities"]) {
            if (!e.is_object() || !e.contains("components") || !e["components"].is_object()) continue;
            for (const auto& [name, fields] : e["components"].items()) {
                const ComponentDesc* desc = registry.find(name);
                if (!desc) {
                    if (seen.insert(name).second) notes.push_back("component " + name + " is not in this version of the game: skipped");
                    continue;
                }
                if (!fields.is_object()) continue;
                for (const auto& [field, value] : fields.items()) {
                    const bool known = std::any_of(desc->fields.begin(), desc->fields.end(), [&](const FieldDesc& f) { return f.name == field; });
                    if (!known && seen.insert(name + "." + field).second)
                        notes.push_back("field " + name + "." + field + " is not in this version of the game: skipped");
                }
            }
        }
    };
    if (state.contains("global")) check(state["global"]);
    for (const json& i : state.value("instances", json::array()))
        if (i.is_object() && i.contains("world")) check(i["world"]);
}
}  // namespace

json ServerHost::saveHeader(std::string_view slot, const json& extra) const {
    json h = extra.is_object() ? extra : json::object();
    h["format"] = "mesave";
    h["version"] = kSaveGameVersion;
    h["slot"] = std::string(slot);
    h["date"] = utcTimestamp();
    h["engineVersion"] = kEngineVersion;
    h["schemaHash"] = std::format("{:016x}", components_.schemaHash());
    // where the (first) player is, and how long the game has run
    std::string map;
    for (const auto& [conn, c] : connections_)
        if (c.welcomed && !c.inTransit)
            if (const MapInstance* i = const_cast<ServerHost*>(this)->instance(c.instance)) {
                map = i->map();
                break;
            }
    double simulated = 0;
    for (const auto& i : instances_) simulated = std::max(simulated, i->simulationTime());
    if (map.empty() && !instances_.empty()) map = instances_.front()->map();
    h["map"] = map;
    h["simulationTime"] = simulated;
    return h;
}

json ServerHost::captureState() const {
    // who is who: client -> account (players without one cannot be found again)
    std::unordered_map<ClientId, std::string> accounts;
    for (const auto& [conn, c] : connections_)
        if (c.welcomed && c.hasAccount && !c.account.accountId.empty()) accounts[c.id] = c.account.accountId;

    json instances = json::array();
    for (const auto& i : instances_) {
        const World& world = i->world();
        json owners = json::array();
        world.forEachEntity([&](EntityId e) {
            if (auto it = accounts.find(world.owner(e)); it != accounts.end()) owners.push_back(json::array({e, it->second}));
        });
        auto slot = slots_.find(i->id());
        instances.push_back({{"id", i->id()},
                             {"map", i->map()},
                             {"group", slot != slots_.end() ? slot->second.group : 0},
                             {"locked", slot != slots_.end() && slot->second.locked},
                             {"simulationTime", i->simulationTime()},
                             {"world", scene::saveWorld(world, true, true)},
                             {"owners", std::move(owners)}});
    }
    json players = json::array();
    for (const auto& [conn, c] : connections_) {
        auto account = accounts.find(c.id);
        if (account == accounts.end()) continue;
        json p = {{"account", account->second}};
        // where the player is (or is going), and its entity there
        if (const MapInstance* i = const_cast<ServerHost*>(this)->instance(c.instance)) {
            p["instance"] = i->id();
            const EntityId viewer = c.inTransit ? kInvalidEntity : i->viewerOf(c.id);
            if (viewer != kInvalidEntity) p["entity"] = viewer;
        }
        players.push_back(std::move(p));
    }
    // players a loaded game still waits for keep their place
    for (const auto& [account, r] : restores_) {
        bool connected = false;
        for (const auto& [id, a] : accounts) connected |= a == account;
        if (connected) continue;
        json p = {{"account", account}, {"instance", r.instance}};
        if (r.entity != kInvalidEntity) p["entity"] = r.entity;
        players.push_back(std::move(p));
    }
    return {{"tick", tick_},
            {"timeScale", timeScale_.load()},
            {"nextInstanceId", nextInstanceId_.load()},
            {"global", scene::saveWorld(processWorld_, true, true)},
            {"instances", std::move(instances)},
            {"players", std::move(players)}};
}

bool ServerHost::restoreState(const json& state, std::vector<std::string>* warnings) {
    if (!state.is_object() || !state.contains("instances") || !state["instances"].is_array()) {
        if (warnings) warnings->push_back("not a saved game state");
        return false;
    }
    if (deferred()) {
        logError("restoreState is called between ticks only");
        return false;
    }
    std::vector<std::string> local;
    std::vector<std::string>& notes = warnings ? *warnings : local;
    checkSavedComponents(state, components_, notes);
    // Everyone leaves their instance (game code sees them go), then the instances close.
    for (auto& [conn, c] : connections_) {
        if (!c.welcomed) continue;
        if (MapInstance* from = c.inTransit ? nullptr : instance(c.instance); from && from->hasMember(c.id)) from->depart(c.id);
        c.carried = nullptr;
        c.instance = kNoMapInstance;
        c.inTransit = false;
    }
    closeAllInstances();
    travellers_.clear();
    restores_.clear();

    // the global world (global game code keeps running: its state is in this world)
    {
        std::vector<EntityId> all;
        processWorld_.forEachEntity([&](EntityId e) { all.push_back(e); });
        for (EntityId e : all) processWorld_.destroy(e);
        if (state.contains("global")) scene::loadWorld(processWorld_, state["global"], nullptr, &notes, true);
    }
    // the instances, with their saved worlds (the setup callback loads them instead of the maps' scenes)
    MapInstanceId highest = 0;
    std::unordered_map<std::string, std::vector<std::pair<MapInstanceId, EntityId>>> owned;
    for (const json& saved : state["instances"]) {
        const MapInstanceId id = saved.value("id", MapInstanceId{0});
        const std::string map = saved.value("map", std::string("Main"));
        if (id == kNoMapInstance || instance(id)) {
            notes.push_back("saved instance without a usable id skipped (" + map + ")");
            continue;
        }
        if (maps_ && !maps_->find(map)) {
            notes.push_back("the saved game has map " + map + ", which this game does not have: skipped");
            continue;
        }
        static const json kEmptyWorld = json{{"version", scene::kVersion}, {"entities", json::array()}};
        MapInstance& i = createInstance(id, map, saved.value("group", uint64_t{0}), saved.contains("world") ? &saved["world"] : &kEmptyWorld);
        i.setSimulationTime(saved.value("simulationTime", 0.0));
        if (saved.value("locked", false)) slots_[id].locked = true;
        highest = std::max(highest, id);
        for (const json& o : saved.value("owners", json::array()))
            if (o.is_array() && o.size() == 2 && o[0].is_number_unsigned() && o[1].is_string())
                owned[o[1].get<std::string>()].emplace_back(id, o[0].get<EntityId>());
    }
    nextInstanceId_ = std::max<MapInstanceId>({nextInstanceId_.load(), highest + 1, state.value("nextInstanceId", MapInstanceId{1})});
    if (state.contains("timeScale")) setTimeScale(state.value("timeScale", 1.0f));
    for (const json& p : state.value("players", json::array())) {
        const std::string account = p.value("account", std::string());
        if (account.empty()) continue;
        Restore r;
        r.instance = p.value("instance", MapInstanceId{0});
        r.entity = p.value("entity", kInvalidEntity);
        if (auto it = owned.find(account); it != owned.end()) r.owned = std::move(it->second);
        restores_[account] = std::move(r);
    }
    // Everyone (still connected) goes to their saved place, or where new players start.
    const MapDefinition* start = maps_ ? maps_->defaultMap() : nullptr;
    if (instances_.empty()) createInstance(start ? start->name : std::string("Main"));
    for (auto& [conn, c] : connections_) {
        if (!c.welcomed || c.rejected) continue;
        MapInstance* target = nullptr;
        if (auto it = restores_.find(c.account.accountId); c.hasAccount && it != restores_.end()) target = instance(it->second.instance);
        c.restoring = true;  // without a saved place: a new player (OnPlayerConnected)
        if (!target) target = start ? placeFor(start->name, c.id) : defaultInstance();
        if (!target) {
            kick(c.id, "the saved game has no map to go to");
            continue;
        }
        sendChangeMap(c, *target);
    }
    for (const auto& n : notes) logWarn("saved game: {}", n);
    logInfo("saved game loaded: {} instance(s), {} player(s) with a saved place", instances_.size(), restores_.size());
    return true;
}

void ServerHost::restorePlayer(Connection& c, MapInstance& to) {
    auto it = c.hasAccount ? restores_.find(c.account.accountId) : restores_.end();
    if (it == restores_.end()) {
        to.addMember(c.id);  // not in the saved game: a new player
        return;
    }
    const Restore r = std::move(it->second);
    restores_.erase(it);
    // what the player owned, wherever it is (new client id, same account)
    for (const auto& [instanceId, entity] : r.owned)
        if (MapInstance* i = instance(instanceId); i && i->world().alive(entity)) i->world().setOwner(entity, c.id);
    const EntityId entity = r.instance == to.id() && to.world().alive(r.entity) ? r.entity : kInvalidEntity;
    if (entity == kInvalidEntity) {
        to.addMember(c.id);  // their entity is gone: game code spawns a new one
        return;
    }
    to.world().setOwner(entity, c.id);
    to.arrive(c.id, entity);  // game code: OnPlayerArrived(player, entity)
}

// ---------------------------------------------------------------- requests of game code

struct ServerHost::Job {
    bool load = false;
    std::string slot;
    json header;
    json state;              // what is written / what was read
    std::future<std::string> work;  // the file (worker thread): "" = ok, else the error
    bool applied = false;    // a load: restored into the server
    int status = 0;          // 0 pending, 1 done, -1 failed
    std::string error;
};

void ServerHost::startSave(std::shared_ptr<Job> job) {
    finishStarts();  // a map that is starting: as if it had been there before
    job->state = captureState();
    job->header = saveHeader(job->slot, job->header);
    // Saves of one slot asked for shortly after each other are written on worker threads that may finish in any order: one
    // whose newer save is written already leaves it alone (that one has everything this one would).
    static std::atomic<uint64_t> saves{0};
    job->work = runAsync([job, order = ++saves] {
        static std::mutex mutex;
        static std::map<fs::path, uint64_t> written;
        std::string error;
        std::lock_guard lock(mutex);
        uint64_t& newest = written[saveGamePath(job->slot)];
        if (newest > order) return error;
        if (writeSaveGame(job->slot, job->header, job->state, &error)) newest = order;
        return error;
    });
}

uint64_t ServerHost::requestSave(std::string slot, json header) {
    if (!isValidSlotName(slot)) {
        logError("SaveGames: invalid slot name '{}' (letters, digits, - _ . and spaces)", slot);
        return 0;
    }
    auto job = std::make_shared<Job>();
    job->slot = std::move(slot);
    job->header = std::move(header);
    uint64_t token;
    {
        std::lock_guard lock(jobsMutex_);
        token = nextJob_++;
        jobs_[token] = job;
    }
    // The state is taken between ticks: now, or right after the tick that asked.
    if (auto* later = deferred()) later->push_back([this, job] { startSave(job); });
    else startSave(job);
    return token;
}

uint64_t ServerHost::requestLoad(std::string slot) {
    if (!isValidSlotName(slot)) {
        logError("SaveGames: invalid slot name '{}'", slot);
        return 0;
    }
    auto job = std::make_shared<Job>();
    job->load = true;
    job->slot = std::move(slot);
    job->work = runAsync([job] {
        std::string error;
        return readSaveGame(job->slot, &job->header, &job->state, &error) ? std::string() : error;
    });
    std::lock_guard lock(jobsMutex_);
    const uint64_t token = nextJob_++;
    jobs_[token] = job;
    return token;
}

int ServerHost::requestStatus(uint64_t token, std::string* error) {
    std::lock_guard lock(jobsMutex_);
    auto it = jobs_.find(token);
    if (it == jobs_.end()) {
        if (error) *error = "unknown request";
        return -1;
    }
    Job& job = *it->second;
    if (job.status == 0 && !job.load && job.work.valid() && job.work.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        job.error = job.work.get();
        job.status = job.error.empty() ? 1 : -1;
    }
    if (job.status != 0) {
        if (error) *error = job.error;
        const int status = job.status;
        jobs_.erase(it);  // asked and answered
        return status;
    }
    return 0;
}

void ServerHost::runJobs() {
    std::vector<std::shared_ptr<Job>> ready;
    {
        std::lock_guard lock(jobsMutex_);
        for (auto& [token, job] : jobs_)
            if (job->load && !job->applied && job->work.valid() && job->work.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                ready.push_back(job);
    }
    for (const auto& job : ready) {
        std::string error = job->work.get();
        job->applied = true;
        if (error.empty()) {
            const std::string saved = job->header.value("schemaHash", std::string());
            if (saved != std::format("{:016x}", components_.schemaHash()))
                logWarn("saved game {}: saved with other components (another version of the game): fields are matched by name", job->slot);
            std::vector<std::string> warnings;
            if (!restoreState(job->state, &warnings)) error = warnings.empty() ? "cannot load" : warnings.front();
        }
        std::lock_guard lock(jobsMutex_);
        job->error = error;
        job->status = error.empty() ? 1 : -1;
        job->state = nullptr;
    }
}

}  // namespace me
