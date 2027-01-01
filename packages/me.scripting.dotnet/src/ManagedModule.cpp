#include "me/scripting/ManagedModule.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Curve.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/maps/Preload.h"
#include "me/runtime/LoadingScreen.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/SaveGames.h"
#include "me/runtime/Session.h"
#include "me/scripting/DotNetHost.h"
#include "me/world/Builtins.h"
#include "me/world/Spline.h"
#include "ManagedAuth.h"

namespace me {

#ifdef __EMSCRIPTEN__
constexpr bool kWebHosted = true;  // .NET runs first and hosts the engine (DotNetHost::registerFunction)
#else
constexpr bool kWebHosted = false;
#endif

namespace {
// C# game code: every world's systems, handlers and events per frame
perf::MetricId scriptsMetric() {
    static const perf::MetricId id = perf::metric("Scripts: C# systems", perf::Unit::Milliseconds, perf::Kind::Time, "Scripts");
    return id;
}
}  // namespace

namespace {
// C# assemblies of the enabled packages for the next Init ("\n"-separated paths).
std::string& packageAssemblyList() {
    static std::string list;
    return list;
}
}  // namespace

namespace {

DotNetHost& host() {
    // The CLR lives for the whole process, and so does its host context: never destroyed. hostfxr is loaded after this
    // object is made, so at exit its own statics are gone before a static host's destructor would call hostfxr_close
    // (on Linux: "Invalid host context handle marker", then a double free as the process ends).
    static DotNetHost* h = new DotNetHost;
    return *h;
}

std::span<const uint8_t> bytes(const uint8_t* data, uint32_t length) { return {data, length}; }

ComponentDesc describe(const char* name, uint32_t size, const abi::NativeFieldDesc* fields, uint32_t count, const void* defaults) {
    ComponentDesc d;
    d.name = name ? name : "";
    d.size = size;
    if (defaults) d.defaults.assign(static_cast<const uint8_t*>(defaults), static_cast<const uint8_t*>(defaults) + size);
    for (uint32_t i = 0; i < count; ++i) {
        FieldDesc f;
        f.name = fields[i].name;
        f.offset = fields[i].offset;
        f.size = fields[i].size;
        f.kind = static_cast<FieldKind>(fields[i].kind);
        f.mode = static_cast<SyncMode>(fields[i].mode);
        f.quantBits = fields[i].quantBits;
        f.quantMin = fields[i].quantMin;
        f.quantMax = fields[i].quantMax;
        f.flags = fields[i].flags;
        d.fields.push_back(std::move(f));
    }
    return d;
}

EventBus& eventsOf(void* world) { return static_cast<World*>(world)->events(); }

// A text for C#: as much as fits into the buffer (no terminator needed: the length is returned).
uint32_t copyText(const std::string& text, char* buffer, uint32_t capacity) {
    if (buffer && capacity) std::memcpy(buffer, text.data(), std::min<size_t>(capacity, text.size()));
    return static_cast<uint32_t>(text.size());
}

// ---------------------------------------------------------------- C ABI exposed to C#

const void* g_editorApi = nullptr;

const abi::NativeApi& nativeApi() {
    static const abi::NativeApi api = [] {
        abi::NativeApi a{};
        a.structSize = sizeof(abi::NativeApi);
        a.version = abi::kApiVersion;

        a.log = [](int32_t level, const char* msg) {
            logMessage(static_cast<LogLevel>(std::clamp(level, 0, 3)), msg ? msg : "");
        };

        a.registerComponent = [](void* reg, const char* name, uint32_t size, const abi::NativeFieldDesc* fields,
                                 uint32_t count, const void* defaults) -> int32_t {
            ComponentRegistry* registry = static_cast<ComponentRegistry*>(reg);
            // A C# mirror of a component a package registered in C++ (Transform, Model, Collider, ...):
            // the C++ description is the real one, the sizes must agree.
            if (const ComponentDesc* existing = registry->findRegistered(name)) {
                if (existing->size == size) return 1;
                logError("C# component {} has {} bytes, the engine's has {}: rebuild the engine's C#", name, size, existing->size);
                return 0;
            }
            return registry->add(describe(name, size, fields, count, defaults)) ? 1 : 0;
        };
        a.registerRpc = [](void* reg, const char* name, uint32_t id, int32_t direction) -> int32_t {
            RpcDesc d;
            d.name = name;
            d.id = id;
            d.direction = static_cast<RpcDirection>(direction);
            return static_cast<RpcRegistry*>(reg)->add(std::move(d)) ? 1 : 0;
        };

        a.componentId = [](void* world, const char* name) -> int32_t {
            ComponentId id = static_cast<World*>(world)->registry().idOf(name);
            return id == kInvalidComponent ? -1 : id;
        };
        a.createEntity = [](void* world) -> uint32_t { return static_cast<World*>(world)->create(); };
        a.destroyEntity = [](void* world, uint32_t e) { static_cast<World*>(world)->destroy(e); };
        a.isAlive = [](void* world, uint32_t e) -> int32_t { return static_cast<World*>(world)->alive(e) ? 1 : 0; };
        a.getComponent = [](void* world, uint32_t e, int32_t c) -> void* {
            return c < 0 ? nullptr : static_cast<World*>(world)->get(static_cast<ComponentId>(c), e);
        };
        a.addComponent = [](void* world, uint32_t e, int32_t c) -> void* {
            return c < 0 ? nullptr : static_cast<World*>(world)->add(static_cast<ComponentId>(c), e);
        };
        a.removeComponent = [](void* world, uint32_t e, int32_t c) {
            if (c >= 0) static_cast<World*>(world)->remove(static_cast<ComponentId>(c), e);
        };
        a.query = [](void* world, int32_t c, uint32_t* out, uint32_t capacity) -> uint32_t {
            if (c < 0) return 0;
            const auto& list = static_cast<World*>(world)->entitiesWith(static_cast<ComponentId>(c));
            uint32_t n = std::min<uint32_t>(capacity, static_cast<uint32_t>(list.size()));
            if (n && out) std::memcpy(out, list.data(), n * sizeof(uint32_t));
            return static_cast<uint32_t>(list.size());
        };
        a.setOwner = [](void* world, uint32_t e, uint32_t client) { static_cast<World*>(world)->setOwner(e, client); };
        a.getOwner = [](void* world, uint32_t e) -> uint32_t { return static_cast<World*>(world)->owner(e); };

        a.serverSend = [](void* s, uint32_t client, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            static_cast<MapInstance*>(s)->sendRpc(client, rpc, bytes(data, len), rel != 0);
        };
        a.serverSendNearby = [](void* s, uint32_t e, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            static_cast<MapInstance*>(s)->sendRpcNearby(e, rpc, bytes(data, len), rel != 0);
        };
        a.serverBroadcast = [](void* s, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            static_cast<MapInstance*>(s)->broadcastRpc(rpc, bytes(data, len), rel != 0);
        };
        a.serverSetViewer = [](void* s, uint32_t client, uint32_t e) { static_cast<MapInstance*>(s)->setViewer(client, e); };
        a.serverViewerOf = [](void* s, uint32_t client) -> uint32_t { return static_cast<MapInstance*>(s)->viewerOf(client); };
        a.serverTick = [](void* s) -> uint32_t { return static_cast<MapInstance*>(s)->currentTick(); };
        a.serverKick = [](void* s, uint32_t client, const char* reason) {
            static_cast<MapInstance*>(s)->kick(client, reason ? reason : "");
        };

        a.clientSend = [](void* c, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            static_cast<ClientHost*>(c)->sendRpc(rpc, bytes(data, len), rel != 0);
        };
        a.clientId = [](void* c) -> uint32_t { return static_cast<ClientHost*>(c)->id(); };
        a.clientSampleTransform = [](void* c, uint32_t e, float* pos, float* rotation) -> int32_t {
            Transform t;
            if (!static_cast<ClientHost*>(c)->sampleTransform(e, t)) return 0;
            std::memcpy(pos, &t.position, sizeof(t.position));
            std::memcpy(rotation, &t.rotation, sizeof(t.rotation));
            return 1;
        };
        a.instantiate = [](void* world, uint64_t prefab, const float* pos, const float* rotation) -> uint32_t {
            AssetDatabase* assets = activeAssets();
            if (!assets) {
                logError("Instantiate: no project assets loaded");
                return kInvalidEntity;
            }
            std::string error;
            EntityId e = scene::instantiatePrefab(*static_cast<World*>(world), *assets, prefab, worldPosition(pos),
                                                     Quat{rotation[0], rotation[1], rotation[2], rotation[3]}, &error);
            if (e == kInvalidEntity) logError("Instantiate: {}", error);
            return e;
        };
        a.clientInput = [](void* c) -> void* { return &static_cast<ClientHost*>(c)->input(); };
        a.clientSetMoveIntent = [](void* c, float x, float z, int32_t jump, int32_t hasFacing, float facing) {
            static_cast<ClientHost*>(c)->setMoveIntent(x, z, jump != 0, hasFacing != 0 ? &facing : nullptr);
        };
        a.profileActive = []() -> int32_t { return profiling::sink() ? 1 : 0; };
        a.profileName = [](const char* name) { return profiling::intern(name ? name : "?"); };
        a.profileBegin = [](const char* name) {
            if (profiling::Sink* s = profiling::sink()) s->begin(name);
        };
        a.profileEnd = []() {
            if (profiling::Sink* s = profiling::sink()) s->end();
        };

        a.eventRegister = [](void* world, const char* name, uint32_t size, const abi::NativeFieldDesc* fields, uint32_t count,
                             const void* defaults) -> int32_t {
            return eventsOf(world).registerType(describe(name, size, fields, count, defaults));
        };
        a.eventChannel = [](void* world, int32_t type) -> const void* {
            return type < 0 ? nullptr : eventsOf(world).channel(static_cast<uint32_t>(type));
        };
        a.eventPending = [](void* world) -> const uint32_t* { return eventsOf(world).pendingCounter(); };
        a.eventEmit = [](void* world, int32_t type, const void* data, const char* source) {
            if (type >= 0) eventsOf(world).emit(static_cast<uint32_t>(type), data, source);
        };
        a.eventSubscribe = [](void* world, int32_t type, void (*callback)(int64_t, const void*), int64_t user,
                              const char* name) -> uint64_t {
            if (type < 0 || !callback) return 0;
            return eventsOf(world).subscribe(
                static_cast<uint32_t>(type), [callback, user](const void* e) { callback(user, e); }, name ? name : "C#");
        };
        a.eventAddReader = [](void* world, int32_t type, const char* name) -> uint64_t {
            return type < 0 ? 0 : eventsOf(world).addReader(static_cast<uint32_t>(type), name ? name : "C#");
        };
        a.eventUnsubscribe = [](void* world, uint64_t id) { eventsOf(world).unsubscribe(id); };
        a.eventDispatch = [](void* world) { eventsOf(world).dispatch(); };
        a.packageAssemblies = []() -> const char* { return packageAssemblyList().c_str(); };
        a.editorApi = []() -> const void* { return g_editorApi; };
        a.serverProcess = [](void* s) -> void* { return &static_cast<MapInstance*>(s)->host(); };
        a.serverMap = [](void* s, uint32_t* instance) -> const char* {
            const MapInstance* i = static_cast<MapInstance*>(s);
            if (instance) *instance = i->id();
            return i->map().c_str();
        };
        a.mapsTransfer = [](void* p, uint32_t client, const char* map, uint64_t group, uint32_t instance, const char* spawn) -> int32_t {
            IInstanceHost* process = static_cast<IInstanceHost*>(p);
            const std::string point = spawn ? spawn : "";
            if (instance) return process->transferTo(client, instance, point) ? 1 : 0;
            return process->transfer(client, map ? map : "", group, point) ? 1 : 0;
        };
        a.mapsInstances = [](void* p, abi::NativeInstanceInfo* out, uint32_t capacity) -> uint32_t {
            const auto list = static_cast<IInstanceHost*>(p)->instanceSummaries();
            for (uint32_t i = 0; i < capacity && i < list.size(); ++i) {
                abi::NativeInstanceInfo& o = out[i];
                o = abi::NativeInstanceInfo{};
                o.id = list[i].id;
                o.players = list[i].players;
                o.group = list[i].group;
                o.locked = list[i].locked ? 1 : 0;
                std::strncpy(o.map, list[i].map.c_str(), sizeof(o.map) - 1);
            }
            return static_cast<uint32_t>(list.size());
        };
        a.mapsOpen = [](void* p, const char* map) -> uint32_t { return static_cast<IInstanceHost*>(p)->openInstance(map ? map : ""); };
        a.mapsClose = [](void* p, uint32_t instance) { static_cast<IInstanceHost*>(p)->closeInstance(instance); };
        a.mapsSetLocked = [](void* p, uint32_t instance, int32_t locked) { static_cast<IInstanceHost*>(p)->setLocked(instance, locked != 0); };
        a.mapsSpawnPoint = [](void* p, const char* map, const char* name, float* out4) -> int32_t {
            const MapDefinition* def = static_cast<IInstanceHost*>(p)->mapDefinition(map ? map : "");
            const SpawnPoint* point = def ? def->spawnPoint(name ? name : "") : nullptr;
            if (!point) return 0;
            out4[0] = point->position.x;
            out4[1] = point->position.y;
            out4[2] = point->position.z;
            out4[3] = point->yaw;
            return 1;
        };
        a.processPlayers = [](void* p, uint32_t* out, uint32_t capacity) -> uint32_t {
            const std::vector<ClientId> players = static_cast<IInstanceHost*>(p)->clients();
            for (uint32_t i = 0; i < capacity && i < players.size(); ++i) out[i] = players[i];
            return static_cast<uint32_t>(players.size());
        };
        a.processSend = [](void* p, uint32_t client, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            static_cast<IInstanceHost*>(p)->sendRpcTo(client, rpc, bytes(data, len), rel != 0);
        };
        a.processKick = [](void* p, uint32_t client, const char* reason) { static_cast<IInstanceHost*>(p)->kick(client, reason ? reason : ""); };
        a.processAccount = [](void* p, uint32_t client, char* buffer, uint32_t capacity) -> uint32_t {
            return managed_auth::writeAccount(static_cast<IInstanceHost*>(p)->accountOf(client), buffer, capacity);
        };
        a.clientAccount = [](void* c, char* buffer, uint32_t capacity) -> uint32_t {
            const ClientHost* client = static_cast<ClientHost*>(c);
            return client->connected() ? managed_auth::writeAccount(&client->account(), buffer, capacity) : 0;
        };
        a.processAuthComplete = [](void* p, uint32_t client, const char* decision) -> int32_t {
            return managed_auth::complete(p, client, decision);
        };
        a.processReject = [](void* p, uint32_t client, const char* code, const char* reason, const char* details) {
            IInstanceHost* process = static_cast<IInstanceHost*>(p);
            // Only a ServerHost knows codes; any other host kicks.
            if (auto* server = dynamic_cast<ServerHost*>(process)) server->reject(client, code ? code : reject::kKicked, reason ? reason : "", details ? details : "");
            else process->kick(client, reason ? reason : "");
        };
        a.clientDisconnect = [](void* c) { static_cast<ClientHost*>(c)->disconnect(); };
        a.sessionMode = [](void* c) -> int32_t {
            const ISessionControl* session = sessionControl();
            return session ? static_cast<int32_t>(session->mode(*static_cast<ClientHost*>(c))) : 0;
        };
        a.sessionCaps = []() -> int32_t {
            const ISessionControl* session = sessionControl();
            return session ? (session->canStartLocal() ? 1 : 0) | (session->canConnect() ? 2 : 0) | (session->canOpenToNetwork() ? 4 : 0) : 0;
        };
        a.sessionStartLocal = [](void* c, const char* map, const char* save, char* error, uint32_t capacity) -> int32_t {
            std::string why = "no game session in this process";
            ISessionControl* session = sessionControl();
            if (session && session->startLocal(*static_cast<ClientHost*>(c), LocalGame{map ? map : "", save ? save : ""}, &why)) return 1;
            if (error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
            return 0;
        };
        a.sessionConnect = [](void* c, const char* address, char* error, uint32_t capacity) -> int32_t {
            std::string why = "no game session in this process";
            ISessionControl* session = sessionControl();
            if (session && session->connect(*static_cast<ClientHost*>(c), address ? address : "", &why)) return 1;
            if (error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
            return 0;
        };
        a.sessionLeave = [](void* c) {
            if (ISessionControl* session = sessionControl()) session->leave(*static_cast<ClientHost*>(c));
        };
        a.sessionOpenToNetwork = [](void* c, uint32_t port, char* error, uint32_t capacity) -> int32_t {
            std::string why = "no game session in this process";
            ISessionControl* session = sessionControl();
            if (port <= 0xFFFF && session && session->openToNetwork(*static_cast<ClientHost*>(c), static_cast<uint16_t>(port), &why)) return 1;
            if (port > 0xFFFF) why = "no such port";
            if (error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
            return 0;
        };
        a.sessionCloseToNetwork = [](void* c) {
            if (ISessionControl* session = sessionControl()) session->closeToNetwork(*static_cast<ClientHost*>(c));
        };
        a.sessionOpenToNetworkActive = [](void* c) -> int32_t {
            const ISessionControl* session = sessionControl();
            return session && session->openToNetworkActive(*static_cast<ClientHost*>(c)) ? 1 : 0;
        };
        a.localPlayers = [](void* c, abi::LocalPlayerInfo* out, int32_t capacity) -> int32_t {
            ISessionControl* session = sessionControl();
            auto& client = *static_cast<ClientHost*>(c);
            const LocalPlayers* players = session ? session->localPlayers(client) : nullptr;
            if (!players) return 0;
            int32_t count = 0;
            for (const auto& p : players->all()) {
                if (p->leaving) continue;
                if (count < capacity) {
                    abi::LocalPlayerInfo& info = out[count];
                    const ScreenPart view = players->view(p->number);
                    const ClientHost* host = session->localPlayerClient(client, p->number);
                    const auto phase = host ? host->phase() : ClientHost::Phase::Closed;
                    info = {p->number, p->gamepad, p->keyboardAndMouse ? 1 : 0, p->customView ? 1 : 0, {view.x, view.y, view.width, view.height}, 0, 0};
                    if (phase == ClientHost::Phase::Offline) info.state = 1;
                    else if (phase == ClientHost::Phase::Connected) info.state = 3, info.client = host->id();
                    else if (phase != ClientHost::Phase::Closed) info.state = 2;
                }
                ++count;
            }
            return count;
        };
        a.localPlayerNumber = [](void* c) -> int32_t {
            const ISessionControl* session = sessionControl();
            return session ? session->localPlayerNumber(*static_cast<ClientHost*>(c)) : 0;
        };
        a.localPlayerFirstIndex = [](void* c) -> int32_t {
            const ISessionControl* session = sessionControl();
            return session ? session->firstPlayerIndex(*static_cast<ClientHost*>(c)) : 0;
        };
        a.localPlayerAdd = [](void* c, int32_t gamepad, int32_t keyboardAndMouse, char* error, uint32_t capacity) -> int32_t {
            std::string why = "no game session in this process";
            ISessionControl* session = sessionControl();
            const int32_t number = session ? session->addLocalPlayer(*static_cast<ClientHost*>(c), gamepad, keyboardAndMouse != 0, &why) : -1;
            if (number < 0 && error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
            return number;
        };
        a.localPlayerRemove = [](void* c, int32_t number) -> int32_t {
            ISessionControl* session = sessionControl();
            return session && session->removeLocalPlayer(*static_cast<ClientHost*>(c), number) ? 1 : 0;
        };
        a.localPlayerSet = [](void* c, const abi::LocalPlayerInfo* info) -> int32_t {
            ISessionControl* session = sessionControl();
            LocalPlayers* players = session ? session->localPlayers(*static_cast<ClientHost*>(c)) : nullptr;
            LocalPlayer* player = players ? players->find(info->number) : nullptr;
            if (!player) return 0;
            player->gamepad = info->gamepad;
            player->keyboardAndMouse = info->keyboardAndMouse != 0;
            player->customView = info->customView != 0;
            if (player->customView) player->view = {info->view[0], info->view[1], info->view[2], info->view[3]};
            return 1;
        };
        a.localPlayerLayout = [](void* c, int32_t layout) -> int32_t {
            ISessionControl* session = sessionControl();
            LocalPlayers* players = session ? session->localPlayers(*static_cast<ClientHost*>(c)) : nullptr;
            if (!players) return 0;
            if (layout == 0 || layout == 1) players->setLayout(static_cast<SplitScreenLayout>(layout));
            return static_cast<int32_t>(players->layout());
        };
        a.sessionNetworkReach = [](void* c, int32_t what, char* buffer, uint32_t capacity) -> uint32_t {
            const ISessionControl* session = sessionControl();
            if (!session) return 0;
            const ClientHost& client = *static_cast<ClientHost*>(c);
            TransportReach reach;
            std::string text;
            if (what == 3) text = session->connectedAddress(client);
            else if (what == 4) text = std::to_string(session->networkPlayers(client));
            else if (session->networkReach(client, reach))
                text = what == 0 ? reach.publicAddress : what == 1 ? reach.joinCode : what == 2 ? reach.platformAddress : std::string();
            if (buffer && capacity) std::snprintf(buffer, capacity, "%s", text.c_str());
            return static_cast<uint32_t>(text.size());
        };
        a.processIsLocal = [](void* p) -> int32_t { return p && static_cast<IInstanceHost*>(p)->isLocal() ? 1 : 0; };
        a.processIsHost = [](void* p, uint32_t client) -> int32_t { return p && static_cast<IInstanceHost*>(p)->isHost(client) ? 1 : 0; };
        a.processPaused = [](void* p) -> int32_t { return static_cast<IInstanceHost*>(p)->paused() ? 1 : 0; };
        a.processSetPaused = [](void* p, int32_t paused) { static_cast<IInstanceHost*>(p)->setPaused(paused != 0); };
        a.processTimeScale = [](void* p) -> float { return static_cast<IInstanceHost*>(p)->timeScale(); };
        a.processSetTimeScale = [](void* p, float scale) { static_cast<IInstanceHost*>(p)->setTimeScale(scale); };
        a.clientRequestPause = [](void* c, int32_t pause) { static_cast<ClientHost*>(c)->requestPause(pause != 0); };
        a.clientServerPaused = [](void* c) -> int32_t { return static_cast<ClientHost*>(c)->serverPaused() ? 1 : 0; };
        a.clientServerTimeScale = [](void* c) -> float { return static_cast<ClientHost*>(c)->serverTimeScale(); };
        a.saveGamesSetFolder = [](const char* folder) {
            const std::string text = folder ? folder : "";
            setSaveGameFolder(std::filesystem::path(std::u8string(text.begin(), text.end())));
        };
        a.saveGamesFolder = [](char* buffer, uint32_t capacity) -> uint32_t {
            const std::u8string folder = saveGameFolder().u8string();
            return copyText(std::string(folder.begin(), folder.end()), buffer, capacity);
        };
        a.saveGamesList = [](char* buffer, uint32_t capacity) -> uint32_t {
            nlohmann::json list = nlohmann::json::array();
            for (const SaveGameInfo& info : listSaveGames()) list.push_back(info.toJson());
            return copyText(list.dump(), buffer, capacity);
        };
        a.saveGamesHeader = [](const char* slot, char* buffer, uint32_t capacity) -> uint32_t {
            nlohmann::json header;
            if (!readSaveGame(slot ? slot : "", &header, nullptr, nullptr)) return 0;
            return copyText(header.dump(), buffer, capacity);
        };
        a.saveGamesDelete = [](const char* slot) -> int32_t { return deleteSaveGame(slot ? slot : "") ? 1 : 0; };
        a.processSaveGame = [](void* p, const char* slot, const char* header) -> uint64_t {
            nlohmann::json extra = nlohmann::json::parse(header ? header : "{}", nullptr, false);
            if (!extra.is_object()) extra = nlohmann::json::object();
            return static_cast<IInstanceHost*>(p)->requestSave(slot ? slot : "", std::move(extra));
        };
        a.processLoadGame = [](void* p, const char* slot) -> uint64_t { return static_cast<IInstanceHost*>(p)->requestLoad(slot ? slot : ""); };
        a.processGameStatus = [](void* p, uint64_t token, char* error, uint32_t capacity) -> int32_t {
            std::string why;
            const int status = static_cast<IInstanceHost*>(p)->requestStatus(token, &why);
            if (error && capacity) std::snprintf(error, capacity, "%s", why.c_str());
            return status;
        };
        a.serverRestored = [](void* s) -> int32_t { return static_cast<MapInstance*>(s)->restored() ? 1 : 0; };
        a.serverSendAround = [](void* s, const float* p, float radius, uint32_t rpc, const uint8_t* data, uint32_t len, int32_t rel) {
            if (p) static_cast<MapInstance*>(s)->sendRpcAround(worldPosition(p), radius, rpc, bytes(data, len), rel != 0);
        };
        a.componentSetPredicted = [](void* reg, const char* name) -> int32_t {
            return static_cast<ComponentRegistry*>(reg)->setPredicted(name ? name : "") ? 1 : 0;
        };
        a.assetsList = [](int32_t type, const char* folder, uint64_t* out, uint32_t capacity) -> uint32_t {
            const AssetDatabase* assets = activeAssets();
            if (!assets || type < 0) return 0;
            const auto list = assets->list(static_cast<AssetType>(type), folder ? folder : "");
            for (uint32_t i = 0; out && i < capacity && i < list.size(); ++i) out[i] = list[i]->id;
            return static_cast<uint32_t>(list.size());
        };
        a.assetPath = [](uint64_t id, char* buffer, uint32_t capacity) -> uint32_t {
            const AssetDatabase* assets = activeAssets();
            const AssetInfo* info = assets ? assets->find(id) : nullptr;
            return info ? copyText(info->relative, buffer, capacity) : 0;
        };
        a.assetByPath = [](const char* relative) -> uint64_t {
            const AssetDatabase* assets = activeAssets();
            if (!assets || !relative || !*relative) return 0;
            const std::u8string_view text(reinterpret_cast<const char8_t*>(relative));
            const AssetInfo* info = assets->findByPath((assets->root() / std::filesystem::path(text)).lexically_normal());
            return info ? info->id : 0;
        };
        a.assetType = [](uint64_t id) -> int32_t {
            const AssetDatabase* assets = activeAssets();
            const AssetInfo* info = assets ? assets->find(id) : nullptr;
            return info ? static_cast<int32_t>(info->type) : 0;
        };
        a.assetReadText = [](uint64_t id, char* buffer, int64_t capacity) -> int64_t {
            const AssetDatabase* assets = activeAssets();
            std::string text;
            if (!assets || !assets->readText(id, text)) return -1;
            if (buffer && capacity > 0) std::memcpy(buffer, text.data(), std::min<size_t>(static_cast<size_t>(capacity), text.size()));
            return static_cast<int64_t>(text.size());
        };
        a.curveAdd = [](const abi::CurveKeyData* keys, int32_t count, int32_t before, int32_t after) -> uint64_t {
            Curve c;
            c.before = static_cast<CurveWrap>(before);
            c.after = static_cast<CurveWrap>(after);
            c.keys.reserve(static_cast<size_t>(std::max(count, 0)));
            for (int32_t i = 0; keys && i < count; ++i) {
                const abi::CurveKeyData& k = keys[i];
                c.keys.push_back({k.time, k.value, k.inTangent, k.outTangent, k.inWeight, k.outWeight, static_cast<CurveInterpolation>(k.interpolation),
                                  static_cast<CurveTangent>(k.tangent)});
            }
            return internCurve(std::move(c));
        };
        a.curveRead = [](uint64_t id, abi::CurveKeyData* out, int32_t capacity, int32_t* before, int32_t* after) -> int32_t {
            const Curve& c = curveOf(id);
            *before = static_cast<int32_t>(c.before);
            *after = static_cast<int32_t>(c.after);
            for (size_t i = 0; out && i < c.keys.size() && i < static_cast<size_t>(std::max(capacity, 0)); ++i) {
                const CurveKey& k = c.keys[i];
                out[i] = {k.time, k.value, k.inTangent, k.outTangent, k.inWeight, k.outWeight, static_cast<uint8_t>(k.interpolation),
                          static_cast<uint8_t>(k.tangent)};
            }
            return static_cast<int32_t>(c.keys.size());
        };
        a.splineLength = [](void* world, uint32_t entity) -> float {
            const PlacedSpline spline = placedSpline(*static_cast<const World*>(world), entity);
            return spline ? spline.curve->length() : 0.0f;
        };
        a.splinePlace = [](void* world, uint32_t entity, float distance, float* out) -> int32_t {
            const PlacedSpline spline = placedSpline(*static_cast<const World*>(world), entity);
            if (!spline) return 0;
            const PlacedSplinePlace p = spline.at(distance);
            const Quat r = p.rotation();
            const float values[7] = {r.x, r.y, r.z, r.w, p.tangent.x, p.tangent.y, p.tangent.z};
            std::memcpy(out, &p.position, sizeof(p.position));
            std::memcpy(out + 6, values, sizeof(values));
            return 1;
        };
        a.splineClosest = [](void* world, uint32_t entity, const float* p) -> float {
            const PlacedSpline spline = placedSpline(*static_cast<const World*>(world), entity);
            return spline ? spline.closest(worldPosition(p)) : 0.0f;
        };
        a.componentSetTransient = [](void* reg, const char* name) -> int32_t {
            return static_cast<ComponentRegistry*>(reg)->setTransient(name ? name : "") ? 1 : 0;
        };
        a.profileSite = [](const char* name, const char* file, int32_t line, const char* member) -> const void* {
            return profiling::zoneSite(name ? name : "?", file ? file : "", static_cast<uint32_t>(std::max(line, 0)), member ? member : "");
        };
        a.profileBeginSite = [](const void* site) {
            if (profiling::Sink* s = profiling::sink()) s->begin(static_cast<const profiling::ZoneDesc*>(site));
        };
        a.profileArgText = [](const char* text) {
            if (profiling::Sink* s = profiling::sink()) s->arg(std::string_view(text ? text : ""));
        };
        a.profileArgValue = [](double value) {
            if (profiling::Sink* s = profiling::sink()) s->arg(value);
        };
        a.profileEndAlloc = [](int64_t bytes) {
            if (profiling::Sink* s = profiling::sink()) {
                if (bytes > 0) s->alloc(bytes);
                s->end();
            }
        };
        a.profileCounter = [](const char* name, double value) {
            if (profiling::Sink* s = profiling::sink()) s->counter(name, value);
        };
        a.perfMetric = [](const char* name, int32_t unit, int32_t kind, const char* group) -> int32_t {
            const perf::MetricId id = perf::metric(name ? name : "", static_cast<perf::Unit>(std::clamp(unit, 0, 5)),
                                                   static_cast<perf::Kind>(std::clamp(kind, 0, 2)), group && *group ? group : "Game");
            return id == perf::kNoMetric ? -1 : id;
        };
        a.perfFind = [](const char* name) -> int32_t {
            const perf::MetricId id = perf::find(name ? name : "");
            return id == perf::kNoMetric ? -1 : id;
        };
        a.perfCount = []() -> int32_t { return static_cast<int32_t>(perf::count()); };
        a.perfName = [](int32_t id) { return perf::info(static_cast<perf::MetricId>(id)).name; };
        a.perfGroup = [](int32_t id) { return perf::info(static_cast<perf::MetricId>(id)).group; };
        a.perfInfo = [](int32_t id) -> int32_t {
            const perf::MetricInfo& i = perf::info(static_cast<perf::MetricId>(id));
            return static_cast<int32_t>(i.unit) | static_cast<int32_t>(i.kind) << 8 | (i.watch ? 1 << 16 : 0);
        };
        a.perfSet = [](int32_t id, double value) { perf::set(static_cast<perf::MetricId>(id), value); };
        a.perfAdd = [](int32_t id, double value) { perf::add(static_cast<perf::MetricId>(id), value); };
        a.perfValue = [](int32_t id) { return perf::value(static_cast<perf::MetricId>(id)); };
        a.perfCurrent = [](int32_t id) { return perf::current(static_cast<perf::MetricId>(id)); };
        a.perfStats = [](int32_t id, uint32_t frames, float* out) -> int32_t {
            perf::Stats s;
            const bool ok = perf::stats(static_cast<perf::MetricId>(id), frames, s);
            const float values[] = {s.average, s.min, s.max, s.median, s.p95, s.p99, s.low1, s.high1, static_cast<float>(s.samples)};
            std::memcpy(out, values, sizeof values);
            return ok ? 1 : 0;
        };
        a.perfHistory = [](int32_t id, float* out, uint32_t capacity) {
            return perf::history(static_cast<perf::MetricId>(id), std::span<float>(out, capacity));
        };
        a.perfFramesIn = [](double seconds) { return perf::framesIn(seconds); };
        a.perfFrames = []() { return perf::frames(); };
        a.perfWatch = [](const char* zone) -> int32_t {
            const perf::MetricId id = perf::watch(zone ? zone : "");
            return id == perf::kNoMetric ? -1 : id;
        };
        a.perfUnwatch = [](const char* zone) { perf::unwatch(zone ? zone : ""); };
        a.perfSetSpikeThreshold = [](float ms) { perf::setSpikeThreshold(ms); };
        a.perfSpikeThreshold = []() { return perf::spikeThreshold(); };
        a.perfSpikeCount = []() { return perf::spikeCount(); };
        a.perfSpikes = [](void* out, uint32_t capacity) { return perf::spikes(std::span<perf::Spike>(static_cast<perf::Spike*>(out), capacity)); };
        a.perfSummary = [](char* buffer, uint32_t capacity, uint32_t frames) {
            return static_cast<uint32_t>(perf::summary(buffer, capacity, frames));
        };
        a.perfWriteCsv = [](const char* file, uint32_t frames) -> int32_t {
            std::string error;
            if (perf::writeCsv(std::filesystem::path(reinterpret_cast<const char8_t*>(file ? file : "performance.csv")), frames, &error)) return 1;
            logError("Performance.WriteCsv: {}", error);
            return 0;
        };
        a.perfStartBenchmark = [](double seconds, const char* file) { perf::startBenchmark(seconds, std::filesystem::path(reinterpret_cast<const char8_t*>(file ? file : "benchmark.csv"))); };
        a.perfBenchmarkState = []() -> int32_t { return perf::benchmarkFinished() ? 2 : perf::benchmarkRunning() ? 1 : 0; };
        a.processSendServerStats = [](void* p, uint32_t client, float interval) { static_cast<IInstanceHost*>(p)->sendServerStats(client, interval); };
        a.componentSetCategory = [](void* reg, const char* name, const char* category) -> int32_t {
            return static_cast<ComponentRegistry*>(reg)->setCategory(name ? name : "", category ? category : "") ? 1 : 0;
        };
        a.componentSetNetPriority = [](void* reg, const char* name, float priority) -> int32_t {
            return static_cast<ComponentRegistry*>(reg)->setNetPriority(name ? name : "", priority) ? 1 : 0;
        };
        a.loadingHold = [](void* c, const char* text) -> uint64_t {
            return static_cast<ClientHost*>(c)->loadingScreen().hold(LoadingScreen::Owner::Game, text ? text : "");
        };
        a.loadingChange = [](void* c, uint64_t hold, int32_t change, float progress, const char* text) {
            LoadingScreen& screen = static_cast<ClientHost*>(c)->loadingScreen();
            switch (static_cast<abi::LoadingChange>(change)) {
                case abi::LoadingChange::Progress: screen.setProgress(hold, progress); break;
                case abi::LoadingChange::Text: screen.setText(hold, text ? text : ""); break;
                case abi::LoadingChange::Release: screen.release(hold); break;
                case abi::LoadingChange::ReleaseAll: screen.releaseAll(LoadingScreen::Owner::Game); break;
            }
        };
        a.loadingState = [](void* c, abi::LoadingStateInfo* out, char* step, uint32_t capacity) -> uint32_t {
            const LoadingScreen& s = static_cast<ClientHost*>(c)->loadingScreen();
            if (out)
                *out = {s.shown(), s.covers(), s.covered(),
                        s.heldBy(LoadingScreen::Owner::Engine) || s.heldBy(LoadingScreen::Owner::Game) || s.heldBy(LoadingScreen::Owner::Server),
                        s.busy(), s.anyKey(), s.progress(), s.alpha()};
            if (step && capacity) std::snprintf(step, capacity, "%s", s.step().c_str());
            return static_cast<uint32_t>(s.step().size());
        };
        a.loadingSetVar = [](void* c, const char* name, int32_t kind, const char* text, double number) {
            if (!name || kind < 0 || kind > static_cast<int32_t>(LoadingVar::Kind::Bool)) return;
            LoadingVar v;
            v.kind = static_cast<LoadingVar::Kind>(kind);
            v.text = text ? text : "";
            v.number = number;
            static_cast<ClientHost*>(c)->loadingScreen().setVar(name, std::move(v));
        };
        a.serverLoadingBegin = [](void* s, uint32_t player, const char* text) -> uint64_t {
            return static_cast<MapInstance*>(s)->beginLoading(player, text ? text : "");
        };
        a.serverLoadingChange = [](void* s, uint64_t hold, int32_t change, float progress, const char* text) {
            MapInstance& instance = *static_cast<MapInstance*>(s);
            switch (static_cast<abi::LoadingChange>(change)) {
                case abi::LoadingChange::Progress: instance.loadingProgress(hold, progress); break;
                case abi::LoadingChange::Text: instance.loadingText(hold, text ? text : ""); break;
                case abi::LoadingChange::Release: instance.endLoading(hold); break;
                case abi::LoadingChange::ReleaseAll: instance.endAllLoading(); break;
            }
        };
        a.serverLoadingCovered = [](void* s, uint64_t hold) -> int32_t { return static_cast<MapInstance*>(s)->loadingCovered(hold) ? 1 : 0; };
        a.serverIsLoading = [](void* s, uint32_t player) -> int32_t { return static_cast<MapInstance*>(s)->isLoading(player) ? 1 : 0; };
        a.workBudget = [](void* c, void* s) -> float {
            if (c) {
                const LoadingScreen& screen = static_cast<ClientHost*>(c)->loadingScreen();
                return screen.covered() ? screen.settings().coveredFrameMs : screen.settings().frameMs;
            }
            if (!s) return LoadingScreenSettings{}.frameMs;
            const MapInstance& instance = *static_cast<MapInstance*>(s);
            return instance.settings().workTickShare * 1000.0f / static_cast<float>(std::max(instance.settings().tickRate, 1u));
        };
        a.preloadBegin = [](void* c, void* s, const uint64_t* assets, int32_t count) -> uint64_t {
            const uint64_t preload = beginPreload({assets, static_cast<size_t>(assets ? std::max(count, 0) : 0)}, c != nullptr);
            setPreloadOwner(preload, c ? c : s);
            return preload;
        };
        a.preloadMap = [](void* c, const char* map) -> uint64_t {
            const uint64_t preload = beginMapPreload(map ? map : "");
            setPreloadOwner(preload, c);
            return preload;
        };
        a.preloadProgress = [](uint64_t preload) -> float { return preloadProgress(preload); };
        a.preloadEnd = [](uint64_t preload) { endPreload(preload); };
        a.clientRoundTripMs = [](void* c) -> float { return static_cast<ClientHost*>(c)->predictionStats().roundTripMs; };
        a.serverAwakeCells = [](void* s) -> uint32_t { return static_cast<uint32_t>(static_cast<MapInstance*>(s)->simulation().awakeCount()); };
        a.serverTickMs = [](void* s) -> float { return static_cast<MapInstance*>(s)->stats().tickMsAverage; };
        a.sessionQuit = [] {
            if (ISessionControl* control = sessionControl()) control->quit();
        };
        a.clientMap = [](void* c, const char** map, uint32_t* instance) -> uint32_t {
            const ClientHost* client = static_cast<ClientHost*>(c);
            if (map) *map = client->map().c_str();
            if (instance) *instance = client->instanceId();
            return client->epoch();
        };
        a.serverSimulationLod = [](void* s, const float* p, uint32_t* farTickInterval) -> int32_t {
            const SimulationCells& cells = static_cast<MapInstance*>(s)->simulation();
            if (farTickInterval) *farTickInterval = cells.settings().farTickInterval;
            return static_cast<int32_t>(cells.lod(worldPosition(p)));
        };
        return a;
    }();
    return api;
}

// ---------------------------------------------------------------- listeners -> C#

class ManagedServerListener final : public IServerListener {
public:
    ManagedServerListener(const abi::ManagedExports& x, int64_t handle) : x_(x), h_(handle) {}
    ~ManagedServerListener() override { x_.destroyWorld(h_); }
    void onStart() override { x_.start(h_, 0.0); }
    bool onStartStep(double budgetMs) override { return x_.start(h_, budgetMs) != 0; }
    void onClientConnected(ClientId c) override { x_.playerConnected(h_, c); }
    void onClientDisconnected(ClientId c) override { x_.playerDisconnected(h_, c); }
    void onPlayerEntered(ClientId c, EntityId e) override { x_.playerMoved(h_, c, e, 1); }
    void onPlayerLeft(ClientId c) override { x_.playerMoved(h_, c, kInvalidEntity, 0); }
    void onRpc(ClientId from, RpcId id, std::span<const uint8_t> p) override {
        x_.rpc(h_, from, id, p.data(), static_cast<int32_t>(p.size()));
    }
    void onTick(float dt) override {
        perf::Measure m(scriptsMetric());  // the profiler's Scripts module and the performance statistics
        x_.tick(h_, dt);
    }
    void onIdle() override { x_.idle(h_); }

private:
    const abi::ManagedExports& x_;
    int64_t h_;
};

// Global game code of a server process (C# GlobalSystem): its own world, every player, every RPC.
class ManagedProcessListener final : public IProcessListener {
public:
    ManagedProcessListener(const abi::ManagedExports& x, int64_t handle) : x_(x), h_(handle) {}
    ~ManagedProcessListener() override { x_.destroyWorld(h_); }
    void onStart() override { x_.start(h_, 0.0); }
    void onTick(float dt) override {
        perf::Measure m(scriptsMetric());  // the profiler's Scripts module and the performance statistics
        x_.tick(h_, dt);
    }
    void onClientConnected(ClientId c) override { x_.playerConnected(h_, c); }
    void onClientDisconnected(ClientId c) override { x_.playerDisconnected(h_, c); }
    void onRpc(ClientId from, RpcId id, std::span<const uint8_t> p) override {
        x_.rpc(h_, from, id, p.data(), static_cast<int32_t>(p.size()));
    }
    int onPauseRequest(ClientId from, bool pause) override { return x_.pauseRequested(h_, from, pause ? 1 : 0); }
    void onIdle() override { x_.idle(h_); }

private:
    const abi::ManagedExports& x_;
    int64_t h_;
};

class ManagedClientListener final : public IClientListener {
public:
    ManagedClientListener(const abi::ManagedExports& x, int64_t handle, ClientHost& host) : x_(x), h_(handle), host_(host) {}
    ~ManagedClientListener() override { x_.destroyWorld(h_); }
    void onConnected(ClientId self) override { x_.playerConnected(h_, self); }
    void onDisconnected(std::string_view) override { x_.playerDisconnected(h_, host_.id()); }
    void onEntitySpawned(EntityId e) override { x_.entitySpawned(h_, e); }
    void onEntityDespawned(EntityId e) override { x_.entityDespawned(h_, e); }
    void onComponentChanged(EntityId e, ComponentId c, uint64_t mask) override { x_.componentChanged(h_, e, c, mask); }
    void onComponentRemoved(EntityId e, ComponentId c) override { x_.componentRemoved(h_, e, c); }
    void onRpc(RpcId id, std::span<const uint8_t> p) override {
        x_.rpc(h_, kNoClient, id, p.data(), static_cast<int32_t>(p.size()));
    }
    void onTick(float dt) override {
        perf::Measure m(scriptsMetric());  // the profiler's Scripts module and the performance statistics
        x_.tick(h_, dt);
    }

private:
    const abi::ManagedExports& x_;
    int64_t h_;
    ClientHost& host_;
};

}  // namespace

void ManagedModule::setEditorApi(const void* api) { g_editorApi = api; }

std::vector<std::filesystem::path> ManagedModule::packageAssemblies(const PackageSet& packages, const std::filesystem::path& engineManagedDir,
                                                                   uint32_t context) {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    std::error_code ec;
    for (const std::string& id : packages.enabledIds()) {
        const PackageManifest* m = PackageCatalog::instance().find(id);
        if (!m || !(m->contexts & context)) continue;
        for (const std::string& name : m->managed) {
            // engine packages: next to Engine.Managed; project packages without source: Plugins/Managed
            fs::path file = engineManagedDir / (name + ".dll");
            if (m->source == PackageSource::Project && !m->folder.empty() && fs::exists(m->folder / "Plugins" / "Managed" / (name + ".dll"), ec))
                file = m->folder / "Plugins" / "Managed" / (name + ".dll");
            if (kWebHosted || fs::exists(file, ec)) out.push_back(file);  // (a browser: by name, from the .NET bundle)
            else logWarn("package {}: C# assembly {} not found ({})", id, name, file.string());
        }
    }
    return out;
}

std::unique_ptr<ManagedModule> ManagedModule::load(const std::filesystem::path& engineManagedDir, const std::filesystem::path& gameDir,
                                                   std::string* error, const std::vector<std::filesystem::path>& packageAssemblies) {
    namespace fs = std::filesystem;
    std::string list;
    for (const fs::path& p : packageAssemblies) {
        const std::u8string u = p.u8string();
        list += (list.empty() ? "" : "\n") + std::string(u.begin(), u.end());
    }
    packageAssemblyList() = list;
    const fs::path dll = engineManagedDir / "Engine.Managed.dll";
    const fs::path config = engineManagedDir / "Engine.Managed.runtimeconfig.json";
    std::error_code ec;
    // (in a browser Engine.Managed is part of the .NET bundle that started the engine, not a file)
    if (!kWebHosted && (!fs::exists(dll, ec) || !fs::exists(config, ec))) {
        if (error) *error = "Engine.Managed.dll not found in " + engineManagedDir.string() + " (an engine from source: run build.bat; a game: some of its files are missing, unpack or build it again)";
        return nullptr;
    }
    if (!host().initialize(config, error)) return nullptr;

    // [UnmanagedCallersOnly] entry point; the runtime caches it, so a second load returns the same.
    static abi::ManagedInitFn init = nullptr;
    if (!init) {
        init = reinterpret_cast<abi::ManagedInitFn>(
            host().getFunction(dll, "MultiEngine.Interop.Bootstrap, Engine.Managed", "Init", error));
        if (!init) return nullptr;
    }

    std::unique_ptr<ManagedModule> module(new ManagedModule());
    const std::u8string dir = gameDir.u8string();  // C# reads UTF-8: string() is the system's code page on Windows
    int32_t rc = init(&nativeApi(), reinterpret_cast<const char*>(dir.c_str()), &module->exports_);
    if (rc != 0) {
        if (error) *error = rc == 2 ? "the C# files are from another version of the engine than the program (build the game again into an empty folder)"
                                 : "the game's C# code could not be loaded (the reason is in the log)";
        return nullptr;
    }
    perf::addSampler(&ManagedModule::samplePerformance, module.get());
    return module;
}

ManagedModule::~ManagedModule() { perf::removeSampler(&ManagedModule::samplePerformance, this); }

void ManagedModule::samplePerformance(void* user) {
    auto* m = static_cast<ManagedModule*>(user);
    if (!m->exports_.perfSample) return;
    double v[3] = {};
    m->exports_.perfSample(v);
    perf::set(perf::Stat::ManagedHeap, v[0]);
    if (m->gcCount_ >= 0) {
        perf::add(perf::Stat::GcCount, std::max(0.0, v[1] - m->gcCount_));
        perf::add(perf::Stat::GcPause, std::max(0.0, v[2] - m->gcPauseMs_));
    }
    m->gcCount_ = v[1];
    m->gcPauseMs_ = v[2];
}

bool ManagedModule::registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) {
    return exports_.registerTypes(&components, &rpcs) == 1;
}

std::unique_ptr<IServerListener> ManagedModule::createServerListener(MapInstance& instance) {
    int64_t h = exports_.createServerWorld(&instance, &instance.world());  // C#: one server context per instance
    return std::make_unique<ManagedServerListener>(exports_, h);
}

std::unique_ptr<IProcessListener> ManagedModule::createProcessListener(ServerHost& server) {
    if (!exports_.createGlobalWorld) return nullptr;
    IInstanceHost& process = server;
    const int64_t h = exports_.createGlobalWorld(&process, &server.processWorld());
    return h ? std::make_unique<ManagedProcessListener>(exports_, h) : nullptr;
}

std::unique_ptr<IClientListener> ManagedModule::createClientListener(ClientHost& client, int clientIndex) {
    int64_t h = exports_.createClientWorld(&client, &client.world(), clientIndex);
    return std::make_unique<ManagedClientListener>(exports_, h, client);
}

std::unique_ptr<IServerAuthenticator> ManagedModule::createAuthenticator(ServerHost& server) {
    return managed_auth::createAuthenticator(*this, server);
}

std::unique_ptr<ICredentialSource> ManagedModule::createCredentialSource(ClientHost&, int clientIndex) {
    return managed_auth::createCredentialSource(*this, clientIndex);
}

bool ManagedModule::reload(bool allowSchemaChange) { return exports_.reload(allowSchemaChange ? 1 : 0) == 1; }

void ManagedModule::configure(const char* role, const std::filesystem::path& folder, const std::string& name,
                              const ProjectSettings& settings, const std::vector<std::string>& enabledModules, const nlohmann::json& args) {
    if (!exports_.configure) return;
    const std::u8string dir = folder.u8string();
    nlohmann::json j = {
        {"role", role},
        {"projectDir", std::string(dir.begin(), dir.end())},
        {"name", name},
        {"settings", settings.toJson()},
        {"modules", enabledModules},
        {"args", args.is_object() ? args : nlohmann::json::object()},
    };
    const std::string text = j.dump();
    exports_.configure(text.c_str());
}

std::string ManagedModule::packageRequest(const std::string& package, const std::string& json) const {
    if (!exports_.packageRequest) return R"({"ok":false,"error":"C# is not loaded"})";
    char* answer = exports_.packageRequest(package.c_str(), json.c_str());
    if (!answer) return R"({"ok":false,"error":"no answer from C#"})";
    std::string result(answer);
    exports_.freeString(answer);
    return result;
}

}  // namespace me
