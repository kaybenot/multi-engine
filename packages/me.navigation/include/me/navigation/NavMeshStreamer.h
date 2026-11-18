#pragma once
// Navigation meshes of a streaming map, a cell at a time (package me.navigation): what a client of an open world
// keeps instead of the whole mesh. One mesh per agent type, sized for every tile of the map but holding only the
// tiles of the cells it is given (<map>.navmesh/<agent>/<x>_<z>.navtiles, one file per map cell); new cells are
// read on a thread of their own, cells no longer given are removed. NavigationClient gives it the cells of its
// CellStreamer's Full ring.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "me/navigation/NavMesh.h"

namespace me::nav {

class NavMeshStreamer {
public:
    using Cell = std::pair<int32_t, int32_t>;  // (x, z): the navigation cells (the bake's map cell size)

    NavMeshStreamer();
    ~NavMeshStreamer();  // stops the reading thread
    NavMeshStreamer(const NavMeshStreamer&) = delete;
    NavMeshStreamer& operator=(const NavMeshStreamer&) = delete;

    // The folder of a map baked for streaming (navmesh.json with mapCellSize > 0): an empty mesh for each of the
    // agent types the files have. False when it is not one (error says why).
    bool open(const std::filesystem::path& folder, const std::vector<NavAgentType>& agentTypes, std::string* error = nullptr);
    float cellSize() const { return cellSize_; }

    // The cells that should be in the meshes (any order; duplicates are fine): the new ones are asked from the
    // thread, the ones not given any more are removed, the ones the thread has read are added. Every frame.
    void update(const std::vector<Cell>& wanted);

    // An agent type's mesh (null: the files have none). The pointer stays while the streamer lives.
    const LoadedAgentMesh* agentMesh(uint32_t agentType) const;

    struct Stats {
        uint32_t cells = 0;    // in the meshes
        uint32_t pending = 0;  // being read
        uint32_t tiles = 0;    // of every agent type
        uint64_t bytes = 0;
    };
    Stats stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
    float cellSize_ = 0.0f;
};

}  // namespace me::nav
