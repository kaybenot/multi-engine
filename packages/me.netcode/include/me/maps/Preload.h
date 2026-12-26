#pragma once
// Assets loaded ahead of their use (docs/design/loading-screens.md, C#: Assets.PreloadAsync, Maps.PreloadAsync): a boss before
// its door opens, the next map while the player walks to it. A preload keeps them in memory until it is ended.
//
//   const uint64_t p = beginPreload({dragonPrefab}, true);
//   ... every frame: if (preloadProgress(p) >= 1.0f) ...
//   endPreload(p);
//
// A prefab brings everything it refers to. "Ready" is more than read from the disk: packages make what a frame would stop
// for (AssetPreparer: meshes and textures on the graphics card and compiled materials by the renderer, collision shapes by
// me.physics). A server prepares only what a server uses.
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"

namespace me {

// Makes assets ready beyond reading them. A package registers one for as long as it runs. Called one at a time, from the
// thread of whoever preloads; `client`: a client's preload, on the thread that draws.
class AssetPreparer {
public:
    virtual ~AssetPreparer() = default;
    // Starts what is needed (the first time) and says whether it is done. Asked again every frame until it is. An asset that
    // cannot be prepared counts as done.
    virtual bool prepare(const AssetInfo& asset, bool client) = 0;
    // Starts to look what a map refers to (its files are read for it) and says whether mapAssets() has it without a wait.
    virtual bool findMapAssets(const std::string& /*map*/) { return true; }
    // The assets of a map, for who knows its files. False: not this one.
    virtual bool mapAssets(const std::string& /*map*/, std::vector<AssetId>& /*out*/) { return false; }
};
void addAssetPreparer(AssetPreparer* preparer);
void removeAssetPreparer(AssetPreparer* preparer);

// Thread-safe (map instances tick side by side). Returns the preload's number.
uint64_t beginPreload(std::span<const AssetId> assets, bool client);
// A client's: everything a map refers to; a web game downloads its files first.
uint64_t beginMapPreload(std::string map);
// 0..1, does a part of the work: call it once a frame. 1 for an unknown number. Assets that failed to load do not hold it up.
float preloadProgress(uint64_t preload);
void endPreload(uint64_t preload);
// Every one that a stopped world left behind ends with it: the owner is a MapInstance* or ClientHost*.
void setPreloadOwner(uint64_t preload, const void* owner);
void endPreloadsOf(const void* owner);

}  // namespace me
