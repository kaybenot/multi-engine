#pragma once
// Evaluating a terrain graph for a terrain (CPU, multithreaded, deterministic).
//
// The terrain's samples (resolution x resolution over size meters) are the core region of a world
// lattice. Each node is computed over the region its consumers need: the core for the outputs,
// grown by every node downstream that looks around (blur, erosion, ...). So a node near the
// terrain's edge sees what lies beyond it, and terrains side by side with the same graph and seed
// meet without seams.
//
// Results are cached per node: evaluating again after an edit recomputes only the edited node and
// what depends on it (and nodes whose region or terrain changed). The cache key of a node is a
// hash of its type, values, inputs' keys, the seed and where it is evaluated.
//
// The design leaves room for evaluating nodes on the GPU later (a node definition could get a
// compute variant); v1 is CPU only.
#include <condition_variable>
#include <cstdint>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "GraphNodes.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainData.h"

namespace me::terraingraph {

// How many threads a graph is evaluated on. The threads are the process's job system (me/core/JobSystem.h);
// parallelFor splits [0, count) into items that never depend on the number of threads (results are the same
// with 1 thread or 32).
class WorkerPool {
public:
    explicit WorkerPool(unsigned threads = 0);  // 0: the machine's hardware threads
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    unsigned threads() const { return threads_; }
    void parallelFor(int count, const std::function<void(int index)>& fn);

private:
    unsigned threads_ = 1;
};

struct EvalRequest {
    Vec3 origin;                // world position of the terrain's corner
    float size = 1024.0f;       // meters per side
    uint32_t resolution = 129;  // samples per side
    uint32_t maskResolution = 0;  // texels per side of the masks (0: no masks)
    uint32_t seed = 1;
    const std::vector<float>* current = nullptr;  // the terrain's generated layer (Current Generated)
    uint32_t currentResolution = 0;
    bool allNodes = false;      // also nodes that feed no output (thumbnails of every node)
};

struct EvalResult {
    std::vector<float> heights;      // resolution^2, meters above the terrain's corner
    std::vector<TerrainMask> masks;  // maskResolution^2 each
    std::map<NodeId, std::string> nodeErrors;
    std::string error;               // the graph cannot be evaluated (no Height Output, ...)
    bool ok() const { return error.empty(); }
};

class Evaluator {
public:
    explicit Evaluator(unsigned threads = 0);

    // Reads the file of Existing Heightmap: asset id (hex) -> heightmap. Each is read once and kept. The editor sets it; games
    // have no heightmap files, so there the node says that it cannot be read.
    using HeightmapReader = std::function<bool(const std::string& assetId, Heightmap& out)>;
    void setHeightmapReader(HeightmapReader reader);
    void clearFiles();  // a heightmap file changed

    bool evaluate(const Graph& graph, const EvalRequest& request, EvalResult& result);

    // After evaluate: a node's output over the terrain (the core region), and its value range.
    const Field* output(NodeId node, int port) const;
    Range range(NodeId node, int port) const;
    Region core() const { return core_; }
    size_t computedLast() const { return computed_; }  // nodes computed by the last evaluate (the rest came from the cache)
    void clearCache() { cache_.clear(); }

private:
    struct Cached {
        uint64_t key = 0;
        std::vector<Field> fields;
        Curve curve;
        std::vector<Range> ranges;
        std::string error;
    };
    WorkerPool pool_;
    std::map<NodeId, Cached> cache_;
    Region core_;
    size_t computed_ = 0;
    HeightmapReader reader_;
    std::map<std::string, std::unique_ptr<Heightmap>> files_;
    std::mutex filesMutex_;
};

// An evaluator several threads may use at a time: it keeps its cache for whoever comes first (generating the same terrain again
// is quicker), and a call that finds it at work evaluates on its own. A playing game generates many terrains at once.
class SharedEvaluator {
public:
    void setHeightmapReader(Evaluator::HeightmapReader reader);  // before the first evaluate
    void clearFiles() { stale_ = true; }                          // a heightmap file changed (the next evaluate reads them again)
    bool evaluate(const Graph& graph, const EvalRequest& request, EvalResult& result);

private:
    Evaluator evaluator_;
    Evaluator::HeightmapReader reader_;
    std::atomic<bool> busy_{false}, stale_{false};
};

// Value ranges of every node's outputs (no evaluation needed).
std::map<NodeId, std::vector<Range>> graphRanges(const Graph& graph);

}  // namespace me::terraingraph
