#include "GraphEvaluator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

#include "me/core/Hash.h"
#include "me/core/JobSystem.h"

namespace me::terraingraph {

// ================================================================================ worker pool

WorkerPool::WorkerPool(unsigned threads) : threads_(threads) {
    if (threads_ == 0) threads_ = std::max(1u, std::thread::hardware_concurrency());
    if (threads_ > 1) JobSystem::instance().ensureWorkers(1);  // (starts the pool; it has the machine's threads)
}

void WorkerPool::parallelFor(int count, const std::function<void(int)>& fn) {
    if (count <= 0) return;
    if (threads_ <= 1 || count == 1) {
        for (int i = 0; i < count; ++i) fn(i);
        return;
    }
    // nested calls run on the calling thread (JobSystem::parallelFor)
    JobSystem::instance().parallelFor(
        static_cast<size_t>(count), 1,
        [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) fn(static_cast<int>(i));
        },
        threads_);
}

// ================================================================================ graph order

namespace {

// Nodes in an order where every node comes after the nodes feeding it (loops left out).
std::vector<const Node*> topological(const Graph& g) {
    std::map<NodeId, int> waiting;
    for (const Node& n : g.nodes) waiting[n.id] = 0;
    for (const Link& l : g.links)
        if (waiting.count(l.fromNode) && waiting.count(l.toNode)) ++waiting[l.toNode];
    std::vector<const Node*> order, ready;
    for (const Node& n : g.nodes)
        if (waiting[n.id] == 0) ready.push_back(&n);
    while (!ready.empty()) {
        const Node* n = ready.front();
        ready.erase(ready.begin());
        order.push_back(n);
        for (const Link& l : g.links)
            if (l.fromNode == n->id && waiting.count(l.toNode) && --waiting[l.toNode] == 0) ready.push_back(g.find(l.toNode));
    }
    return order;
}

uint64_t hashBytes(uint64_t h, const void* data, size_t size) {
    return fnv1a64(std::string_view(static_cast<const char*>(data), size), h);
}
template <class T>
uint64_t hashValue(uint64_t h, const T& v) {
    return hashBytes(h, &v, sizeof(T));
}
uint64_t hashString(uint64_t h, const std::string& s) { return hashBytes(hashValue(h, s.size()), s.data(), s.size()); }

}  // namespace

std::map<NodeId, std::vector<Range>> graphRanges(const Graph& g) {
    std::map<NodeId, std::vector<Range>> out;
    for (const Node* n : topological(g)) {
        const NodeDef* def = NodeLibrary::instance().find(n->type);
        if (!def) continue;
        std::vector<Range> in(def->inputs.size());
        for (size_t i = 0; i < def->inputs.size(); ++i) {
            const Link* l = g.linkTo(n->id, static_cast<int>(i));
            auto it = l ? out.find(l->fromNode) : out.end();
            if (it != out.end() && l->fromPort < static_cast<int>(it->second.size())) {
                in[i] = it->second[static_cast<size_t>(l->fromPort)];
            } else {
                const float v = g.value(*n, def->inputs[i].name);
                in[i] = {v, v};
            }
        }
        std::vector<Range> r;
        if (def->range) def->range(g, *n, in, r);
        const Range fallback = in.empty() ? Range{} : in[0];
        r.resize(def->outputs.size(), fallback);
        for (Range& x : r)
            if (x.min > x.max) std::swap(x.min, x.max);
        out[n->id] = std::move(r);
    }
    return out;
}

// ================================================================================ evaluator

Evaluator::Evaluator(unsigned threads) : pool_(threads) {}

void Evaluator::setHeightmapReader(HeightmapReader reader) {
    reader_ = std::move(reader);
    clearFiles();
}

void Evaluator::clearFiles() {
    std::lock_guard<std::mutex> lock(filesMutex_);
    files_.clear();
    // nodes reading files must run again
    for (auto it = cache_.begin(); it != cache_.end();) it = cache_.erase(it);
}

const Field* Evaluator::output(NodeId node, int port) const {
    auto it = cache_.find(node);
    if (it == cache_.end() || port < 0 || port >= static_cast<int>(it->second.fields.size()) || it->second.fields[static_cast<size_t>(port)].values.empty()) return nullptr;
    return &it->second.fields[static_cast<size_t>(port)];
}

Range Evaluator::range(NodeId node, int port) const {
    auto it = cache_.find(node);
    if (it == cache_.end() || port < 0 || port >= static_cast<int>(it->second.ranges.size())) return {};
    return it->second.ranges[static_cast<size_t>(port)];
}

bool Evaluator::evaluate(const Graph& g, const EvalRequest& req, EvalResult& result) {
    result = EvalResult{};
    computed_ = 0;
    const NodeLibrary& lib = NodeLibrary::instance();
    // ---- the outputs
    const Node* heightOut = nullptr;
    int heightOutputs = 0;
    for (const Node& n : g.nodes)
        if (n.type == "output.height") {
            heightOut = &n;
            ++heightOutputs;
        }
    if (heightOutputs != 1) {
        result.error = heightOutputs == 0 ? "The graph has no Height Output" : "The graph has more than one Height Output";
        return false;
    }
    if (req.resolution < 2 || !(req.size > 0.0f)) {
        result.error = "Nothing to generate (the terrain has no size)";
        return false;
    }
    // ---- the lattice: the terrain's samples, on a grid shared with its neighbors
    Lattice lattice;
    lattice.cell = req.size / static_cast<float>(req.resolution - 1);
    const double cell = lattice.cell;
    const int i0 = static_cast<int>(std::lround(static_cast<double>(req.origin.x) / cell));
    const int j0 = static_cast<int>(std::lround(static_cast<double>(req.origin.z) / cell));
    auto phase = [&](double origin, int index) { return std::round((origin - index * cell) * 1e6) / 1e6; };  // the same for neighbors
    lattice.phaseX = phase(req.origin.x, i0);
    lattice.phaseZ = phase(req.origin.z, j0);
    core_ = {i0, j0, i0 + static_cast<int>(req.resolution), j0 + static_cast<int>(req.resolution)};
    TerrainInfo terrain;
    terrain.originX = lattice.x(i0);
    terrain.originY = req.origin.y;
    terrain.originZ = lattice.z(j0);
    terrain.size = req.size;
    terrain.current = req.current;
    terrain.currentResolution = req.currentResolution;

    // ---- which nodes, over which regions
    const std::vector<const Node*> order = topological(g);
    if (order.size() != g.nodes.size()) {
        result.error = "The graph has a loop";
        return false;
    }
    std::map<NodeId, bool> needed;
    for (const Node& n : g.nodes) {
        const NodeDef* def = lib.find(n.type);
        needed[n.id] = req.allNodes || (def && def->output);
    }
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        if (needed[(*it)->id])
            for (const Link& l : g.links)
                if (l.toNode == (*it)->id) needed[l.fromNode] = true;
    const std::map<NodeId, std::vector<Range>> ranges = graphRanges(g);
    std::map<NodeId, Region> regions;
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const Node& n = **it;
        if (!needed[n.id]) continue;
        Region r;
        for (const Link& l : g.links) {
            if (l.fromNode != n.id || !needed[l.toNode]) continue;
            const Node* consumer = g.find(l.toNode);
            const NodeDef* cdef = consumer ? lib.find(consumer->type) : nullptr;
            int margin = 0;
            if (cdef && cdef->margin) {
                const EvalContext probe(*consumer, *cdef, g, lattice, regions[consumer->id], req.seed, terrain, pool_);
                margin = std::max(0, cdef->margin(probe));
            }
            r.merge(regions[l.toNode].expanded(margin));
        }
        if (r.empty()) r = core_;
        regions[n.id] = r;
    }
    // what the terrain's current heights are (Current Generated): part of that node's key
    uint64_t currentKey = 0;
    if (req.current && std::any_of(g.nodes.begin(), g.nodes.end(), [](const Node& n) { return n.type == "input.current"; }))
        currentKey = hashBytes(hashValue(0, req.currentResolution), req.current->data(), req.current->size() * sizeof(float));

    // ---- evaluate (or take from the cache)
    std::map<NodeId, uint64_t> keys;
    for (const Node* np : order) {
        const Node& n = *np;
        if (!needed[n.id]) continue;
        const NodeDef* def = lib.find(n.type);
        if (!def) {
            result.nodeErrors[n.id] = "Unknown node type " + n.type;
            continue;
        }
        const Region region = regions[n.id];
        uint64_t key = hashString(14695981039346656037ull, n.type);
        for (const auto& [k, v] : n.values) key = hashValue(hashString(key, k), v);
        for (const auto& [k, v] : n.texts) key = hashString(hashString(key, k), v);
        key = hashValue(hashValue(key, n.curve.before), n.curve.after);
        for (const CurveKey& k : n.curve.keys) {
            key = hashValue(hashValue(hashValue(hashValue(key, k.time), k.value), k.inTangent), k.outTangent);
            key = hashValue(hashValue(hashValue(key, k.inWeight), k.outWeight), k.interpolation);
        }
        key = hashValue(hashValue(hashValue(hashValue(key, req.seed), n.id), lattice.cell), lattice.phaseX);
        key = hashValue(hashValue(hashValue(key, lattice.phaseZ), region.x0), region.z0);
        key = hashValue(hashValue(hashValue(key, region.x1), region.z1), terrain.originY);
        key = hashValue(hashValue(hashValue(key, terrain.originX), terrain.originZ), terrain.size);
        if (n.type == "input.current") key = hashValue(key, currentKey);
        std::vector<const Field*> inputs(def->inputs.size(), nullptr);
        std::vector<const Curve*> curves(def->inputs.size(), nullptr);
        std::vector<Range> inRanges(def->inputs.size());
        for (size_t i = 0; i < def->inputs.size(); ++i) {
            const Link* l = g.linkTo(n.id, static_cast<int>(i));
            if (l) {
                auto c = cache_.find(l->fromNode);
                key = hashValue(hashValue(key, keys.count(l->fromNode) ? keys[l->fromNode] : 0ull), l->fromPort);
                if (c != cache_.end()) {
                    if (l->fromPort < static_cast<int>(c->second.fields.size()) && !c->second.fields[static_cast<size_t>(l->fromPort)].values.empty())
                        inputs[i] = &c->second.fields[static_cast<size_t>(l->fromPort)];
                    if (def->inputs[i].type == PortType::Curve) curves[i] = &c->second.curve;
                }
                auto r = ranges.find(l->fromNode);
                if (r != ranges.end() && l->fromPort < static_cast<int>(r->second.size())) inRanges[i] = r->second[static_cast<size_t>(l->fromPort)];
            } else {
                key = hashValue(key, uint64_t{0xFFFF});
                const float v = g.value(n, def->inputs[i].name);
                inRanges[i] = {v, v};
            }
        }
        keys[n.id] = key;
        Cached& cached = cache_[n.id];
        auto r = ranges.find(n.id);
        if (cached.key == key && cached.key != 0) {
            if (!cached.error.empty()) result.nodeErrors[n.id] = cached.error;
            continue;
        }
        EvalContext c(n, *def, g, lattice, region, req.seed, terrain, pool_);
        c.inputs = std::move(inputs);
        c.curves = std::move(curves);
        c.inputRanges = std::move(inRanges);
        c.outputs.resize(def->outputs.size());
        for (size_t o = 0; o < def->outputs.size(); ++o)
            if (def->outputs[o].type != PortType::Curve) c.outputs[o].allocate(region);
        c.heightmap = [this](const std::string& id) -> const Heightmap* {
            std::lock_guard<std::mutex> lock(filesMutex_);
            auto it = files_.find(id);
            if (it != files_.end()) return it->second.get();
            auto map = std::make_unique<Heightmap>();
            if (!reader_ || !reader_(id, *map)) map.reset();
            return (files_[id] = std::move(map)).get();
        };
        if (def->evaluate) def->evaluate(c);
        ++computed_;
        if (!c.error.empty()) {
            for (Field& f : c.outputs)
                if (!f.values.empty()) std::fill(f.values.begin(), f.values.end(), 0.0f);
            result.nodeErrors[n.id] = c.error;
        }
        cached.key = key;
        cached.fields = std::move(c.outputs);
        cached.curve = std::move(c.curveOut);
        cached.ranges = r != ranges.end() ? r->second : std::vector<Range>{};
        cached.error = c.error;
    }
    // nodes that are gone
    for (auto it = cache_.begin(); it != cache_.end();) it = g.find(it->first) ? std::next(it) : cache_.erase(it);

    // ---- heights
    const Link* heightLink = g.linkTo(heightOut->id, 0);
    const Field* heights = heightLink ? output(heightLink->fromNode, heightLink->fromPort) : nullptr;
    if (!heights) {
        result.error = "Connect something to the Height Output";
        return false;
    }
    const uint32_t n = req.resolution;
    result.heights.resize(size_t{n} * n);
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x)
            result.heights[size_t{z} * n + x] = heights->get(i0 + static_cast<int>(x), j0 + static_cast<int>(z)) - req.origin.y;
    // ---- masks, at the texel centers of the paint
    if (req.maskResolution > 0)
        for (const Node& node : g.nodes) {
            if (node.type != "output.mask") continue;
            const Link* l = g.linkTo(node.id, 0);
            const Field* f = l ? output(l->fromNode, l->fromPort) : nullptr;
            auto it = node.texts.find("Name");
            const std::string name = it != node.texts.end() ? it->second : std::string("Mask");
            if (!f || name.empty()) continue;
            if (std::any_of(result.masks.begin(), result.masks.end(), [&](const TerrainMask& m) { return m.name == name; })) {
                result.nodeErrors[node.id] = "Another Mask Output has this name";
                continue;
            }
            TerrainMask& m = result.masks.emplace_back();
            m.name = name;
            const uint32_t pr = req.maskResolution;
            m.values.resize(size_t{pr} * pr);
            const double scale = static_cast<double>(req.size) / pr / cell;  // lattice samples per texel
            for (uint32_t z = 0; z < pr; ++z)
                for (uint32_t x = 0; x < pr; ++x) {
                    const float v = f->sample(i0 + (x + 0.5) * scale, j0 + (z + 0.5) * scale);
                    m.values[size_t{z} * pr + x] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
                }
        }
    return true;
}

// ================================================================================ shared by threads

void SharedEvaluator::setHeightmapReader(Evaluator::HeightmapReader reader) {
    reader_ = reader;
    evaluator_.setHeightmapReader(std::move(reader));
}

bool SharedEvaluator::evaluate(const Graph& graph, const EvalRequest& request, EvalResult& result) {
    // (not a mutex: a thread that waits for the evaluator's own jobs may take up another terrain and come here again)
    if (busy_.exchange(true, std::memory_order_acquire)) {
        Evaluator own;
        own.setHeightmapReader(reader_);
        return own.evaluate(graph, request, result);
    }
    struct Release {
        std::atomic<bool>& busy;
        ~Release() { busy.store(false, std::memory_order_release); }
    } release{busy_};
    if (stale_.exchange(false)) evaluator_.clearFiles();
    return evaluator_.evaluate(graph, request, result);
}

}  // namespace me::terraingraph
