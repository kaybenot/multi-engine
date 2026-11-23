#include "me/navigation/NavMeshStreamer.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include <DetourAlloc.h>
#include <DetourNavMesh.h>

#include "me/core/Log.h"
#include "me/navigation/NavMeshFiles.h"

namespace me::nav {

struct NavMeshStreamer::State {
    std::filesystem::path folder;
    std::vector<std::unique_ptr<LoadedAgentMesh>> meshes;  // per agent type asked for (null: not in the files)
    struct Loaded {
        bool pending = true;
        std::vector<std::vector<dtTileRef>> tiles;  // per agent type
    };
    std::map<Cell, Loaded> cells;
    std::vector<Cell> wanted;

    // the reading thread
    struct Result {
        Cell cell;
        std::vector<std::vector<TileData>> tiles;  // per agent type
        std::string error;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Cell> requests;
    std::deque<Result> results;
    bool stop = false;
    std::thread worker;

    ~State() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        wake.notify_all();
        if (worker.joinable()) worker.join();
    }

    void work() {
        profiling::setThreadName("Navmesh streaming");
        for (;;) {
            Cell cell;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return stop || !requests.empty(); });
                if (stop) return;
                cell = requests.front();
                requests.pop_front();
            }
            Result r;
            r.cell = cell;
            r.tiles.resize(meshes.size());
            for (size_t i = 0; i < meshes.size(); ++i)  // (the type's name never changes: safe to read here)
                if (meshes[i] && !readNavMeshCell(folder, meshes[i]->type.name, cell.first, cell.second, r.tiles[i], &r.error)) r.tiles[i].clear();
            std::lock_guard lock(mutex);
            results.push_back(std::move(r));
        }
    }

    void remove(Loaded& cell) {
        for (size_t i = 0; i < cell.tiles.size() && i < meshes.size(); ++i)
            for (dtTileRef ref : cell.tiles[i]) {
                LoadedAgentMesh& m = *meshes[i];
                const dtMeshTile* tile = m.mesh->getTileByRef(ref);
                if (!tile || !tile->header) continue;
                m.bytes -= static_cast<uint64_t>(tile->dataSize);
                m.polygons -= static_cast<uint64_t>(tile->header->polyCount);
                --m.tiles;
                m.mesh->removeTile(ref, nullptr, nullptr);  // (frees the data: added with DT_TILE_FREE_DATA)
            }
        cell.tiles.clear();
    }

    void add(Loaded& cell, const Result& r) {
        cell.pending = false;
        cell.tiles.resize(meshes.size());
        for (size_t i = 0; i < r.tiles.size(); ++i) {
            if (!meshes[i]) continue;
            LoadedAgentMesh& m = *meshes[i];
            for (const TileData& t : r.tiles[i]) {
                if (t.mesh.empty()) continue;
                auto* data = static_cast<unsigned char*>(dtAlloc(static_cast<int>(t.mesh.size()), DT_ALLOC_PERM));
                if (!data) continue;
                std::memcpy(data, t.mesh.data(), t.mesh.size());
                dtTileRef ref = 0;
                if (dtStatusFailed(m.mesh->addTile(data, static_cast<int>(t.mesh.size()), DT_TILE_FREE_DATA, 0, &ref))) {
                    dtFree(data);
                    logWarn("navigation: tile {},{} of {} could not be added", t.x, t.z, m.type.name);
                    continue;
                }
                cell.tiles[i].push_back(ref);
                ++m.tiles;
                m.polygons += t.polygons;
                m.bytes += t.mesh.size();
                m.maxPolys = std::max(m.maxPolys, t.polygons);
            }
        }
    }
};

NavMeshStreamer::NavMeshStreamer() = default;
NavMeshStreamer::~NavMeshStreamer() = default;

bool NavMeshStreamer::open(const std::filesystem::path& folder, const std::vector<NavAgentType>& agentTypes, std::string* error) {
    state_.reset();
    NavMeshBake index;
    std::vector<uint32_t> tileCounts;
    if (!readNavMeshIndex(folder, index, &tileCounts, error)) return false;
    if (index.mapCellSize <= 0.0f) {
        if (error) *error = folder.string() + " was not baked for a streaming map (one file per map cell)";
        return false;
    }
    auto s = std::make_unique<State>();
    s->folder = folder;
    s->meshes.resize(agentTypes.size());
    for (size_t i = 0; i < agentTypes.size(); ++i)
        for (size_t k = 0; k < index.agents.size(); ++k) {
            if (index.agents[k].type.name != agentTypes[i].name) continue;
            auto m = std::make_unique<LoadedAgentMesh>();
            m->type = index.agents[k].type;
            m->settingsHash = index.agents[k].settingsHash;
            // room for every tile of the map (the cells loaded at once are far fewer; Detour needs the count up front)
            AgentMesh none;
            none.type = m->type;
            m->mesh = createNavMesh(none, index.tileSize, std::max<uint32_t>(tileCounts[k], 1u), nullptr, nullptr, nullptr, error);
            if (!m->mesh) return false;
            m->tiles = 0;
            s->meshes[i] = std::move(m);
            break;
        }
    cellSize_ = index.mapCellSize;
    state_ = std::move(s);
    state_->worker = std::thread([s = state_.get()] { s->work(); });
    return true;
}

void NavMeshStreamer::update(const std::vector<Cell>& cells) {
    if (!state_) return;
    State& s = *state_;
    std::vector<Cell>& wanted = s.wanted;  // (reused)
    wanted.assign(cells.begin(), cells.end());
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    // cells not wanted any more: their tiles go (a cell still being read is forgotten: its result is dropped)
    for (auto it = s.cells.begin(); it != s.cells.end();) {
        if (std::binary_search(wanted.begin(), wanted.end(), it->first)) {
            ++it;
            continue;
        }
        s.remove(it->second);
        it = s.cells.erase(it);
    }
    // new cells: read on the thread
    bool asked = false;
    for (const Cell& c : wanted) {
        if (s.cells.count(c)) continue;
        s.cells.emplace(c, State::Loaded{});
        std::lock_guard lock(s.mutex);
        s.requests.push_back(c);
        asked = true;
    }
    if (asked) s.wake.notify_one();
    // what the thread has read: into the meshes
    std::deque<State::Result> arrived;
    {
        std::lock_guard lock(s.mutex);
        arrived.swap(s.results);
    }
    for (const State::Result& r : arrived) {
        auto it = s.cells.find(r.cell);
        if (it == s.cells.end() || !it->second.pending) continue;
        if (!r.error.empty()) logWarn("navigation: cell {},{} of {}: {}", r.cell.first, r.cell.second, s.folder.filename().string(), r.error);
        s.add(it->second, r);
    }
}

const LoadedAgentMesh* NavMeshStreamer::agentMesh(uint32_t agentType) const {
    return state_ && agentType < state_->meshes.size() ? state_->meshes[agentType].get() : nullptr;
}

NavMeshStreamer::Stats NavMeshStreamer::stats() const {
    Stats st;
    if (!state_) return st;
    for (const auto& [cell, loaded] : state_->cells) {
        if (loaded.pending) ++st.pending;
        else ++st.cells;
    }
    for (const auto& m : state_->meshes)
        if (m) {
            st.tiles += m->tiles;
            st.bytes += m->bytes;
        }
    return st;
}

}  // namespace me::nav
