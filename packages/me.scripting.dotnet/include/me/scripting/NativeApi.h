#pragma once
#include <cstdint>

// The C ABI between the engine and C#. It is mirrored field-for-field in
// managed/Engine.Managed/Interop/NativeApi.cs — change both together and bump the version.
//
// Handles (void*) are opaque on the C# side:
//   registry -> me::ComponentRegistry* / me::RpcRegistry*
//   world    -> me::World*
//   server   -> me::MapInstance* (one running copy of a map; a server process runs many)
//   process  -> me::IInstanceHost* (the server process: maps, instances, every player)
//   client   -> me::ClientHost*
//   world->events() -> me::EventBus (events are addressed by the world)
namespace me::abi {

inline constexpr uint32_t kApiVersion = 36;  // v33: places in the world are WorldPositions (position6: six floats); v34: componentSetNetPriority; v35: loading screens, preloads; v36: OnStart in steps (start)

struct NativeFieldDesc {
    const char* name;  // UTF-8
    uint32_t offset;
    uint32_t size;
    uint8_t kind;  // me::FieldKind
    uint8_t mode;  // me::SyncMode
    uint8_t quantBits;
    uint8_t flags;  // me::kField* (kFieldAngle)
    float quantMin;
    float quantMax;
};

// v12: one map instance of a server (me::IInstanceHost::InstanceSummary), mirrored in C#.
struct NativeInstanceInfo {
    uint32_t id;
    uint32_t players;
    uint64_t group;  // the party / player of PerParty and Personal instances
    int32_t locked;
    char map[64];    // UTF-8, zero terminated
};

// A key of a curve (me::CurveKey without the asset). Mirrors MultiEngine.CurveKey.
struct CurveKeyData {
    float time, value, inTangent, outTangent, inWeight, outWeight;
    uint8_t interpolation, tangent;
    uint8_t unused[2] = {};
};
static_assert(sizeof(CurveKeyData) == 28);

// One of the people on a client's screen (me::LocalPlayer). Mirrors NativeLocalPlayer.
struct LocalPlayerInfo {
    int32_t number;
    int32_t gamepad;           // a slot, -1 every free one, -2 none
    int32_t keyboardAndMouse;
    int32_t customView;        // `view` was given (localPlayerSet: take it); else the layout's part
    float view[4];             // x, y, width, height, 0..1
    int32_t state;             // C# LocalPlayerState: 0 no client, 1 offline (signing in), 2 connecting, 3 connected
    uint32_t client;           // their ClientId once connected (0: none)
};

// loadingChange / serverLoadingChange. ReleaseAll: every hold of the game's code (the code goes away).
enum class LoadingChange : int32_t { Progress = 0, Text = 1, Release = 2, ReleaseAll = 3 };
struct LoadingStateInfo {
    int32_t shown = 0;     // up in any way, also fading out
    int32_t covers = 0;    // the player does not see the game
    int32_t covered = 0;   // the whole picture, and it was drawn
    int32_t held = 0;      // somebody holds it (0 while covers: only the view is waited for)
    int32_t busy = 0;
    int32_t anyKey = 0;
    float progress = 0.0f;
    float alpha = 0.0f;
};

struct NativeApi {
    uint32_t structSize;
    uint32_t version;

    void (*log)(int32_t level, const char* utf8);

    // registration (only valid inside ManagedExports::registerTypes)
    int32_t (*registerComponent)(void* components, const char* name, uint32_t size, const NativeFieldDesc* fields,
                                 uint32_t fieldCount, const void* defaults);
    int32_t (*registerRpc)(void* rpcs, const char* name, uint32_t id, int32_t direction);

    // world
    int32_t (*componentId)(void* world, const char* name);  // -1 if unknown
    uint32_t (*createEntity)(void* world);
    void (*destroyEntity)(void* world, uint32_t entity);
    int32_t (*isAlive)(void* world, uint32_t entity);
    void* (*getComponent)(void* world, uint32_t entity, int32_t component);
    void* (*addComponent)(void* world, uint32_t entity, int32_t component);
    void (*removeComponent)(void* world, uint32_t entity, int32_t component);
    uint32_t (*query)(void* world, int32_t component, uint32_t* out, uint32_t capacity);  // returns total count
    void (*setOwner)(void* world, uint32_t entity, uint32_t client);
    uint32_t (*getOwner)(void* world, uint32_t entity);

    // server
    void (*serverSend)(void* server, uint32_t client, uint32_t rpc, const uint8_t* data, uint32_t length, int32_t reliable);
    void (*serverSendNearby)(void* server, uint32_t entity, uint32_t rpc, const uint8_t* data, uint32_t length,
                             int32_t reliable);
    void (*serverBroadcast)(void* server, uint32_t rpc, const uint8_t* data, uint32_t length, int32_t reliable);
    void (*serverSetViewer)(void* server, uint32_t client, uint32_t entity);
    uint32_t (*serverViewerOf)(void* server, uint32_t client);
    uint32_t (*serverTick)(void* server);
    void (*serverKick)(void* server, uint32_t client, const char* reason);

    // client
    void (*clientSend)(void* client, uint32_t rpc, const uint8_t* data, uint32_t length, int32_t reliable);
    uint32_t (*clientId)(void* client);
    int32_t (*clientSampleTransform)(void* client, uint32_t entity, float* position6, float* rotation4);  // v14: quaternion

    // assets (v2)
    uint32_t (*instantiate)(void* world, uint64_t prefab, const float* position6, const float* rotation4);  // 0 on failure

    // input (v3; v9: InputState with gamepad, mouse position, released keys, cursor lock): the
    // me::InputState of a client (never null; all zero when it has no input). C# writes its
    // cursorMode field.
    void* (*clientInput)(void* client);

    // (v8: raycast / addImpulse moved to package me.physics: its C# assembly calls mePhysicsRaycast
    // and mePhysicsAddImpulse in me.physics.dll directly)
    void (*clientSetMoveIntent)(void* client, float x, float z, int32_t jump, int32_t hasFacing, float facing);

    // profiling (v5): per-system zones while the profiler records (me/core/Profiler.h)
    int32_t (*profileActive)();                  // 1 while recording
    const char* (*profileName)(const char* utf8);  // interned copy, valid until the process ends
    void (*profileBegin)(const char* name);        // name from profileName
    void (*profileEnd)();

    // events (v6): the world's local EventBus (me/world/EventBus.h). type = index from eventRegister.
    int32_t (*eventRegister)(void* world, const char* name, uint32_t size, const NativeFieldDesc* fields, uint32_t fieldCount,
                             const void* defaults);  // index, or -1
    const void* (*eventChannel)(void* world, int32_t type);  // me::EventChannelView*, valid while the world exists
    const uint32_t* (*eventPending)(void* world);            // number of undispatched events
    void (*eventEmit)(void* world, int32_t type, const void* data, const char* source);  // source: interned (profileName)
    // callback(user, event) runs during dispatch. Returns the subscription id (0 on failure).
    uint64_t (*eventSubscribe)(void* world, int32_t type, void (*callback)(int64_t user, const void* event), int64_t user,
                               const char* name);
    uint64_t (*eventAddReader)(void* world, int32_t type, const char* name);  // listed in the editor, no callback
    void (*eventUnsubscribe)(void* world, uint64_t subscription);
    void (*eventDispatch)(void* world);

    // v8: C# assemblies of the enabled packages (full paths, separated by '\n'), loaded next to
    // Engine.Managed before the game's assemblies. Valid until the next load().
    const char* (*packageAssemblies)();

    // v10: the editor's functions for C# editor extensions (me::editor EditorGuiApi, see the
    // editor's ManagedEditor.cpp); null outside the editor.
    const void* (*editorApi)();
    // v11: sleeping cells of a server (me/replication/SimulationCells.h): the simulation level of
    // detail at a position (0 near, 1 far, 2 asleep) and the tick interval of far cells.
    int32_t (*serverSimulationLod)(void* server, const float* position6, uint32_t* farTickInterval);
    // v12: maps and instances (me/maps/Maps.h, me/replication/ServerHost.h). process: the
    // me::IInstanceHost* of a server world (serverProcess) or of global game code.
    void* (*serverProcess)(void* server);                        // a MapInstance's process
    const char* (*serverMap)(void* server, uint32_t* instance);  // a MapInstance's map (and its id)
    int32_t (*mapsTransfer)(void* process, uint32_t client, const char* map, uint64_t group, uint32_t instance,
                            const char* spawn);  // instance != 0: into that one; 1 = on its way
    uint32_t (*mapsInstances)(void* process, NativeInstanceInfo* out, uint32_t capacity);  // returns the total
    uint32_t (*mapsOpen)(void* process, const char* map);  // a new instance of a map; 0 = unknown map
    void (*mapsClose)(void* process, uint32_t instance);
    void (*mapsSetLocked)(void* process, uint32_t instance, int32_t locked);
    int32_t (*mapsSpawnPoint)(void* process, const char* map, const char* name, float* out4);  // position xyz, yaw; 1 = found
    uint32_t (*processPlayers)(void* process, uint32_t* out, uint32_t capacity);  // returns the total
    void (*processSend)(void* process, uint32_t client, uint32_t rpc, const uint8_t* data, uint32_t length, int32_t reliable);
    void (*processKick)(void* process, uint32_t client, const char* reason);
    uint32_t (*clientMap)(void* client, const char** map, uint32_t* instance);  // returns the map epoch
    // v13: accounts and sign-in (me/replication/Auth.h, package me.auth). Accounts as JSON
    // ({"accountId","displayName","provider","claims":{...}}); the return value is its length in bytes
    // (0: no account), the buffer gets as much as fits.
    uint32_t (*processAccount)(void* process, uint32_t client, char* buffer, uint32_t capacity);
    uint32_t (*clientAccount)(void* client, char* buffer, uint32_t capacity);
    // The verdict on a client's Hello (ServerHost::completeAuth), any thread: {"accepted":bool,
    // "account":{...},"sessionTicket":"base64","code","reason","details"}. 0: that server is gone.
    int32_t (*processAuthComplete)(void* process, uint32_t client, const char* decisionJson);
    // Disconnects a player with a Reject code (Auth.h reject::k*): bans, a duplicate sign-in.
    void (*processReject)(void* process, uint32_t client, const char* code, const char* reason, const char* details);
    // The client leaves the server (signing out); the game client comes back offline.
    void (*clientDisconnect)(void* client);
    // v15: where a client plays (me/runtime/Session.h, the process's ISessionControl: the game client's
    // GameSession or play mode). mode: me::SessionMode (0 None, 1 Local, 2 Remote). caps: bit 0 local
    // games, bit 1 connecting. startLocal / connect: 1 = taken (carried out between frames), 0 = refused
    // with the reason in error (UTF-8, as much as fits).
    int32_t (*sessionMode)(void* client);
    int32_t (*sessionCaps)();
    int32_t (*sessionStartLocal)(void* client, const char* map, const char* save, char* error, uint32_t capacity);
    int32_t (*sessionConnect)(void* client, const char* address, char* error, uint32_t capacity);
    void (*sessionLeave)(void* client);
    // v15: the server runs inside a game client (a local game; IInstanceHost::isLocal).
    int32_t (*processIsLocal)(void* process);
    // v16: pause and time scale of the server (IInstanceHost::setPaused / setTimeScale; changes asked
    // while instances tick happen after the tick), and what a client knows of them.
    int32_t (*processPaused)(void* process);
    void (*processSetPaused)(void* process, int32_t paused);
    float (*processTimeScale)(void* process);
    void (*processSetTimeScale)(void* process, float scale);
    void (*clientRequestPause)(void* client, int32_t pause);
    int32_t (*clientServerPaused)(void* client);
    float (*clientServerTimeScale)(void* client);
    // v17: saved games (me/runtime/SaveGames.h). Texts out: the return value is the length in bytes,
    // the buffer gets as much as fits. process requests: a token (0 = refused), then the status
    // (0 pending, 1 done, -1 failed with the error).
    void (*saveGamesSetFolder)(const char* folder);
    uint32_t (*saveGamesFolder)(char* buffer, uint32_t capacity);
    uint32_t (*saveGamesList)(char* buffer, uint32_t capacity);  // JSON array of SaveGameInfo, newest first
    uint32_t (*saveGamesHeader)(const char* slot, char* buffer, uint32_t capacity);  // JSON; 0: no such slot
    int32_t (*saveGamesDelete)(const char* slot);
    uint64_t (*processSaveGame)(void* process, const char* slot, const char* headerJson);
    uint64_t (*processLoadGame)(void* process, const char* slot);
    int32_t (*processGameStatus)(void* process, uint64_t token, char* error, uint32_t capacity);
    int32_t (*serverRestored)(void* server);  // the map instance came from a saved game
    // v17: C# [Transient] on a component (registration only)
    int32_t (*componentSetTransient)(void* components, const char* name);
    // v18: diagnostics (a game's debug overlay) and quitting the game client
    float (*clientRoundTripMs)(void* client);   // 0 = not measured yet (no own character)
    uint32_t (*serverAwakeCells)(void* server);  // simulation cells awake in this map instance
    float (*serverTickMs)(void* server);         // its tick time, smoothed
    void (*sessionQuit)();
    // v19: C# [Component(Category = "...")]: where the editor lists the component (registration only)
    int32_t (*componentSetCategory)(void* components, const char* name, const char* category);
    // v20: profiler zones with their source, arguments and managed allocations (MultiEngine.Profiler)
    const void* (*profileSite)(const char* name, const char* file, int32_t line, const char* member);  // one per site, kept
    void (*profileBeginSite)(const void* site);
    void (*profileArgText)(const char* utf8);     // the innermost open zone's text
    void (*profileArgValue)(double value);
    void (*profileEndAlloc)(int64_t bytes);       // ends the innermost zone with the managed bytes it allocated
    void (*profileCounter)(const char* name, double value);  // name from profileName
    // v21: performance statistics (me/core/Performance.h, C# MultiEngine.Performance). Metric ids are
    // perf::MetricId; -1 = none. Texts returned are kept for the whole process.
    int32_t (*perfMetric)(const char* name, int32_t unit, int32_t kind, const char* group);
    int32_t (*perfFind)(const char* name);
    int32_t (*perfCount)();
    const char* (*perfName)(int32_t id);
    const char* (*perfGroup)(int32_t id);
    int32_t (*perfInfo)(int32_t id);  // unit | kind << 8 | watch << 16
    void (*perfSet)(int32_t id, double value);
    void (*perfAdd)(int32_t id, double value);
    float (*perfValue)(int32_t id);
    double (*perfCurrent)(int32_t id);
    int32_t (*perfStats)(int32_t id, uint32_t frames, float* out);  // average, min, max, median, p95, p99, low1, high1, samples
    uint32_t (*perfHistory)(int32_t id, float* out, uint32_t capacity);
    uint32_t (*perfFramesIn)(double seconds);
    uint64_t (*perfFrames)();
    int32_t (*perfWatch)(const char* zone);
    void (*perfUnwatch)(const char* zone);
    void (*perfSetSpikeThreshold)(float ms);
    float (*perfSpikeThreshold)();
    uint64_t (*perfSpikeCount)();
    uint32_t (*perfSpikes)(void* out, uint32_t capacity);  // perf::Spike[]
    uint32_t (*perfSummary)(char* buffer, uint32_t capacity, uint32_t frames);
    int32_t (*perfWriteCsv)(const char* file, uint32_t frames);
    void (*perfStartBenchmark)(double seconds, const char* file);
    int32_t (*perfBenchmarkState)();  // 0 none, 1 running, 2 finished
    void (*processSendServerStats)(void* process, uint32_t client, float interval);
    // v22: C# [Predicted] on a component (registration only; docs/design/realtime-interactions.md)
    int32_t (*componentSetPredicted)(void* components, const char* name);
    // v23: a message to the players around a position (MapInstance::sendRpcAround)
    void (*serverSendAround)(void* server, const float* position6, float radius, uint32_t rpc, const uint8_t* data, uint32_t length, int32_t reliable);
    // v24: the project's files for game code (MultiEngine.Assets; me::activeAssets()): in the editor the project,
    // in a build its Content folder. Paths are relative to the project ("Assets/Data/Items.json").
    uint32_t (*assetsList)(int32_t type, const char* folder, uint64_t* out, uint32_t capacity);  // me::AssetType (0: all); returns the total
    uint32_t (*assetPath)(uint64_t id, char* buffer, uint32_t capacity);  // returns the path's length (0: no such asset)
    uint64_t (*assetByPath)(const char* relative);                         // 0: no such file
    int32_t (*assetType)(uint64_t id);                                     // me::AssetType (0: no such asset)
    int64_t (*assetReadText)(uint64_t id, char* buffer, int64_t capacity);  // bytes of a text asset (copied up to capacity); -1: none
    // v25: host co-op (ISessionControl::openToNetwork): the local game takes players over the network too.
    // 1 = open, 0 = refused with the reason in error (UTF-8, as much as fits). port 0: the project's port.
    int32_t (*sessionOpenToNetwork)(void* client, uint32_t port, char* error, uint32_t capacity);
    void (*sessionCloseToNetwork)(void* client);
    int32_t (*sessionOpenToNetworkActive)(void* client);
    // v26: how friends reach a game opened to the network (ISessionControl::networkReach). what: 0 the public address,
    // 1 the join code, 2 the address over a platform's network ("steam:..."); 3 the address the client is connected to,
    // 4 the players who came over the network (a number). Returns the text's length (copied up to capacity with a terminating zero); 0: not known.
    uint32_t (*sessionNetworkReach)(void* client, int32_t what, char* buffer, uint32_t capacity);
    // v27: the player is the host of a local game, not a friend who joined it (IInstanceHost::isHost).
    int32_t (*processIsHost)(void* process, uint32_t client);
    // v29: several people on one screen (me/runtime/LocalPlayers.h). localPlayers: the total, up to capacity copied.
    // localPlayerAdd: the new player's number, -1 with the reason in error. localPlayerSet: the devices and the view.
    // localPlayerLayout: layout >= 0 sets me::SplitScreenLayout; returns the one now. localPlayerFirstIndex: the client
    // index of the screen's first player (whose prefs the others fall back to).
    int32_t (*localPlayers)(void* client, LocalPlayerInfo* out, int32_t capacity);
    int32_t (*localPlayerNumber)(void* client);
    int32_t (*localPlayerFirstIndex)(void* client);
    int32_t (*localPlayerAdd)(void* client, int32_t gamepad, int32_t keyboardAndMouse, char* error, uint32_t capacity);
    int32_t (*localPlayerRemove)(void* client, int32_t number);
    int32_t (*localPlayerSet)(void* client, const LocalPlayerInfo* info);
    int32_t (*localPlayerLayout)(void* client, int32_t layout);
    // v31: the keys behind Curve fields (me/core/Curve.h: internCurve, curveOf). curveRead returns the number of keys, up to
    // capacity copied.
    uint64_t (*curveAdd)(const CurveKeyData* keys, int32_t count, int32_t before, int32_t after);
    int32_t (*curveRead)(uint64_t id, CurveKeyData* out, int32_t capacity, int32_t* before, int32_t* after);
    // v32: the curve of an entity's Spline (me/world/Spline.h), in world space and meters along it. splineLength: 0 = no curve.
    // splinePlace: position (a WorldPosition, six floats), rotation xyzw (looking along the curve), tangent xyz; 1 = found. splineClosest: 0 = no curve.
    float (*splineLength)(void* world, uint32_t entity);
    int32_t (*splinePlace)(void* world, uint32_t entity, float distance, float* outPlace13);
    float (*splineClosest)(void* world, uint32_t entity, const float* point6);
    // v34: [Component(NetPriority = ...)] (ComponentRegistry::setNetPriority)
    int32_t (*componentSetNetPriority)(void* components, const char* name, float priority);
    // v35: loading screens (me/runtime/LoadingScreen.h). Of a client's person: a hold of the game's code, what it says
    // (LoadingChange), the screen's state (returns the length of the step's text) and the document's variables (LoadingVar::Kind).
    uint64_t (*loadingHold)(void* client, const char* text);
    void (*loadingChange)(void* client, uint64_t hold, int32_t change, float progress, const char* text);
    uint32_t (*loadingState)(void* client, LoadingStateInfo* out, char* step, uint32_t capacity);
    void (*loadingSetVar)(void* client, const char* name, int32_t kind, const char* text, double number);
    // ... which a map instance asks its players for (player 0: everybody who is or comes there).
    uint64_t (*serverLoadingBegin)(void* server, uint32_t player, const char* text);
    void (*serverLoadingChange)(void* server, uint64_t hold, int32_t change, float progress, const char* text);
    int32_t (*serverLoadingCovered)(void* server, uint64_t hold);
    int32_t (*serverIsLoading)(void* server, uint32_t player);
    // Work.Yield: ms a frame (client) or a tick (server) that queued work of game code may take now, by the project's settings.
    float (*workBudget)(void* client, void* server);
    // Assets loaded ahead (me/maps/Preload.h). client or server: whose; preloadMap is a client's.
    uint64_t (*preloadBegin)(void* client, void* server, const uint64_t* assets, int32_t count);
    uint64_t (*preloadMap)(void* client, const char* map);
    float (*preloadProgress)(uint64_t preload);
    void (*preloadEnd)(uint64_t preload);
};

// Filled in by C# (MultiEngine.Interop.Bootstrap.Init). Mirrors ManagedExports.cs.
struct ManagedExports {
    int32_t (*registerTypes)(void* components, void* rpcs);
    int64_t (*createServerWorld)(void* server, void* world);
    int64_t (*createClientWorld)(void* client, void* world, int32_t clientIndex);
    void (*destroyWorld)(int64_t handle);
    // OnStart of the systems, for budgetMs (0: all of them): 1 when every one ran, 0 when it is to be called again.
    int32_t (*start)(int64_t handle, double budgetMs);
    void (*tick)(int64_t handle, float dt);
    void (*playerConnected)(int64_t handle, uint32_t client);
    void (*playerDisconnected)(int64_t handle, uint32_t client);
    void (*rpc)(int64_t handle, uint32_t from, uint32_t rpc, const uint8_t* data, int32_t length);
    void (*entitySpawned)(int64_t handle, uint32_t entity);
    void (*entityDespawned)(int64_t handle, uint32_t entity);
    void (*componentChanged)(int64_t handle, uint32_t entity, uint16_t component, uint64_t mask);
    void (*componentRemoved)(int64_t handle, uint32_t entity, uint16_t component);
    int32_t (*reload)(int32_t allowSchemaChange);  // 1 = ok
    // v7: the process as C# sees it (role, project or game folder, project settings, enabled
    // modules, command line), as JSON. Sent after init and whenever the settings change.
    void (*configure)(const char* json);
    // v8: a request to the C# part of a package (any thread), e.g. the editor's database browser
    // (package "me.database"). JSON in, JSON out; the answer is freed with freeString.
    char* (*packageRequest)(const char* package, const char* json);
    void (*freeString)(char* text);
    // v10: the editor calls C# editor extensions (MultiEngine.Editor): draw a window, run a menu
    // item, draw toolbar items or a component inspector. op / arguments: ManagedEditor.cpp.
    int32_t (*editorCall)(int32_t op, int64_t a, int64_t b, const char* text);
    // v12: global game code of a server process (GlobalSystem): process = me::IInstanceHost*,
    // world = its own world (never replicated).
    int64_t (*createGlobalWorld)(void* process, void* world);
    // v12: a player came from another map instance (arrived != 0, entity: theirs here) or is leaving for one.
    void (*playerMoved)(int64_t handle, uint32_t client, uint32_t entity, int32_t arrived);
    // v16: a player asks to pause / resume the server (global world handle): 1 yes, 0 no, -1 no opinion.
    int32_t (*pauseRequested)(int64_t handle, uint32_t client, int32_t pause);
    // v17: a paused server: code waiting after an await may go on (no tick).
    void (*idle)(int64_t handle);
    // v21: once per frame (main thread, perf::frame): out[0] the C# heap in bytes, out[1] garbage
    // collections so far, out[2] their total pause in ms. C# raises Performance.Spike here too.
    void (*perfSample)(double* out);
};

// int Init(NativeApi* api, const char* gameAssemblyDirUtf8, ManagedExports* exports) — returns 0 on success.
// Engine.Managed.dll is loaded from the engine; Game.*.dll from the project's Library/Managed.
using ManagedInitFn = int32_t (*)(const NativeApi* api, const char* gameDir, ManagedExports* exports);

}  // namespace me::abi
