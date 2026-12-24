#include "me/maps/CellStreamer.h"
#include "me/core/Performance.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <tuple>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"

namespace me {
namespace fs = std::filesystem;

namespace {

class FolderSource final : public ICellSource {
public:
    explicit FolderSource(fs::path folder) : folder_(std::move(folder)) {}
    CellIndex index() const override {
        CellIndex i;
        i.read(folder_);
        return i;
    }
    nlohmann::json load(CellCoord c) const override { return loadCell(folder_, c); }

private:
    fs::path folder_;
};

class MemorySource final : public ICellSource {
public:
    MemorySource(std::shared_ptr<const CellSplit> cells, float cellSize) : cells_(std::move(cells)), cellSize_(cellSize) {}
    CellIndex index() const override {
        CellIndex i;
        i.cellSize = cellSize_;
        for (const auto& [c, scene] : cells_->cells) {
            CellIndex::Entry e;
            e.cell = c;
            e.entities = static_cast<uint32_t>(scene["entities"].size());
            i.cells.push_back(e);
        }
        return i;
    }
    nlohmann::json load(CellCoord c) const override {
        auto it = cells_->cells.find(c);  // the split is never changed: safe from any thread
        return it == cells_->cells.end() ? nlohmann::json::object() : it->second;
    }

private:
    std::shared_ptr<const CellSplit> cells_;
    float cellSize_;
};

// Distance on the XZ plane from p to the nearest point of a cell.
float distanceToCell(Vec3 p, CellCoord c, float size) {
    const float x0 = static_cast<float>(c.x) * size, z0 = static_cast<float>(c.z) * size;
    const float dx = std::max({x0 - p.x, 0.0f, p.x - (x0 + size)});
    const float dz = std::max({z0 - p.z, 0.0f, p.z - (z0 + size)});
    return std::sqrt(dx * dx + dz * dz);
}

std::string hexId(uint64_t id) {
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(id));
    return hex;
}

}  // namespace

std::shared_ptr<ICellSource> cellsFromFolder(const fs::path& folder) { return std::make_shared<FolderSource>(folder); }
std::shared_ptr<ICellSource> cellsFromMemory(std::shared_ptr<const CellSplit> cells, float cellSize) {
    return std::make_shared<MemorySource>(std::move(cells), cellSize);
}

CellStreamer::CellStreamer(std::shared_ptr<ICellSource> source, StreamingSettings settings)
    : source_(std::move(source)), settings_(settings) {
    index_ = source_->index();
    const float size = index_.cellSize > 0.0f ? index_.cellSize : 256.0f;
    if (settings_.fullDistance <= 0.0f) settings_.fullDistance = size;
    if (settings_.reducedDistance <= 0.0f) settings_.reducedDistance = size * 2.0f;
    if (settings_.hlodDistance <= 0.0f) settings_.hlodDistance = size * 6.0f;
    settings_.reducedDistance = std::max(settings_.reducedDistance, settings_.fullDistance);
    settings_.hlodDistance = std::max(settings_.hlodDistance, settings_.reducedDistance);
    settings_.hysteresis = std::max(settings_.hysteresis, 1.0f);
    settings_.entitiesPerFrame = std::max<uint32_t>(settings_.entitiesPerFrame, 1);
    for (const CellIndex::Entry& e : index_.cells) cells_[e.cell].hlod = e.hlod;
}

CellStreamer::~CellStreamer() {
    reads_.clear();
    reads_.wait();  // the cell being read uses the source and the index
}

CellLevel CellStreamer::levelOf(CellCoord c) const {
    auto it = cells_.find(c);
    return it == cells_.end() ? CellLevel::None : it->second.level;
}

CellLevel CellStreamer::wanted(CellCoord c, const Cell& cell, Vec3 center) const {
    const float d = distanceToCell(center, c, index_.cellSize);
    auto within = [&](CellLevel level, float distance) {
        // keeping a level needs only distance * hysteresis; getting it, the distance itself
        return d <= (cell.level >= level ? distance * settings_.hysteresis : distance);
    };
    if (within(CellLevel::Full, settings_.fullDistance)) return CellLevel::Full;
    if (within(CellLevel::Reduced, settings_.reducedDistance)) return CellLevel::Reduced;
    if (cell.hlod && within(CellLevel::Hlod, settings_.hlodDistance)) return CellLevel::Hlod;
    return CellLevel::None;
}

void CellStreamer::request(CellCoord c, CellLevel level, uint64_t hlod, float distance) {
    {
        std::lock_guard lock(mutex_);
        const uint64_t generation = nextGeneration_++;
        generations_[c] = generation;
        requests_.emplace_back(distance, Request{c, level, hlod, generation});
    }
    reads_.run([this] { readNearest(); });
}

void CellStreamer::unload(World& world, CellCoord, Cell& cell) {
    for (EntityId e : cell.entities) world.destroy(e);
    stats_.entities -= std::min(stats_.entities, cell.entities.size());
    cell.entities.clear();
    cell.level = CellLevel::None;
    cell.bytes = 0;
    ++stats_.unloads;
}

void CellStreamer::update(World& world, Vec3 center) {
    ME_PROFILE_SCOPE("Cell streaming");
    // 1. What each cell should be now: unloads right away, loads nearest first while the memory
    // budget (estimated from the cells loaded so far) allows. Cells on their way are left alone: a
    // level no longer wanted is corrected when they arrive.
    std::vector<std::tuple<float, CellCoord, CellLevel>> loads;
    size_t loadedBytes = 0, loadedCells = 0, coming = 0;
    for (auto& [c, cell] : cells_) {
        if (cell.level != CellLevel::None) {
            loadedBytes += cell.bytes;
            ++loadedCells;
        }
        if (cell.pending) {
            if (cell.level == CellLevel::None) ++coming;
            continue;
        }
        const CellLevel want = wanted(c, cell, center);
        if (want == cell.level) continue;
        if (want == CellLevel::None) {
            loadedBytes -= std::min(loadedBytes, cell.bytes);
            loadedCells -= loadedCells > 0 ? 1 : 0;
            unload(world, c, cell);
            continue;
        }
        loads.emplace_back(distanceToCell(center, c, index_.cellSize), c, want);
    }
    std::sort(loads.begin(), loads.end(), [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });
    const size_t perCell = loadedCells > 0 ? loadedBytes / loadedCells : 0;
    size_t projected = loadedBytes + coming * perCell;
    // Room for a cell: loaded cells clearly farther than it make way (half a cell: two at about the same distance do not
    // push each other out in turns).
    auto makeRoom = [&](size_t bytes, float distance) {
        while (projected + bytes > settings_.memoryBudget) {
            Cell* farthest = nullptr;
            float at = distance + index_.cellSize * 0.5f;
            for (auto& [c, cell] : cells_) {
                if (cell.level == CellLevel::None || cell.pending) continue;
                if (const float d = distanceToCell(center, c, index_.cellSize); d > at) at = d, farthest = &cell;
            }
            if (!farthest) return false;
            projected -= std::min(projected, farthest->bytes);
            unload(world, {}, *farthest);
        }
        return true;
    };
    for (const auto& [d, c, want] : loads) {
        Cell& cell = cells_[c];
        const size_t estimate = cell.knownBytes ? cell.knownBytes : perCell;
        // (a single cell larger than the budget is loaded all the same: better than nothing around the camera)
        if (estimate > 0 && want > cell.level && projected > cell.bytes && !makeRoom(estimate - std::min(estimate, cell.bytes), d)) break;  // the rest would not fit
        cell.pending = true;
        if (want > cell.level) projected += estimate - std::min(estimate, cell.bytes);
        request(c, want, cell.hlod, d);
    }

    // 2. What the worker finished.
    {
        std::lock_guard lock(mutex_);
        while (!results_.empty()) {
            arrived_.push_back(std::move(results_.front()));
            results_.pop_front();
        }
    }
    uint32_t budget = settings_.entitiesPerFrame;
    std::vector<std::string> ignored;
    while (!arrived_.empty() && budget > 0) {
        Result& r = arrived_.front();
        Cell& cell = cells_[r.cell];
        bool stale = false;
        {
            std::lock_guard lock(mutex_);
            auto g = generations_.find(r.cell);
            stale = g == generations_.end() || g->second != r.generation;
        }
        if (stale) {  // a newer request for this cell is on its way
            for (EntityId e : r.made) world.destroy(e);
            arrived_.pop_front();
            continue;
        }
        while (r.created < r.entities.size() && budget > 0) {
            ignored.clear();
            const EntityId e = scene::loadEntity(world, r.entities[r.created++], &ignored, false);  // a local id
            if (e != kInvalidEntity) r.made.push_back(e);
            --budget;
        }
        if (r.created < r.entities.size()) break;  // the rest next frame
        // Complete: the new level replaces the old one.
        unload(world, r.cell, cell);
        --stats_.unloads;  // a swap, not an unload
        cell.entities = std::move(r.made);
        cell.level = r.level;
        cell.bytes = cell.knownBytes = r.bytes;
        cell.pending = false;
        stats_.entities += cell.entities.size();
        stats_.lastLoadMs = r.ms;
        stats_.averageLoadMs += (r.ms - stats_.averageLoadMs) * 0.1f;
        ++stats_.loads;
        arrived_.pop_front();
    }

    // 3. The memory budget: the farthest loaded cells go first.
    size_t bytes = 0;
    for (const auto& [c, cell] : cells_) bytes += cell.bytes;
    if (bytes > settings_.memoryBudget) {
        std::vector<std::pair<float, CellCoord>> loaded;
        for (const auto& [c, cell] : cells_)
            if (cell.level != CellLevel::None) loaded.emplace_back(distanceToCell(center, c, index_.cellSize), c);
        std::sort(loaded.begin(), loaded.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        if (!loaded.empty()) loaded.pop_back();  // the nearest stays, whatever it takes
        for (const auto& [d, c] : loaded) {
            if (bytes <= settings_.memoryBudget) break;
            Cell& cell = cells_[c];
            bytes -= cell.bytes;
            unload(world, c, cell);
        }
    }

    stats_ = Stats{0, 0, 0, 0, stats_.entities, 0, stats_.lastLoadMs, stats_.averageLoadMs, stats_.loads, stats_.unloads};
    for (const auto& [c, cell] : cells_) {
        stats_.bytes += cell.bytes;
        stats_.pending += cell.pending ? 1u : 0u;
        if (cell.level == CellLevel::Full) ++stats_.full;
        else if (cell.level == CellLevel::Reduced) ++stats_.reduced;
        else if (cell.level == CellLevel::Hlod) ++stats_.hlod;
    }
    // the profiler's Assets module and the performance statistics
    static const perf::MetricId cells = perf::metric("Assets: streamed cells", perf::Unit::Count, perf::Kind::Value, "Assets");
    static const perf::MetricId pending = perf::metric("Assets: cells loading", perf::Unit::Count, perf::Kind::Value, "Assets");
    static const perf::MetricId streamedBytes = perf::metric("Assets: streamed bytes", perf::Unit::Bytes, perf::Kind::Value, "Memory");
    perf::set(cells, stats_.full + stats_.reduced + stats_.hlod);
    perf::set(pending, stats_.pending);
    perf::set(streamedBytes, static_cast<double>(stats_.bytes));
}

void CellStreamer::unloadAll(World& world) {
    for (auto& [c, cell] : cells_)
        if (cell.level != CellLevel::None) unload(world, c, cell);
    for (Result& r : arrived_)
        for (EntityId e : r.made) world.destroy(e);
    arrived_.clear();
    std::lock_guard lock(mutex_);
    requests_.clear();
    results_.clear();
    generations_.clear();
    for (auto& [c, cell] : cells_) cell.pending = false;
}

void CellStreamer::readNearest() {
    ME_PROFILE_SCOPE("Map streaming: read cell");
    {
        Request req;
        {
            std::lock_guard lock(mutex_);
            if (requests_.empty()) return;  // (dropped by unloadAll())
            auto nearest = std::min_element(requests_.begin(), requests_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            req = nearest->second;
            requests_.erase(nearest);
            auto g = generations_.find(req.cell);
            if (g == generations_.end() || g->second != req.generation) return;  // superseded
        }
        const auto started = std::chrono::steady_clock::now();
        Result result{req.cell, req.level, req.generation, {}, 0, {}, 0, 0.0f};
        if (req.level == CellLevel::Hlod) {
            // one entity: the baked mesh, centered on the cell
            const Vec3 center = cellCenter(req.cell, index_.cellSize);
            nlohmann::json e{{"components",
                              {{"MultiEngine.Transform", {{"position", {center.x, center.y, center.z}}}},
                               {"MultiEngine.Model", {{"mesh", hexId(req.hlod)}}},
                               {"MultiEngine.Static", nlohmann::json::object()}}}};
            result.entities.push_back(std::move(e));
            result.bytes = 4096;
        } else {
            nlohmann::json scene = source_->load(req.cell);
            result.bytes = scene.is_object() ? scene.dump().size() * 4 : 0;  // parsed JSON and entities: a rough guess
            if (auto it = scene.find("entities"); it != scene.end() && it->is_array())
                for (auto& entity : *it) {
                    const SceneLayer layer = sceneLayer(entity);
                    if (layer != SceneLayer::ClientOnly && layer != SceneLayer::Static) continue;  // the server sends the rest
                    if (req.level == CellLevel::Reduced) entity["components"].erase("MultiEngine.Collider");
                    entity.erase("id");
                    result.entities.push_back(std::move(entity));
                }
        }
        result.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::lock_guard lock(mutex_);
        results_.push_back(std::move(result));
    }
}

}  // namespace me
